#include "acfa_music.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>
#include <vector>

#include <rex/apu/audio_driver.h>
#include <rex/apu/audio_system.h>
#include <rex/logging/log_category.h>
#include <rex/platform/file.h>

extern "C" {
#include "libavcodec/avcodec.h"
#include "libavutil/error.h"
}

namespace acfa::music {

namespace {

using Clock = std::chrono::steady_clock;

// Complete AC:FA OST catalog verified against bgm.xwb (29 waves), bgm_title.xwb (1 wave),
// boot.bnd sound/bgm.xsb, and all mission *_env.msb cue tables.
constexpr std::array<OstTrackInfo, 30> kOstTracks = {{
    // ==================== MISSION & ARENA OST (21) ====================
    {"100", "Today", "100", WaveBankId::kBgm, 9u, 206u, true},
    {"102", "Cicada", "102", WaveBankId::kBgm, 2u, 159u, true},
    {"103", "Scorcher", "103", WaveBankId::kBgm, 1u, 222u, true},
    {"104", "Precious Park", "104", WaveBankId::kBgm, 3u, 164u, true},
    {"105", "Someone is Always Moving on the Surface (Mission)", "105", WaveBankId::kBgm, 10u, 191u, true},
    {"106", "Cosmos", "106", WaveBankId::kBgm, 7u, 175u, true},
    {"107", "Match the Bottom", "107", WaveBankId::kBgm, 4u, 135u, true},
    {"108", "Spirit of Motherwill", "108", WaveBankId::kBgm, 5u, 145u, true},
    {"109", "Viper", "109", WaveBankId::kBgm, 6u, 133u, true},
    {"110", "Fade Away", "110", WaveBankId::kBgm, 8u, 92u, true},
    {"111", "Remember", "111", WaveBankId::kBgm, 11u, 214u, true},
    {"113", "Welcome to the Earth", "113", WaveBankId::kBgm, 12u, 157u, true},
    {"114", "Great Wall", "114", WaveBankId::kBgm, 13u, 109u, true},
    {"115", "I Can See All", "115", WaveBankId::kBgm, 14u, 104u, true},
    {"116", "Radiation", "116", WaveBankId::kBgm, 15u, 132u, true},
    {"117", "Water Down", "117", WaveBankId::kBgm, 16u, 133u, true},
    {"118", "The Bloody Honey cannot Stop", "118", WaveBankId::kBgm, 21u, 176u, true},
    {"119", "Dexter", "119", WaveBankId::kBgm, 20u, 76u, true},
    {"120", "Afterimage", "120", WaveBankId::kBgm, 28u, 118u, true},
    {"121", "Test Pattern", "121", WaveBankId::kBgm, 27u, 128u, true},
    {"964", "4 the Answer", "964", WaveBankId::kBgm, 26u, 102u, true},

    // ==================== MENU, GARAGE & TITLE OST (9) ====================
    {"title", "Someone is Always Moving on the Surface (Title)", "title", WaveBankId::kBgmTitle, 0u, 60u, false},
    {"grg", "Someone is Always Moving on the Surface (Garage)", "grg", WaveBankId::kBgm, 19u, 130u, false},
    {"c001", "Intro (Chapter 1 Menu)", "c001", WaveBankId::kBgm, 18u, 72u, false},
    {"c002", "Turn it Around (Chapter 2 Menu)", "c002", WaveBankId::kBgm, 22u, 89u, false},
    {"c003", "Interlude (Chapter 3 Menu)", "c003", WaveBankId::kBgm, 23u, 57u, false},
    {"c004", "World is Down (Chapter 4 Menu)", "c004", WaveBankId::kBgm, 24u, 90u, false},
    {"c005", "Set the Sunset (Chapter 5 Menu)", "c005", WaveBankId::kBgm, 25u, 126u, false},
    {"debrifing", "Orange (Debriefing)", "debrifing", WaveBankId::kBgm, 17u, 42u, false},
    {"dbrf_out", "Evening Mist (Debriefing Out)", "dbrf_out", WaveBankId::kBgm, 0u, 30u, false},
}};

// Alias mapping for VS/Arena cues so the yield banner shows the actual track title.
struct CueAlias {
  const char* cue;
  const char* track_id;
};
constexpr std::array<CueAlias, 13> kCueAliases = {{
    {"vs_000", "100"},
    {"vs_001", "103"},
    {"vs_002", "104"},
    {"vs_003", "106"},
    {"vs_004", "121"},
    {"vs_005", "108"},
    {"vs_006", "109"},
    {"vs_007", "111"},
    {"vs_008", "118"},
    {"vs_009", "114"},
    {"vs_010", "116"},
    {"vs_011", "964"},
    {"arena_top", "964"},
}};

constexpr float kFadeInSeconds = 0.40f;
constexpr float kFadeOutForGameSeconds = 1.20f;
constexpr float kFadeOutStopSeconds = 0.25f;
constexpr float kTrackSwitchFadeOutSeconds = 0.22f;
constexpr int64_t kMissionStartGraceMs = 1500;
constexpr int64_t kPostStopDebounceMs = 500;
constexpr uint32_t kTargetQueuedFrames = 5u;

std::string TrimAscii(std::string_view sv) {
  size_t b = 0;
  while (b < sv.size() && std::isspace(static_cast<unsigned char>(sv[b]))) ++b;
  size_t e = sv.size();
  while (e > b && std::isspace(static_cast<unsigned char>(sv[e - 1]))) --e;
  return std::string(sv.substr(b, e - b));
}

std::string ToLowerAscii(std::string_view sv) {
  std::string out(sv);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string SanitizeId(std::string_view id) {
  std::string out;
  out.reserve(id.size());
  for (char ch : id) {
    const unsigned char u = static_cast<unsigned char>(ch);
    if (std::isalnum(u) || ch == '_' || ch == '-') {
      out.push_back(static_cast<char>(std::tolower(u)));
    }
  }
  return out;
}

bool IsNonMissionCue(std::string_view cue_lower) {
  return cue_lower == "grg" || cue_lower == "title" || cue_lower == "debrifing" ||
         cue_lower == "dbrf_out" || cue_lower == "arena_top" || cue_lower == "c001" ||
         cue_lower == "c002" || cue_lower == "c003" || cue_lower == "c004" || cue_lower == "c005";
}

uint32_t ReadBE32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint32_t SnapXmaSampleRate(uint32_t raw_sr) {
  constexpr std::array<uint32_t, 4> kRates = {24000u, 32000u, 44100u, 48000u};
  for (uint32_t r : kRates) {
    const int64_t diff = static_cast<int64_t>(raw_sr) - static_cast<int64_t>(r);
    if (diff >= -100 && diff <= 100) {
      return r;
    }
  }
  return raw_sr ? raw_sr : 32000u;
}

// ==================== XACT3 WAVEBANK (.XWB) PARSER ====================

struct XwbWaveEntry {
  uint32_t format_tag = 0;
  uint32_t channels = 0;
  uint32_t sample_rate = 0;
  uint32_t duration_samples = 0;
  uint64_t file_offset = 0;  // Absolute byte offset inside the .xwb file
  uint32_t data_length = 0;
  uint32_t loop_start = 0;   // In samples
  uint32_t loop_length = 0;  // In samples
};

struct XwbBank {
  std::filesystem::path file_path;
  std::vector<XwbWaveEntry> entries;
  bool loaded = false;

  bool Parse(const std::filesystem::path& path) {
    loaded = false;
    entries.clear();
    file_path = path;

    std::ifstream f(path, std::ios::binary);
    if (!f) {
      return false;
    }

    uint8_t header[52]{};
    f.read(reinterpret_cast<char*>(header), sizeof(header));
    if (f.gcount() != static_cast<std::streamsize>(sizeof(header))) {
      return false;
    }
    if (std::memcmp(header, "DNBW", 4) != 0) {
      return false;
    }

    const uint32_t bank_off = ReadBE32(header + 12);
    const uint32_t bank_len = ReadBE32(header + 16);
    const uint32_t meta_off = ReadBE32(header + 20);
    const uint32_t meta_len = ReadBE32(header + 24);
    const uint32_t data_off = ReadBE32(header + 44);
    if (bank_len < 76u || meta_len < 24u) {
      return false;
    }

    std::vector<uint8_t> bank_data(bank_len);
    f.seekg(static_cast<std::streamoff>(bank_off), std::ios::beg);
    f.read(reinterpret_cast<char*>(bank_data.data()), static_cast<std::streamsize>(bank_len));
    if (f.gcount() != static_cast<std::streamsize>(bank_len)) {
      return false;
    }

    const uint32_t entry_count = ReadBE32(bank_data.data() + 4);
    const uint32_t entry_size = ReadBE32(bank_data.data() + 72);
    if (entry_count == 0u || entry_size < 24u ||
        static_cast<uint64_t>(entry_count) * entry_size > meta_len) {
      return false;
    }

    std::vector<uint8_t> meta_data(meta_len);
    f.seekg(static_cast<std::streamoff>(meta_off), std::ios::beg);
    f.read(reinterpret_cast<char*>(meta_data.data()), static_cast<std::streamsize>(meta_len));
    if (f.gcount() != static_cast<std::streamsize>(meta_len)) {
      return false;
    }

    entries.reserve(entry_count);
    for (uint32_t i = 0; i < entry_count; ++i) {
      const uint8_t* e = meta_data.data() + static_cast<size_t>(i) * entry_size;
      const uint32_t flags_dur = ReadBE32(e + 0);
      const uint32_t mini_fmt = ReadBE32(e + 4);
      const uint32_t play_off = ReadBE32(e + 8);
      const uint32_t play_len = ReadBE32(e + 12);
      const uint32_t loop_start = ReadBE32(e + 16);
      const uint32_t loop_len = ReadBE32(e + 20);

      XwbWaveEntry wave{};
      wave.format_tag = mini_fmt & 0x3u;
      wave.channels = (mini_fmt >> 2) & 0x7u;
      wave.sample_rate = SnapXmaSampleRate((mini_fmt >> 5) & 0x3FFFFu);
      wave.duration_samples = flags_dur >> 4;
      wave.file_offset = static_cast<uint64_t>(data_off) + static_cast<uint64_t>(play_off);
      wave.data_length = play_len;
      wave.loop_start = loop_start;
      wave.loop_length = loop_len;
      entries.push_back(wave);
    }

    loaded = !entries.empty();
    return loaded;
  }

  bool ReadWaveBytes(uint32_t wave_index, std::vector<uint8_t>& out_bytes) const {
    if (!loaded || wave_index >= entries.size()) {
      return false;
    }
    const XwbWaveEntry& e = entries[wave_index];
    if (e.data_length < 2048u) {
      return false;
    }
    std::ifstream f(file_path, std::ios::binary);
    if (!f) {
      return false;
    }
    out_bytes.resize(e.data_length);
    f.seekg(static_cast<std::streamoff>(e.file_offset), std::ios::beg);
    f.read(reinterpret_cast<char*>(out_bytes.data()), static_cast<std::streamsize>(e.data_length));
    return f.gcount() == static_cast<std::streamsize>(e.data_length);
  }
};

// ==================== XMA2 STREAM DECODER (libavcodec AV_CODEC_ID_XMAFRAMES) ====================

class Xma2TrackDecoder {
 public:
  static constexpr uint32_t kBytesPerPacket = 2048u;
  static constexpr uint32_t kBytesPerPacketHeader = 4u;
  static constexpr uint32_t kBytesPerPacketData = kBytesPerPacket - kBytesPerPacketHeader;
  static constexpr uint32_t kBitsPerPacketHeader = 32u;
  static constexpr uint32_t kBitsPerPacket = kBytesPerPacket * 8u;
  static constexpr uint32_t kBitsPerPacketData = kBytesPerPacketData * 8u;
  static constexpr uint32_t kSamplesPerFrame = 512u;
  static constexpr uint32_t kDecoderStartPadding = 192u;
  static constexpr uint32_t kCarrySamples = kSamplesPerFrame - kDecoderStartPadding;  // 320
  static constexpr uint32_t kMaxFrameLen = 0x7FFFu;

  Xma2TrackDecoder() = default;
  ~Xma2TrackDecoder() { Close(); }

  Xma2TrackDecoder(const Xma2TrackDecoder&) = delete;
  Xma2TrackDecoder& operator=(const Xma2TrackDecoder&) = delete;

  bool Open(std::vector<uint8_t>&& raw_packets, const XwbWaveEntry& meta) {
    Close();
    if (raw_packets.size() < kBytesPerPacket || meta.channels == 0u || meta.channels > 2u) {
      return false;
    }
    codec_ = avcodec_find_decoder(AV_CODEC_ID_XMAFRAMES);
    if (!codec_) {
      REXSYS_WARN("AcfaMusic: AV_CODEC_ID_XMAFRAMES decoder not available");
      return false;
    }
    packet_ = av_packet_alloc();
    frame_ = av_frame_alloc();
    if (!packet_ || !frame_) {
      Close();
      return false;
    }

    raw_packets_ = std::move(raw_packets);
    num_packets_ = static_cast<uint32_t>(raw_packets_.size() / kBytesPerPacket);
    sample_rate_ = meta.sample_rate;
    channels_ = meta.channels;
    duration_samples_ = meta.duration_samples;
    loop_start_ = meta.loop_start;
    loop_end_ = (meta.loop_length > 0u) ? (meta.loop_start + meta.loop_length) : 0u;
    if (loop_end_ > duration_samples_ && duration_samples_ > 0u) {
      loop_end_ = duration_samples_;
    }

    loop_anchor_valid_ = false;
    recent_frames_.clear();
    if (!ResetCodecAndSeek(0u, 0u, true)) {
      Close();
      return false;
    }
    return true;
  }

  void Close() {
    if (av_ctx_) {
      avcodec_free_context(&av_ctx_);
    }
    if (packet_) {
      av_packet_free(&packet_);
    }
    if (frame_) {
      av_frame_free(&frame_);
    }
    raw_packets_.clear();
    num_packets_ = 0u;
    pcm_l_.clear();
    pcm_r_.clear();
    pcm_read_pos_ = 0u;
    resamp_pos_ = 0.0;
    hist_valid_ = false;
    carry_valid_ = false;
    loop_anchor_valid_ = false;
    recent_frames_.clear();
  }

  bool IsOpen() const { return av_ctx_ != nullptr && num_packets_ > 0u; }
  uint32_t GetSampleRate() const { return sample_rate_; }

  // Renders `out_count` stereo samples resampled to 48 kHz (planar float).
  bool RenderResampled48k(float* out_l, float* out_r, size_t out_count) {
    if (!IsOpen()) {
      std::fill_n(out_l, out_count, 0.0f);
      std::fill_n(out_r, out_count, 0.0f);
      return false;
    }

    const double ratio =
        static_cast<double>(sample_rate_) / static_cast<double>(rex::apu::kAudioSampleRate);

    // Ensure initial 4-sample history window for Catmull-Rom cubic interpolation.
    if (!hist_valid_) {
      if (!EnsurePcmAvailable(4u)) {
        std::fill_n(out_l, out_count, 0.0f);
        std::fill_n(out_r, out_count, 0.0f);
        return false;
      }
      // Prime history: h[0]=s0, h[1]=s0, h[2]=s1, h[3]=s2; resamp_pos_ in [0, 1) interpolates h[1]..h[2].
      hist_l_[0] = pcm_l_[pcm_read_pos_];
      hist_l_[1] = pcm_l_[pcm_read_pos_];
      hist_l_[2] = pcm_l_[pcm_read_pos_ + 1u];
      hist_l_[3] = pcm_l_[pcm_read_pos_ + 2u];
      hist_r_[0] = pcm_r_[pcm_read_pos_];
      hist_r_[1] = pcm_r_[pcm_read_pos_];
      hist_r_[2] = pcm_r_[pcm_read_pos_ + 1u];
      hist_r_[3] = pcm_r_[pcm_read_pos_ + 2u];
      pcm_read_pos_ += 3u;
      resamp_pos_ = 0.0;
      hist_valid_ = true;
    }

    auto catmull = [](const float h[4], float t) -> float {
      const float t2 = t * t;
      const float t3 = t2 * t;
      return 0.5f * ((2.0f * h[1]) + (-h[0] + h[2]) * t +
                     (2.0f * h[0] - 5.0f * h[1] + 4.0f * h[2] - h[3]) * t2 +
                     (-h[0] + 3.0f * h[1] - 3.0f * h[2] + h[3]) * t3);
    };

    for (size_t i = 0; i < out_count; ++i) {
      while (resamp_pos_ >= 1.0) {
        if (!EnsurePcmAvailable(1u)) {
          out_l[i] = 0.0f;
          out_r[i] = 0.0f;
          return false;
        }
        hist_l_[0] = hist_l_[1];
        hist_l_[1] = hist_l_[2];
        hist_l_[2] = hist_l_[3];
        hist_l_[3] = pcm_l_[pcm_read_pos_];
        hist_r_[0] = hist_r_[1];
        hist_r_[1] = hist_r_[2];
        hist_r_[2] = hist_r_[3];
        hist_r_[3] = pcm_r_[pcm_read_pos_];
        pcm_read_pos_ += 1u;
        resamp_pos_ -= 1.0;
      }

      const float t = static_cast<float>(resamp_pos_);
      out_l[i] = std::clamp(catmull(hist_l_, t), -1.0f, 1.0f);
      out_r[i] = std::clamp(catmull(hist_r_, t), -1.0f, 1.0f);
      resamp_pos_ += ratio;
    }

    CompactPcmBuffer();
    return true;
  }

 private:
  struct FrameAnchor {
    uint32_t pkt_idx = 0u;
    uint32_t bit_off = 0u;
    uint64_t decoded_frame_index = 0u;  // 0-based count of successfully decoded XMA frames prior
  };

  static uint32_t GetPacketFrameOffset(const uint8_t* pkt) {
    const uint32_t val = (static_cast<uint32_t>(pkt[0] & 0x3u) << 13) |
                         (static_cast<uint32_t>(pkt[1]) << 5) |
                         (static_cast<uint32_t>(pkt[2]) >> 3);
    return val + kBitsPerPacketHeader;
  }

  static uint8_t GetPacketSkipCount(const uint8_t* pkt) { return pkt[3]; }

  static uint32_t PeekBits(const uint8_t* buf, uint32_t bit_pos, uint32_t count) {
    uint32_t v = 0u;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t b = bit_pos + i;
      v = (v << 1) | ((buf[b >> 3] >> (7u - (b & 7u))) & 1u);
    }
    return v;
  }

  bool ReopenCodec() {
    if (av_ctx_) {
      avcodec_free_context(&av_ctx_);
    }
    av_ctx_ = avcodec_alloc_context3(codec_);
    if (!av_ctx_) {
      return false;
    }
    av_ctx_->sample_rate = static_cast<int>(sample_rate_);
    av_ctx_->channels = static_cast<int>(channels_);
    av_ctx_->flags2 |= AV_CODEC_FLAG2_SKIP_MANUAL;
    if (avcodec_open2(av_ctx_, codec_, nullptr) < 0) {
      avcodec_free_context(&av_ctx_);
      return false;
    }
    return true;
  }

  bool FindFirstValidPacket(uint32_t start_pkt, uint32_t& out_pkt, uint32_t& out_bit_off) const {
    for (uint32_t p = start_pkt; p < num_packets_; ++p) {
      const uint8_t* pkt = raw_packets_.data() + static_cast<size_t>(p) * kBytesPerPacket;
      if (GetPacketSkipCount(pkt) == 0xFFu) {
        continue;
      }
      const uint32_t foff = GetPacketFrameOffset(pkt);
      if (foff >= kBitsPerPacketHeader && foff < kBitsPerPacket) {
        out_pkt = p;
        out_bit_off = foff;
        return true;
      }
    }
    return false;
  }

  bool ResetCodecAndSeek(uint32_t pkt_idx, uint32_t bit_off, bool from_start) {
    // AV_CODEC_ID_XMAFRAMES declares no flush callback; reopen context to clear IMDCT state cleanly.
    if (!ReopenCodec()) {
      return false;
    }
    carry_valid_ = false;
    carry_l_.fill(0.0f);
    carry_r_.fill(0.0f);
    if (from_start) {
      if (!FindFirstValidPacket(0u, cur_pkt_idx_, cur_bit_off_)) {
        return false;
      }
      decoded_frames_ = 0u;
      emitted_sample_pos_ = 0u;
      skip_samples_remaining_ = 0u;
    } else {
      cur_pkt_idx_ = pkt_idx;
      cur_bit_off_ = bit_off;
    }
    return true;
  }

  void CompactPcmBuffer() {
    if (pcm_read_pos_ >= 2048u) {
      pcm_l_.erase(pcm_l_.begin(), pcm_l_.begin() + static_cast<std::ptrdiff_t>(pcm_read_pos_));
      pcm_r_.erase(pcm_r_.begin(), pcm_r_.begin() + static_cast<std::ptrdiff_t>(pcm_read_pos_));
      pcm_read_pos_ = 0u;
    }
  }

  bool EnsurePcmAvailable(size_t needed) {
    int guard = 0;
    while (pcm_l_.size() - pcm_read_pos_ < needed) {
      if (!DecodeNextFrame()) {
        return false;
      }
      if (++guard > 256) {
        return false;
      }
    }
    return true;
  }

  bool PerformLoopWrap() {
    if (loop_end_ > loop_start_ && loop_anchor_valid_) {
      // Seek back to the warmup anchor (2-3 frames before loop_start_) so IMDCT overlap-add is
      // bit-exact steady-state before reaching sample `loop_start_`.
      const uint64_t anchor_first_emitted_sample =
          (loop_anchor_.decoded_frame_index == 0u)
              ? 0u
              : (loop_anchor_.decoded_frame_index * kSamplesPerFrame);
      const uint64_t samples_to_skip =
          (loop_start_ > anchor_first_emitted_sample)
              ? (loop_start_ - anchor_first_emitted_sample)
              : 0u;
      if (!ResetCodecAndSeek(loop_anchor_.pkt_idx, loop_anchor_.bit_off, false)) {
        return false;
      }
      // Note: ResetCodecAndSeek clears carry_valid_, so the first decoded frame primes the carry
      // buffer (emitting 0 samples); the second decoded frame emits samples starting at
      // (anchor_frame_index * 512) + 512 relative to stream 0.
      // Wait: frame N (0-based) produces carry from [192..511] of frame N, and frame N+1 emits
      // carry_of_N + [0..191]_of_(N+1) = stream samples [N*512 .. (N+1)*512 - 1]!
      // So the VERY FIRST emitted block after seeking to `loop_anchor_` corresponds exactly to
      // stream sample `loop_anchor_.decoded_frame_index * 512`!
      emitted_sample_pos_ = anchor_first_emitted_sample;
      skip_samples_remaining_ = samples_to_skip;
      decoded_frames_ = loop_anchor_.decoded_frame_index;
      return true;
    }

    // Fallback: restart cleanly from track beginning.
    return ResetCodecAndSeek(0u, 0u, true);
  }

  bool DecodeNextFrame() {
    for (int attempts = 0; attempts < 64; ++attempts) {
      if (cur_pkt_idx_ >= num_packets_) {
        if (!PerformLoopWrap()) {
          return false;
        }
        continue;
      }

      const uint8_t* pkt =
          raw_packets_.data() + static_cast<size_t>(cur_pkt_idx_) * kBytesPerPacket;
      const uint8_t skip_count = GetPacketSkipCount(pkt);
      if (skip_count == 0xFFu) {
        if (!FindFirstValidPacket(cur_pkt_idx_ + 1u, cur_pkt_idx_, cur_bit_off_)) {
          if (!PerformLoopWrap()) {
            return false;
          }
        }
        continue;
      }

      const uint32_t first_off = GetPacketFrameOffset(pkt);
      if (cur_bit_off_ < first_off) {
        cur_bit_off_ = first_off;
      }
      if (cur_bit_off_ >= kBitsPerPacket) {
        const uint32_t next_pkt = cur_pkt_idx_ + static_cast<uint32_t>(skip_count) + 1u;
        if (!FindFirstValidPacket(next_pkt, cur_pkt_idx_, cur_bit_off_)) {
          if (!PerformLoopWrap()) {
            return false;
          }
        }
        continue;
      }

      // Stitch current packet payload + next stream packet payload (skipping 4-byte headers).
      const uint32_t next_pkt = cur_pkt_idx_ + static_cast<uint32_t>(skip_count) + 1u;
      std::memcpy(combined_.data(), pkt + kBytesPerPacketHeader, kBytesPerPacketData);
      if (next_pkt < num_packets_) {
        const uint8_t* npkt =
            raw_packets_.data() + static_cast<size_t>(next_pkt) * kBytesPerPacket;
        std::memcpy(combined_.data() + kBytesPerPacketData, npkt + kBytesPerPacketHeader,
                    kBytesPerPacketData);
      } else {
        std::memset(combined_.data() + kBytesPerPacketData, 0, kBytesPerPacketData);
      }

      const uint32_t payload_bit = cur_bit_off_ - kBitsPerPacketHeader;
      const uint32_t total_avail_bits =
          (next_pkt < num_packets_) ? (kBitsPerPacketData * 2u) : kBitsPerPacketData;
      if (payload_bit + 15u > total_avail_bits) {
        if (!FindFirstValidPacket(next_pkt, cur_pkt_idx_, cur_bit_off_)) {
          if (!PerformLoopWrap()) {
            return false;
          }
        }
        continue;
      }

      const uint32_t frame_len = PeekBits(combined_.data(), payload_bit, 15u);
      if (frame_len == 0u || frame_len == kMaxFrameLen ||
          payload_bit + frame_len > total_avail_bits) {
        if (!FindFirstValidPacket(next_pkt, cur_pkt_idx_, cur_bit_off_)) {
          if (!PerformLoopWrap()) {
            return false;
          }
        }
        continue;
      }

      // Record frame anchor BEFORE advancing cursor (used to build a 3-frame warmup anchor for loop_start_).
      if (!loop_anchor_valid_ && loop_end_ > loop_start_) {
        FrameAnchor fa{cur_pkt_idx_, cur_bit_off_, decoded_frames_};
        recent_frames_.push_back(fa);
        if (recent_frames_.size() > 6u) {
          recent_frames_.erase(recent_frames_.begin());
        }
        // Once this frame's start sample reaches or passes loop_start_, pick an anchor 2..3 frames earlier
        // (or frame 0 if loop_start_ is near the beginning of the track).
        if (decoded_frames_ * kSamplesPerFrame >= loop_start_) {
          const size_t idx = (recent_frames_.size() >= 4u) ? (recent_frames_.size() - 4u) : 0u;
          loop_anchor_ = recent_frames_[idx];
          loop_anchor_valid_ = true;
          recent_frames_.clear();
        }
      }

      // Advance cursor to next frame.
      const uint32_t next_payload_bit = payload_bit + frame_len;
      const uint32_t more_frames_bit = PeekBits(combined_.data(), next_payload_bit - 1u, 1u);
      if (more_frames_bit == 0u || next_payload_bit >= kBitsPerPacketData) {
        if (!FindFirstValidPacket(next_pkt, cur_pkt_idx_, cur_bit_off_)) {
          cur_pkt_idx_ = num_packets_;
          cur_bit_off_ = kBitsPerPacketHeader;
        }
      } else {
        cur_bit_off_ = kBitsPerPacketHeader + next_payload_bit;
      }

      // Wrap XMA frame with 1-byte padding header matching XMAContext::PreparePacket.
      const uint32_t pad_start = payload_bit & 7u;
      const uint32_t byte_off = payload_bit >> 3;
      const uint32_t total_bits = pad_start + frame_len;
      const uint32_t byte_count = (total_bits + 7u) / 8u;
      if (1u + byte_count > xma_frame_buf_.size()) {
        continue;
      }
      const uint32_t pad_end = byte_count * 8u - total_bits;
      xma_frame_buf_[0] = static_cast<uint8_t>(((pad_start & 7u) << 5) | ((pad_end & 7u) << 2));
      std::memcpy(xma_frame_buf_.data() + 1u, combined_.data() + byte_off, byte_count);

      packet_->data = xma_frame_buf_.data();
      packet_->size = static_cast<int>(1u + byte_count);

      if (avcodec_send_packet(av_ctx_, packet_) < 0) {
        carry_valid_ = false;
        continue;
      }
      const int rx = avcodec_receive_frame(av_ctx_, frame_);
      if (rx == AVERROR(EAGAIN)) {
        continue;
      }
      if (rx < 0 || frame_->nb_samples < static_cast<int>(kSamplesPerFrame)) {
        carry_valid_ = false;
        continue;
      }

      const float* in_l = reinterpret_cast<const float*>(frame_->data[0]);
      const float* in_r =
          (channels_ >= 2u && frame_->data[1]) ? reinterpret_cast<const float*>(frame_->data[1]) : in_l;

      decoded_frames_ += 1u;

      if (carry_valid_) {
        std::array<float, kSamplesPerFrame> block_l{};
        std::array<float, kSamplesPerFrame> block_r{};
        std::memcpy(block_l.data(), carry_l_.data(), kCarrySamples * sizeof(float));
        std::memcpy(block_l.data() + kCarrySamples, in_l, kDecoderStartPadding * sizeof(float));
        std::memcpy(block_r.data(), carry_r_.data(), kCarrySamples * sizeof(float));
        std::memcpy(block_r.data() + kCarrySamples, in_r, kDecoderStartPadding * sizeof(float));

        // Update carry BEFORE potential loop wrap.
        std::memcpy(carry_l_.data(), in_l + kDecoderStartPadding, kCarrySamples * sizeof(float));
        std::memcpy(carry_r_.data(), in_r + kDecoderStartPadding, kCarrySamples * sizeof(float));

        uint32_t start_idx = 0u;
        if (skip_samples_remaining_ > 0u) {
          const uint32_t to_skip =
              static_cast<uint32_t>(std::min<uint64_t>(skip_samples_remaining_, kSamplesPerFrame));
          start_idx = to_skip;
          skip_samples_remaining_ -= to_skip;
          emitted_sample_pos_ += to_skip;
        }

        uint32_t emit_count = kSamplesPerFrame - start_idx;
        bool hit_loop_end = false;
        if (loop_end_ > loop_start_ && emitted_sample_pos_ + emit_count >= loop_end_) {
          emit_count = (loop_end_ > emitted_sample_pos_)
                           ? static_cast<uint32_t>(loop_end_ - emitted_sample_pos_)
                           : 0u;
          hit_loop_end = true;
        }

        if (emit_count > 0u) {
          pcm_l_.insert(pcm_l_.end(), block_l.data() + start_idx,
                        block_l.data() + start_idx + emit_count);
          pcm_r_.insert(pcm_r_.end(), block_r.data() + start_idx,
                        block_r.data() + start_idx + emit_count);
          emitted_sample_pos_ += emit_count;
        }

        if (hit_loop_end) {
          if (!PerformLoopWrap()) {
            return false;
          }
        }
        if (emit_count > 0u) {
          return true;
        }
      } else {
        std::memcpy(carry_l_.data(), in_l + kDecoderStartPadding, kCarrySamples * sizeof(float));
        std::memcpy(carry_r_.data(), in_r + kDecoderStartPadding, kCarrySamples * sizeof(float));
        carry_valid_ = true;
      }
    }
    return false;
  }

  const AVCodec* codec_ = nullptr;
  AVCodecContext* av_ctx_ = nullptr;
  AVPacket* packet_ = nullptr;
  AVFrame* frame_ = nullptr;

  std::vector<uint8_t> raw_packets_;
  uint32_t num_packets_ = 0u;
  uint32_t sample_rate_ = 32000u;
  uint32_t channels_ = 2u;
  uint32_t duration_samples_ = 0u;
  uint32_t loop_start_ = 0u;
  uint32_t loop_end_ = 0u;

  uint32_t cur_pkt_idx_ = 0u;
  uint32_t cur_bit_off_ = kBitsPerPacketHeader;
  uint64_t decoded_frames_ = 0u;
  uint64_t emitted_sample_pos_ = 0u;
  uint64_t skip_samples_remaining_ = 0u;

  bool loop_anchor_valid_ = false;
  FrameAnchor loop_anchor_{};
  std::vector<FrameAnchor> recent_frames_;

  std::array<uint8_t, kBytesPerPacketData * 2u> combined_{};
  std::array<uint8_t, 8192u> xma_frame_buf_{};

  bool carry_valid_ = false;
  std::array<float, kCarrySamples> carry_l_{};
  std::array<float, kCarrySamples> carry_r_{};

  std::vector<float> pcm_l_;
  std::vector<float> pcm_r_;
  size_t pcm_read_pos_ = 0u;

  bool hist_valid_ = false;
  float hist_l_[4]{};
  float hist_r_[4]{};
  double resamp_pos_ = 0.0;
};

// ==================== INI PERSISTENCE HELPERS ====================

std::filesystem::path GetConfigRootDir() {
  const auto presets_root = acfa::GetPresetsRootDir();
  if (!presets_root.empty() && presets_root.filename() == "presets") {
    return presets_root.parent_path();
  }
  return presets_root;
}

bool ParseMusicIniFile(const std::filesystem::path& path, MusicPresetConfig& cfg,
                       float* out_volume) {
  std::ifstream in(path);
  if (!in) {
    return false;
  }
  std::string line;
  while (std::getline(in, line)) {
    const std::string t = TrimAscii(line);
    if (t.empty() || t[0] == '#' || t[0] == ';' || t[0] == '[') {
      continue;
    }
    const size_t eq = t.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string key = ToLowerAscii(TrimAscii(std::string_view(t).substr(0, eq)));
    const std::string val = TrimAscii(std::string_view(t).substr(eq + 1));
    if (key == "enabled") {
      cfg.enabled = (val == "1" || ToLowerAscii(val) == "true");
    } else if (key == "manual_select") {
      cfg.manual_select = (val == "1" || ToLowerAscii(val) == "true");
    } else if (key == "manual_track") {
      if (FindOstTrackById(val) != nullptr) {
        cfg.manual_track_id = val;
      }
    } else if (key == "include_menu_in_random") {
      cfg.include_menu_in_random = (val == "1" || ToLowerAscii(val) == "true");
    } else if (key == "volume" && out_volume != nullptr) {
      try {
        *out_volume = std::clamp(std::stof(val), 0.0f, 1.5f);
      } catch (...) {
      }
    }
  }
  return true;
}

bool WriteMusicIniFile(const std::filesystem::path& path, const MusicPresetConfig& cfg,
                       const float* optional_volume) {
  std::error_code ec;
  if (path.has_parent_path()) {
    std::filesystem::create_directories(path.parent_path(), ec);
  }
  std::ofstream out(path, std::ios::trunc);
  if (!out) {
    return false;
  }
  out << "# AC:FA Custom Mission OST Configuration\n";
  out << "[music]\n";
  out << "enabled=" << (cfg.enabled ? 1 : 0) << "\n";
  out << "manual_select=" << (cfg.manual_select ? 1 : 0) << "\n";
  out << "manual_track=" << (FindOstTrackById(cfg.manual_track_id) ? cfg.manual_track_id : "111")
      << "\n";
  out << "include_menu_in_random=" << (cfg.include_menu_in_random ? 1 : 0) << "\n";
  if (optional_volume != nullptr) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.2f", std::clamp(*optional_volume, 0.0f, 1.5f));
    out << "volume=" << buf << "\n";
  }
  return out.good();
}

// ==================== ENGINE SINGLETON & WORKER THREAD ====================

enum class WorkerCmd : uint8_t {
  kNone = 0,
  kPlayTrack = 1,
  kFadeOutAndStop = 2,
};

struct MusicEngine {
  std::mutex mtx;
  std::condition_variable cv;
  std::thread worker;
  bool initialized = false;
  bool shutting_down = false;

  // WaveBanks
  XwbBank bank_bgm;
  XwbBank bank_title;
  bool wavebanks_ready = false;

  // Live mission & game sound state
  bool in_mission = false;
  bool scene_active = false;
  bool seen_scene_objs = false;
  Clock::time_point scene_active_since{};
  bool banner_start_silent_observed = false;

  std::string mission_id;
  std::string mission_name;
  std::string map_id;
  std::string map_name;

  bool game_bgm_active = false;
  std::string game_bgm_cue;
  uint32_t game_bgm_volume_pct = 100u;
  uint32_t last_nonzero_game_vol_pct = 100u;
  bool saw_recent_vol_drop = false;
  bool mission_end_suppressed = false;
  bool post_stop_debounce_active = false;
  Clock::time_point post_stop_since{};

  // Active settings
  MusicPresetConfig active_cfg{};
  PresetLoadTier loaded_tier = PresetLoadTier::kGlobalDefault;
  std::string loaded_file_label = "acfa_music.ini";
  float custom_volume = 1.0f;

  // Playback tracking (shared with worker thread)
  PlaybackState state = PlaybackState::kIdle;
  std::string current_track_id;
  std::string last_random_track_id;
  float current_gain_snapshot = 0.0f;

  // Pending command for audio worker
  WorkerCmd pending_cmd = WorkerCmd::kNone;
  std::string pending_track_id;
  float pending_fade_seconds = kFadeOutStopSeconds;
  bool pending_for_game_bgm = false;
  uint64_t command_seq = 0u;

  // In-flight APU queue counter (incremented on Submit, decremented on on_frame_played)
  std::atomic<int32_t> queued_frames{0};

  // RNG
  std::mt19937 rng{std::random_device{}()};

  ~MusicEngine() { StopWorker(); }

  void StopWorker() {
    {
      std::lock_guard<std::mutex> lk(mtx);
      shutting_down = true;
      pending_cmd = WorkerCmd::kFadeOutAndStop;
      pending_fade_seconds = 0.02f;
      ++command_seq;
    }
    cv.notify_all();
    if (worker.joinable()) {
      worker.join();
    }
  }

  std::string PickTrackLocked(bool avoid_current) {
    if (active_cfg.manual_select) {
      if (FindOstTrackById(active_cfg.manual_track_id) != nullptr) {
        return active_cfg.manual_track_id;
      }
    }
    std::vector<const OstTrackInfo*> pool;
    pool.reserve(kOstTracks.size());
    for (const auto& t : kOstTracks) {
      if (t.is_mission_track || active_cfg.include_menu_in_random) {
        pool.push_back(&t);
      }
    }
    if (pool.empty()) {
      return "111";
    }
    if (pool.size() > 1u && avoid_current && !last_random_track_id.empty()) {
      std::vector<const OstTrackInfo*> filtered;
      filtered.reserve(pool.size());
      for (const auto* t : pool) {
        if (last_random_track_id != t->id) {
          filtered.push_back(t);
        }
      }
      if (!filtered.empty()) {
        pool = std::move(filtered);
      }
    }
    std::uniform_int_distribution<size_t> dist(0u, pool.size() - 1u);
    const std::string chosen = pool[dist(rng)]->id;
    last_random_track_id = chosen;
    return chosen;
  }

  void RequestPlayLocked(const std::string& track_id) {
    if (!wavebanks_ready || track_id.empty()) {
      return;
    }
    pending_cmd = WorkerCmd::kPlayTrack;
    pending_track_id = track_id;
    pending_fade_seconds = kFadeInSeconds;
    pending_for_game_bgm = false;
    ++command_seq;
    current_track_id = track_id;
    state = PlaybackState::kPlayingCustom;
    cv.notify_all();
  }

  void RequestStopLocked(float fade_sec, bool for_game_bgm) {
    if (state != PlaybackState::kPlayingCustom && state != PlaybackState::kFadingOutForGameBgm &&
        state != PlaybackState::kFadingOutStop) {
      state = for_game_bgm ? PlaybackState::kYieldingToGameBgm
                           : (in_mission ? PlaybackState::kIdle : PlaybackState::kWaitingForMission);
      return;
    }
    pending_cmd = WorkerCmd::kFadeOutAndStop;
    pending_track_id.clear();
    pending_fade_seconds = fade_sec;
    pending_for_game_bgm = for_game_bgm;
    ++command_seq;
    state = for_game_bgm ? PlaybackState::kFadingOutForGameBgm : PlaybackState::kFadingOutStop;
    cv.notify_all();
  }

  bool CanAutoStartNowLocked(bool immediate_override) const {
    if (!initialized || !wavebanks_ready || shutting_down) {
      return false;
    }
    if (!active_cfg.enabled || !in_mission || !scene_active) {
      return false;
    }
    if (game_bgm_active || mission_end_suppressed) {
      return false;
    }
    if (immediate_override) {
      return true;
    }
    const auto now = Clock::now();
    if (post_stop_debounce_active) {
      const auto ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(now - post_stop_since).count();
      if (ms < kPostStopDebounceMs) {
        return false;
      }
    }
    if (banner_start_silent_observed) {
      return true;
    }
    const auto since_scene_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - scene_active_since).count();
    return since_scene_ms >= kMissionStartGraceMs;
  }

  void EvaluatePolicyLocked(bool immediate_override) {
    if (!in_mission) {
      if (state == PlaybackState::kPlayingCustom || state == PlaybackState::kFadingOutForGameBgm) {
        RequestStopLocked(kFadeOutStopSeconds, false);
      } else if (state != PlaybackState::kFadingOutStop) {
        state = PlaybackState::kWaitingForMission;
      }
      return;
    }

    if (game_bgm_active) {
      if (state == PlaybackState::kPlayingCustom) {
        RequestStopLocked(kFadeOutForGameSeconds, true);
      } else if (state != PlaybackState::kFadingOutForGameBgm) {
        state = PlaybackState::kYieldingToGameBgm;
      }
      return;
    }

    if (!active_cfg.enabled) {
      if (state == PlaybackState::kPlayingCustom) {
        RequestStopLocked(kFadeOutStopSeconds, false);
      } else if (state != PlaybackState::kFadingOutStop &&
                 state != PlaybackState::kFadingOutForGameBgm) {
        state = PlaybackState::kIdle;
      }
      return;
    }

    // Enabled, in mission, and no game planned BGM is active.
    if (state == PlaybackState::kPlayingCustom) {
      return;
    }
    if (CanAutoStartNowLocked(immediate_override)) {
      const std::string chosen = PickTrackLocked(true);
      RequestPlayLocked(chosen);
      if (const OstTrackInfo* ti = FindOstTrackById(chosen)) {
        REXSYS_INFO("AcfaMusic: Playing Custom OST '{}' [{}] in {} ({})", ti->title, ti->id,
                    mission_id, active_cfg.manual_select ? "Manual" : "Random");
      }
    } else if (state != PlaybackState::kFadingOutStop &&
               state != PlaybackState::kFadingOutForGameBgm) {
      state = PlaybackState::kWaitingForMission;
    }
  }

  bool LoadTrackBytes(const std::string& track_id, std::vector<uint8_t>& out_bytes,
                      XwbWaveEntry& out_meta) const {
    const OstTrackInfo* info = FindOstTrackById(track_id);
    if (!info) {
      return false;
    }
    const XwbBank& bank = (info->bank == WaveBankId::kBgmTitle) ? bank_title : bank_bgm;
    if (!bank.loaded || info->wave_index >= bank.entries.size()) {
      return false;
    }
    out_meta = bank.entries[info->wave_index];
    return bank.ReadWaveBytes(info->wave_index, out_bytes);
  }

  void WorkerMain() {
    Xma2TrackDecoder decoder;
    bool stream_open = false;
    rex::apu::AudioStreamID stream_id{};

    enum class WorkerPhase {
      kStopped,
      kPlaying,
      kFadingOutToStop,
      kFadingOutToSwitch,
    };

    WorkerPhase phase = WorkerPhase::kStopped;
    float env_gain = 0.0f;
    float env_step = 0.0f;
    float smooth_vol = 1.0f;
    bool fading_for_game = false;
    uint64_t seen_seq = 0u;
    std::string active_track_id;
    std::string queued_switch_track_id;
    int tail_zero_frames = 0;

    std::array<float, rex::apu::kAudioChannelSamples> tmp_l{};
    std::array<float, rex::apu::kAudioChannelSamples> tmp_r{};
    std::array<float, rex::apu::kAudioFrameSamples> apu_frame{};

    auto close_stream = [&]() {
      if (stream_open) {
        if (auto* audio = REX_AUDIO()) {
          audio->CloseStream(stream_id);
        }
        stream_open = false;
        queued_frames.store(0, std::memory_order_release);
      }
      decoder.Close();
      phase = WorkerPhase::kStopped;
      env_gain = 0.0f;
      env_step = 0.0f;
      active_track_id.clear();
      queued_switch_track_id.clear();
      tail_zero_frames = 0;

      std::lock_guard<std::mutex> lk(mtx);
      current_gain_snapshot = 0.0f;
      if (command_seq == seen_seq) {
        current_track_id.clear();
        state = game_bgm_active
                    ? PlaybackState::kYieldingToGameBgm
                    : (in_mission ? PlaybackState::kIdle : PlaybackState::kWaitingForMission);
      }
    };

    auto open_stream_if_needed = [&]() -> bool {
      if (stream_open) {
        return true;
      }
      auto* audio = REX_AUDIO();
      if (!audio) {
        return false;
      }
      queued_frames.store(0, std::memory_order_release);
      auto res = audio->OpenStream([this]() {
        queued_frames.fetch_sub(1, std::memory_order_acq_rel);
        cv.notify_one();
      });
      if (!res) {
        REXSYS_WARN("AcfaMusic: REX_AUDIO()->OpenStream failed");
        return false;
      }
      stream_id = *res;
      stream_open = true;
      return true;
    };

    auto start_track_now = [&](const std::string& track_id, float fade_in_sec) -> bool {
      std::vector<uint8_t> bytes;
      XwbWaveEntry meta{};
      if (!LoadTrackBytes(track_id, bytes, meta)) {
        REXSYS_WARN("AcfaMusic: Failed to load XWB bytes for track '{}'", track_id);
        return false;
      }
      if (!decoder.Open(std::move(bytes), meta)) {
        REXSYS_WARN("AcfaMusic: Failed to initialize XMA2 decoder for track '{}'", track_id);
        return false;
      }
      if (!open_stream_if_needed()) {
        decoder.Close();
        return false;
      }
      active_track_id = track_id;
      env_gain = 0.0f;
      const float samples = std::max(1.0f, fade_in_sec * static_cast<float>(rex::apu::kAudioSampleRate));
      env_step = 1.0f / samples;
      phase = WorkerPhase::kPlaying;
      fading_for_game = false;
      tail_zero_frames = 0;
      return true;
    };

    for (;;) {
      // 1. Check commands / wait when stopped or queue is full.
      WorkerCmd cmd = WorkerCmd::kNone;
      std::string cmd_track;
      float cmd_fade = 0.25f;
      bool cmd_for_game = false;
      float target_vol = 1.0f;
      bool exit_now = false;

      {
        std::unique_lock<std::mutex> lk(mtx);
        if (phase == WorkerPhase::kStopped) {
          cv.wait(lk, [&]() { return shutting_down || command_seq != seen_seq; });
        } else if (queued_frames.load(std::memory_order_acquire) >=
                   static_cast<int32_t>(kTargetQueuedFrames)) {
          cv.wait_for(lk, std::chrono::milliseconds(10), [&]() {
            return shutting_down || command_seq != seen_seq ||
                   queued_frames.load(std::memory_order_acquire) <
                       static_cast<int32_t>(kTargetQueuedFrames);
          });
        }

        if (shutting_down) {
          exit_now = true;
        } else if (command_seq != seen_seq) {
          seen_seq = command_seq;
          cmd = pending_cmd;
          cmd_track = pending_track_id;
          cmd_fade = pending_fade_seconds;
          cmd_for_game = pending_for_game_bgm;
          pending_cmd = WorkerCmd::kNone;
        }

        const float game_vol_norm =
            std::clamp(static_cast<float>(game_bgm_volume_pct) * 0.01f, 0.0f, 1.0f);
        target_vol = game_vol_norm * std::clamp(custom_volume, 0.0f, 1.5f);
        current_gain_snapshot = env_gain * target_vol;
      }

      if (exit_now) {
        close_stream();
        return;
      }

      // 2. Apply incoming command.
      if (cmd == WorkerCmd::kPlayTrack) {
        if (phase == WorkerPhase::kPlaying && active_track_id == cmd_track) {
          // Already playing this track; ensure fade-in continues to 1.0.
          const float samples =
              std::max(1.0f, cmd_fade * static_cast<float>(rex::apu::kAudioSampleRate));
          env_step = 1.0f / samples;
        } else if ((phase == WorkerPhase::kPlaying || phase == WorkerPhase::kFadingOutToStop) &&
                   env_gain > 0.01f && stream_open) {
          // Smooth quick fade-out of current track before opening new track (zero click).
          queued_switch_track_id = cmd_track;
          const float samples = std::max(
              1.0f, kTrackSwitchFadeOutSeconds * static_cast<float>(rex::apu::kAudioSampleRate));
          env_step = -std::max(env_gain, 0.05f) / samples;
          phase = WorkerPhase::kFadingOutToSwitch;
          fading_for_game = false;
        } else {
          if (!start_track_now(cmd_track, cmd_fade)) {
            close_stream();
            continue;
          }
        }
      } else if (cmd == WorkerCmd::kFadeOutAndStop) {
        if (phase != WorkerPhase::kStopped) {
          queued_switch_track_id.clear();
          const float samples =
              std::max(1.0f, cmd_fade * static_cast<float>(rex::apu::kAudioSampleRate));
          env_step = -std::max(env_gain, 0.05f) / samples;
          phase = WorkerPhase::kFadingOutToStop;
          fading_for_game = cmd_for_game;
        }
      }

      if (phase == WorkerPhase::kStopped || !stream_open) {
        continue;
      }

      // 3. Produce and submit frames until queue reaches target depth.
      auto* audio = REX_AUDIO();
      if (!audio) {
        close_stream();
        continue;
      }

      while (queued_frames.load(std::memory_order_acquire) <
             static_cast<int32_t>(kTargetQueuedFrames)) {
        if (tail_zero_frames > 0) {
          apu_frame.fill(0.0f);
          auto sub = audio->Submit(stream_id, rex::apu::AudioFrame(apu_frame));
          if (sub) {
            queued_frames.fetch_add(1, std::memory_order_acq_rel);
          }
          if (--tail_zero_frames <= 0) {
            close_stream();
            break;
          }
          continue;
        }

        if (!decoder.RenderResampled48k(tmp_l.data(), tmp_r.data(),
                                        rex::apu::kAudioChannelSamples)) {
          close_stream();
          break;
        }

        apu_frame.fill(0.0f);
        float* fl = apu_frame.data();
        float* fr = apu_frame.data() + rex::apu::kAudioChannelSamples;

        constexpr float kVolSmoothAlpha = 0.002f;  // ~10 ms volume zipper smoothing
        for (uint32_t i = 0; i < rex::apu::kAudioChannelSamples; ++i) {
          if (phase == WorkerPhase::kPlaying) {
            env_gain = std::min(1.0f, env_gain + env_step);
          } else {
            env_gain = std::max(0.0f, env_gain + env_step);
          }
          smooth_vol += (target_vol - smooth_vol) * kVolSmoothAlpha;
          const float g = env_gain * smooth_vol;
          fl[i] = tmp_l[i] * g;
          fr[i] = tmp_r[i] * g;
        }

        auto sub = audio->Submit(stream_id, rex::apu::AudioFrame(apu_frame));
        if (!sub) {
          // Queue temporarily full; wait for next callback.
          break;
        }
        queued_frames.fetch_add(1, std::memory_order_acq_rel);

        if (phase == WorkerPhase::kFadingOutToStop && env_gain <= 0.0001f) {
          tail_zero_frames = 2;  // Flush 2 zero frames before closing so driver never clicks.
        } else if (phase == WorkerPhase::kFadingOutToSwitch && env_gain <= 0.0001f) {
          const std::string next_id = queued_switch_track_id;
          queued_switch_track_id.clear();
          if (!start_track_now(next_id, 0.25f)) {
            close_stream();
            break;
          }
        }

        // Check if a new urgent command arrived mid-burst.
        {
          std::lock_guard<std::mutex> lk(mtx);
          current_gain_snapshot = env_gain * smooth_vol;
          if (shutting_down || command_seq != seen_seq) {
            break;
          }
        }
      }
    }
  }
};

MusicEngine& GetEngine() {
  static MusicEngine s_engine;
  return s_engine;
}

std::filesystem::path FindWaveBankFile(const std::filesystem::path& game_data_root,
                                       const char* rel_name) {
  std::error_code ec;
  const std::array<std::filesystem::path, 4> candidates = {{
      game_data_root / "sound" / rel_name,
      game_data_root / "Sound" / rel_name,
      rex::platform::GetExecutableFolder() / "assets" / "sound" / rel_name,
      GetConfigRootDir().parent_path() / "assets" / "sound" / rel_name,
  }};
  for (const auto& p : candidates) {
    if (!p.empty() && std::filesystem::is_regular_file(p, ec) && !ec) {
      return p;
    }
    ec.clear();
  }
  return {};
}

}  // namespace

// ==================== PUBLIC API ====================

std::span<const OstTrackInfo> GetAllOstTracks() { return kOstTracks; }

const OstTrackInfo* FindOstTrackById(std::string_view id) {
  const std::string lower = ToLowerAscii(TrimAscii(id));
  for (const auto& t : kOstTracks) {
    if (lower == t.id) {
      return &t;
    }
  }
  return nullptr;
}

std::string FormatGameCueDisplayName(std::string_view cue_name) {
  const std::string lower = ToLowerAscii(TrimAscii(cue_name));
  if (lower.empty()) {
    return {};
  }
  if (const OstTrackInfo* direct = FindOstTrackById(lower)) {
    return std::string(direct->title);
  }
  for (const auto& a : kCueAliases) {
    if (lower == a.cue) {
      if (const OstTrackInfo* t = FindOstTrackById(a.track_id)) {
        return std::string(t->title);
      }
    }
  }
  return std::string(cue_name);
}

std::filesystem::path GetGlobalMusicConfigPath() { return GetConfigRootDir() / "acfa_music.ini"; }

std::filesystem::path GetMapMusicPresetPath(std::string_view map_id) {
  const std::string id = SanitizeId(map_id);
  if (id.empty()) return {};
  return GetPresetsRootDir() / "music" / "maps" / (id + ".ini");
}

std::filesystem::path GetMissionMusicPresetPath(std::string_view mission_id) {
  const std::string id = SanitizeId(mission_id);
  if (id.empty()) return {};
  return GetPresetsRootDir() / "music" / "missions" / (id + ".ini");
}

bool HasMapMusicPreset(std::string_view map_id) {
  const auto p = GetMapMusicPresetPath(map_id);
  if (p.empty()) return false;
  std::error_code ec;
  return std::filesystem::is_regular_file(p, ec) && !ec;
}

bool HasMissionMusicPreset(std::string_view mission_id) {
  const auto p = GetMissionMusicPresetPath(mission_id);
  if (p.empty()) return false;
  std::error_code ec;
  return std::filesystem::is_regular_file(p, ec) && !ec;
}

bool LoadMusicPresetFor(std::string_view mission_id, std::string_view map_id,
                        MusicPresetConfig* out_cfg, PresetLoadTier* out_tier,
                        std::string* out_label) {
  MusicPresetConfig cfg{};
  PresetLoadTier tier = PresetLoadTier::kGlobalDefault;
  std::string label = "Global Default (acfa_music.ini)";

  // 1. Always start from Global Default.
  (void)ParseMusicIniFile(GetGlobalMusicConfigPath(), cfg, nullptr);

  // 2. Map Default overrides Global Default when present.
  if (!map_id.empty()) {
    const auto map_path = GetMapMusicPresetPath(map_id);
    if (!map_path.empty() && ParseMusicIniFile(map_path, cfg, nullptr)) {
      tier = PresetLoadTier::kMapDefault;
      label = "Map Default (music/maps/" + map_path.filename().generic_string() + ")";
    }
  }

  // 3. Mission Default overrides both Map Default and Global Default when present.
  if (!mission_id.empty()) {
    const auto mission_path = GetMissionMusicPresetPath(mission_id);
    if (!mission_path.empty() && ParseMusicIniFile(mission_path, cfg, nullptr)) {
      tier = PresetLoadTier::kMissionCustom;
      label = "Mission Default (music/missions/" + mission_path.filename().generic_string() + ")";
    }
  }

  if (out_cfg) *out_cfg = cfg;
  if (out_tier) *out_tier = tier;
  if (out_label) *out_label = label;
  return true;
}

void Initialize(const std::filesystem::path& game_data_root) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (eng.initialized) {
    return;
  }

  const auto bgm_path = FindWaveBankFile(game_data_root, "bgm.xwb");
  const auto title_path = FindWaveBankFile(game_data_root, "bgm_title.xwb");

  const bool bgm_ok = !bgm_path.empty() && eng.bank_bgm.Parse(bgm_path);
  const bool title_ok = !title_path.empty() && eng.bank_title.Parse(title_path);
  eng.wavebanks_ready = bgm_ok;

  if (bgm_ok) {
    REXSYS_INFO("AcfaMusic: Loaded bgm.xwb ({} waves) and bgm_title.xwb ({} waves)",
                eng.bank_bgm.entries.size(), title_ok ? eng.bank_title.entries.size() : 0u);
  } else {
    REXSYS_WARN("AcfaMusic: Could not locate or parse sound/bgm.xwb under '{}'",
                game_data_root.generic_string());
  }

  // Load Global Default config + volume on startup.
  eng.active_cfg = MusicPresetConfig{};
  eng.custom_volume = 1.0f;
  (void)ParseMusicIniFile(GetGlobalMusicConfigPath(), eng.active_cfg, &eng.custom_volume);
  eng.loaded_tier = PresetLoadTier::kGlobalDefault;
  eng.loaded_file_label = "Global Default (acfa_music.ini)";

  eng.shutting_down = false;
  eng.initialized = true;
  eng.worker = std::thread([&eng]() { eng.WorkerMain(); });
}

void Shutdown() {
  auto& eng = GetEngine();
  eng.StopWorker();
  std::lock_guard<std::mutex> lk(eng.mtx);
  eng.initialized = false;
}

void SetLiveEnabled(bool enabled) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  eng.active_cfg.enabled = enabled;
  if (enabled) {
    // Explicit user toggle ON clears any mission-end fadeout latch so it responds immediately.
    eng.mission_end_suppressed = false;
    eng.post_stop_debounce_active = false;
    eng.EvaluatePolicyLocked(/*immediate_override=*/true);
  } else {
    // Flipping OFF live MUST stop our custom OST immediately, but NEVER touch game planned BGM.
    if (eng.state == PlaybackState::kPlayingCustom) {
      eng.RequestStopLocked(kFadeOutStopSeconds, false);
    } else if (eng.state != PlaybackState::kFadingOutStop &&
               eng.state != PlaybackState::kFadingOutForGameBgm) {
      eng.state = eng.game_bgm_active ? PlaybackState::kYieldingToGameBgm : PlaybackState::kIdle;
    }
  }
}

void SetLiveManualSelect(bool manual_select) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (eng.active_cfg.manual_select == manual_select) {
    return;
  }
  eng.active_cfg.manual_select = manual_select;
  // If our custom OST is actively playing, smoothly switch right away.
  // Never interrupt if game planned BGM is playing.
  if (eng.state == PlaybackState::kPlayingCustom && !eng.game_bgm_active && eng.active_cfg.enabled) {
    const std::string chosen = eng.PickTrackLocked(true);
    if (chosen != eng.current_track_id) {
      eng.RequestPlayLocked(chosen);
    }
  }
}

void SetLiveManualTrack(std::string_view track_id) {
  const OstTrackInfo* info = FindOstTrackById(track_id);
  if (!info) {
    return;
  }
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  eng.active_cfg.manual_track_id = info->id;
  if (eng.active_cfg.manual_select && eng.active_cfg.enabled &&
      eng.state == PlaybackState::kPlayingCustom && !eng.game_bgm_active) {
    if (eng.current_track_id != info->id) {
      eng.RequestPlayLocked(info->id);
    }
  }
}

void SetLiveIncludeMenuInRandom(bool include_menu) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  eng.active_cfg.include_menu_in_random = include_menu;
}

void SetCustomVolume(float volume) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  eng.custom_volume = std::clamp(volume, 0.0f, 1.5f);
}

void RerollRandomTrack() {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (!eng.active_cfg.enabled || eng.active_cfg.manual_select || eng.game_bgm_active ||
      !eng.in_mission) {
    return;
  }
  eng.mission_end_suppressed = false;
  eng.post_stop_debounce_active = false;
  const std::string chosen = eng.PickTrackLocked(true);
  eng.RequestPlayLocked(chosen);
}

bool SaveGlobalMusicPreset(const MusicPresetConfig& cfg, float volume,
                           std::filesystem::path* out_path) {
  const auto p = GetGlobalMusicConfigPath();
  if (out_path) *out_path = p;
  const float clamped_vol = std::clamp(volume, 0.0f, 1.5f);
  if (!WriteMusicIniFile(p, cfg, &clamped_vol)) {
    return false;
  }
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  eng.custom_volume = clamped_vol;
  if (!eng.in_mission ||
      (!HasMissionMusicPreset(eng.mission_id) && !HasMapMusicPreset(eng.map_id))) {
    eng.active_cfg = cfg;
    eng.loaded_tier = PresetLoadTier::kGlobalDefault;
    eng.loaded_file_label = "Global Default (acfa_music.ini)";
    eng.EvaluatePolicyLocked(/*immediate_override=*/true);
  }
  return true;
}

bool SaveMapMusicPreset(std::string_view map_id, const MusicPresetConfig& cfg,
                        std::filesystem::path* out_path) {
  const auto p = GetMapMusicPresetPath(map_id);
  if (p.empty()) return false;
  if (out_path) *out_path = p;
  if (!WriteMusicIniFile(p, cfg, nullptr)) {
    return false;
  }
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (eng.in_mission && SanitizeId(map_id) == SanitizeId(eng.map_id) &&
      !HasMissionMusicPreset(eng.mission_id)) {
    const std::string prev_track = eng.current_track_id;
    eng.active_cfg = cfg;
    eng.loaded_tier = PresetLoadTier::kMapDefault;
    eng.loaded_file_label = "Map Default (music/maps/" + p.filename().generic_string() + ")";
    if (!eng.active_cfg.enabled) {
      eng.EvaluatePolicyLocked(false);
    } else if (eng.state == PlaybackState::kPlayingCustom && eng.active_cfg.manual_select &&
               eng.active_cfg.manual_track_id != prev_track) {
      eng.RequestPlayLocked(eng.active_cfg.manual_track_id);
    } else {
      eng.EvaluatePolicyLocked(true);
    }
  }
  return true;
}

bool SaveMissionMusicPreset(std::string_view mission_id, const MusicPresetConfig& cfg,
                            std::filesystem::path* out_path) {
  const auto p = GetMissionMusicPresetPath(mission_id);
  if (p.empty()) return false;
  if (out_path) *out_path = p;
  if (!WriteMusicIniFile(p, cfg, nullptr)) {
    return false;
  }
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (eng.in_mission && SanitizeId(mission_id) == SanitizeId(eng.mission_id)) {
    const std::string prev_track = eng.current_track_id;
    eng.active_cfg = cfg;
    eng.loaded_tier = PresetLoadTier::kMissionCustom;
    eng.loaded_file_label = "Mission Default (music/missions/" + p.filename().generic_string() + ")";
    if (!eng.active_cfg.enabled) {
      eng.EvaluatePolicyLocked(false);
    } else if (eng.state == PlaybackState::kPlayingCustom && eng.active_cfg.manual_select &&
               eng.active_cfg.manual_track_id != prev_track) {
      eng.RequestPlayLocked(eng.active_cfg.manual_track_id);
    } else {
      eng.EvaluatePolicyLocked(true);
    }
  }
  return true;
}

bool ClearMapMusicPreset(std::string_view map_id) {
  const auto p = GetMapMusicPresetPath(map_id);
  if (p.empty()) return false;
  std::error_code ec;
  const bool removed = std::filesystem::remove(p, ec) && !ec;
  ReloadActiveMissionPreset();
  return removed;
}

bool ClearMissionMusicPreset(std::string_view mission_id) {
  const auto p = GetMissionMusicPresetPath(mission_id);
  if (p.empty()) return false;
  std::error_code ec;
  const bool removed = std::filesystem::remove(p, ec) && !ec;
  ReloadActiveMissionPreset();
  return removed;
}

void ReloadActiveMissionPreset() {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  MusicPresetConfig cfg{};
  PresetLoadTier tier = PresetLoadTier::kGlobalDefault;
  std::string label;
  LoadMusicPresetFor(eng.in_mission ? eng.mission_id : "", eng.in_mission ? eng.map_id : "", &cfg,
                     &tier, &label);
  const std::string prev_track = eng.current_track_id;
  eng.active_cfg = cfg;
  eng.loaded_tier = tier;
  eng.loaded_file_label = label;
  if (!eng.active_cfg.enabled || !eng.in_mission) {
    eng.EvaluatePolicyLocked(false);
  } else if (eng.state == PlaybackState::kPlayingCustom && eng.active_cfg.manual_select &&
             eng.active_cfg.manual_track_id != prev_track) {
    eng.RequestPlayLocked(eng.active_cfg.manual_track_id);
  } else {
    eng.EvaluatePolicyLocked(true);
  }
}

MusicStatusSnapshot GetStatusSnapshot() {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  MusicStatusSnapshot snap{};
  snap.initialized = eng.initialized;
  snap.wavebanks_ready = eng.wavebanks_ready;
  snap.in_mission = eng.in_mission;
  snap.scene_active = eng.scene_active;
  snap.mission_id = eng.mission_id;
  snap.mission_name = eng.mission_name;
  snap.map_id = eng.map_id;
  snap.map_name = eng.map_name;
  snap.active_config = eng.active_cfg;
  snap.loaded_tier = eng.loaded_tier;
  snap.loaded_file_label = eng.loaded_file_label;
  snap.custom_volume = eng.custom_volume;
  snap.state = eng.state;
  snap.game_bgm_active = eng.game_bgm_active;
  snap.game_bgm_cue = eng.game_bgm_cue;
  snap.game_bgm_title = FormatGameCueDisplayName(eng.game_bgm_cue);
  snap.game_bgm_volume_pct = eng.game_bgm_volume_pct;
  snap.current_track_id = eng.current_track_id;
  if (const OstTrackInfo* ti = FindOstTrackById(eng.current_track_id)) {
    snap.current_track_title = ti->title;
    snap.current_track_duration_sec = ti->duration_sec;
  }
  snap.current_gain = eng.current_gain_snapshot;
  return snap;
}

// ==================== MISSION LIFECYCLE CALLBACKS ====================

void OnMissionEventOpened(std::string_view mission_id, std::string_view mission_name,
                          std::string_view map_id, std::string_view map_name) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (!eng.initialized) {
    return;
  }

  // Stop any previous mission's custom OST cleanly during the load transition.
  if (eng.state == PlaybackState::kPlayingCustom) {
    eng.RequestStopLocked(kFadeOutStopSeconds, false);
  }

  eng.in_mission = true;
  eng.scene_active = false;
  eng.seen_scene_objs = false;
  eng.banner_start_silent_observed = false;
  eng.mission_end_suppressed = false;
  eng.post_stop_debounce_active = false;
  eng.saw_recent_vol_drop = false;

  eng.mission_id = std::string(mission_id);
  eng.mission_name = std::string(mission_name);
  eng.map_id = std::string(map_id);
  eng.map_name = std::string(map_name);

  // Load 3-tier music preset (Mission -> Map -> Global).
  MusicPresetConfig cfg{};
  PresetLoadTier tier = PresetLoadTier::kGlobalDefault;
  std::string label;
  LoadMusicPresetFor(eng.mission_id, eng.map_id, &cfg, &tier, &label);
  eng.active_cfg = cfg;
  eng.loaded_tier = tier;
  eng.loaded_file_label = label;

  REXSYS_INFO("AcfaMusic: Mission '{}' ({}) | Map '{}' -> {} (enabled={}, mode={})",
              eng.mission_id, eng.mission_name, eng.map_name, eng.loaded_file_label,
              eng.active_cfg.enabled ? 1 : 0,
              eng.active_cfg.manual_select ? eng.active_cfg.manual_track_id : "random");
}

void OnMissionExited() {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (!eng.in_mission) {
    return;
  }
  eng.in_mission = false;
  eng.scene_active = false;
  eng.seen_scene_objs = false;
  eng.banner_start_silent_observed = false;
  eng.mission_end_suppressed = false;
  eng.post_stop_debounce_active = false;
  eng.mission_id.clear();
  eng.mission_name.clear();
  eng.map_id.clear();
  eng.map_name.clear();

  // Restore Global Default config for UI display while in Garage/Menu.
  MusicPresetConfig cfg{};
  PresetLoadTier tier = PresetLoadTier::kGlobalDefault;
  std::string label;
  LoadMusicPresetFor("", "", &cfg, &tier, &label);
  eng.active_cfg = cfg;
  eng.loaded_tier = tier;
  eng.loaded_file_label = label;

  if (eng.state == PlaybackState::kPlayingCustom ||
      eng.state == PlaybackState::kFadingOutForGameBgm) {
    eng.RequestStopLocked(kFadeOutStopSeconds, false);
  } else if (eng.state != PlaybackState::kFadingOutStop) {
    eng.state = PlaybackState::kWaitingForMission;
  }
}

void OnSceneObjectCount(uint32_t active_scene_obj_count) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (!eng.in_mission) {
    return;
  }
  if (active_scene_obj_count > 0u) {
    if (!eng.scene_active) {
      eng.scene_active = true;
      eng.seen_scene_objs = true;
      eng.scene_active_since = Clock::now();
    }
    eng.EvaluatePolicyLocked(/*immediate_override=*/false);
  } else {
    eng.scene_active = false;
    if (eng.seen_scene_objs && eng.state == PlaybackState::kPlayingCustom) {
      // Scene tore down (mission ending / loading back to debriefing or retry): fade out cleanly.
      eng.RequestStopLocked(kFadeOutStopSeconds, false);
    }
  }
}

// ==================== NATIVE APPSOUNDSYSTEM HOOKS ====================

void OnGameBgmPlayAttempt(bool started_playing, std::string_view cue_name,
                          uint32_t bgm_vol_0_100) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (!eng.initialized) {
    return;
  }

  eng.game_bgm_volume_pct = std::min(bgm_vol_0_100, 100u);
  if (eng.game_bgm_volume_pct > 0u) {
    eng.last_nonzero_game_vol_pct = eng.game_bgm_volume_pct;
  }

  const std::string clean_cue = TrimAscii(cue_name);
  const std::string lower_cue = ToLowerAscii(clean_cue);

  if (started_playing) {
    eng.game_bgm_active = true;
    eng.game_bgm_cue = clean_cue;
    eng.post_stop_debounce_active = false;

    if (IsNonMissionCue(lower_cue) && eng.state == PlaybackState::kPlayingCustom) {
      // Menu/Garage/Debriefing BGM started: fade out quickly.
      eng.RequestStopLocked(kFadeOutStopSeconds, true);
    } else if (eng.state == PlaybackState::kPlayingCustom) {
      // Crucial user rule: game planned BGM started -> smoothly fade out our OST and yield!
      REXSYS_INFO("AcfaMusic: Game started planned BGM '{}' -> fading out custom OST '{}'",
                  clean_cue, eng.current_track_id);
      eng.RequestStopLocked(kFadeOutForGameSeconds, true);
    } else if (eng.state != PlaybackState::kFadingOutForGameBgm) {
      eng.state = PlaybackState::kYieldingToGameBgm;
    }
  } else {
    // PlayBGM was called with a silent/invalid cue (e.g. m700 "300" or m620/m640/m650 "000")
    // and no native cue is playing -> Banner_START just fired for a silent stage!
    if (eng.in_mission && !eng.game_bgm_active) {
      eng.banner_start_silent_observed = true;
      eng.EvaluatePolicyLocked(/*immediate_override=*/false);
    }
  }
}

void OnGameBgmStopped(uint32_t bgm_vol_0_100) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (!eng.initialized) {
    return;
  }

  eng.game_bgm_volume_pct = std::min(bgm_vol_0_100, 100u);
  eng.game_bgm_active = false;
  eng.game_bgm_cue.clear();

  // Distinguish mission-end fadeout (usa_sub_821EAE60 ramps volume -> 0 then calls StopBGM)
  // from Briefing fadeout during load (before seen_scene_objs) or a mid-mission StopBGM at
  // normal volume so we never start OST on the fade-to-debrief screen.
  if (eng.in_mission && eng.seen_scene_objs && eng.game_bgm_volume_pct == 0u &&
      (eng.saw_recent_vol_drop || eng.last_nonzero_game_vol_pct > 0u)) {
    eng.mission_end_suppressed = true;
    return;
  }

  eng.post_stop_debounce_active = true;
  eng.post_stop_since = Clock::now();
}

void OnGameBgmVolumeChanged(uint32_t bgm_vol_0_100) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  const uint32_t clamped = std::min(bgm_vol_0_100, 100u);
  if (clamped < eng.game_bgm_volume_pct) {
    eng.saw_recent_vol_drop = true;
  } else if (clamped > eng.game_bgm_volume_pct) {
    eng.saw_recent_vol_drop = false;
  }
  eng.game_bgm_volume_pct = clamped;
  if (clamped > 0u) {
    eng.last_nonzero_game_vol_pct = clamped;
  }
}

void OnGameSoundTick(bool game_cue_playing, std::string_view cue_name, uint32_t bgm_state,
                     uint32_t bgm_vol_0_100) {
  auto& eng = GetEngine();
  std::lock_guard<std::mutex> lk(eng.mtx);
  if (!eng.initialized) {
    return;
  }

  const uint32_t clamped_vol = std::min(bgm_vol_0_100, 100u);
  if (clamped_vol < eng.game_bgm_volume_pct) {
    eng.saw_recent_vol_drop = true;
  } else if (clamped_vol > eng.game_bgm_volume_pct) {
    eng.saw_recent_vol_drop = false;
  }
  eng.game_bgm_volume_pct = clamped_vol;
  if (clamped_vol > 0u) {
    eng.last_nonzero_game_vol_pct = clamped_vol;
  }

  // Treat bgm_state 1 or 3 (queued transition to next_bgm_desc) as active planned BGM too,
  // so we never blip custom OST during a native game BGM cross-transition.
  const bool native_active = game_cue_playing || (bgm_state == 1u) || (bgm_state == 3u);
  if (native_active) {
    const std::string clean_cue = TrimAscii(cue_name);
    if (!clean_cue.empty()) {
      eng.game_bgm_cue = clean_cue;
    }
    if (!eng.game_bgm_active) {
      eng.game_bgm_active = true;
      if (eng.state == PlaybackState::kPlayingCustom) {
        REXSYS_INFO("AcfaMusic: Game BGM became active ('{}', state={}) -> fading out custom OST",
                    eng.game_bgm_cue, bgm_state);
        eng.RequestStopLocked(kFadeOutForGameSeconds, true);
      }
    }
  } else if (eng.game_bgm_active) {
    eng.game_bgm_active = false;
    eng.game_bgm_cue.clear();
    if (eng.in_mission && eng.seen_scene_objs && eng.game_bgm_volume_pct == 0u &&
        eng.saw_recent_vol_drop) {
      eng.mission_end_suppressed = true;
    } else {
      eng.post_stop_debounce_active = true;
      eng.post_stop_since = Clock::now();
    }
  }

  // Periodic policy re-evaluation (handles grace window expiry and post-stop debounce expiry).
  if (eng.in_mission && eng.scene_active && eng.active_cfg.enabled && !eng.game_bgm_active &&
      eng.state != PlaybackState::kPlayingCustom &&
      eng.state != PlaybackState::kFadingOutForGameBgm &&
      eng.state != PlaybackState::kFadingOutStop) {
    eng.EvaluatePolicyLocked(/*immediate_override=*/false);
  }
}

}  // namespace acfa::music
