#include "acfa_shader_precompiler.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <format>
#include <fstream>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include <toml++/toml.hpp>

// Use stb_image's built-in RFC 1950 zlib inflater (vendored in rexglue-sdk).
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_NO_JPEG
#define STBI_NO_BMP
#define STBI_NO_PSD
#define STBI_NO_TGA
#define STBI_NO_GIF
#define STBI_NO_PIC
#define STBI_NO_PNM
#define STBI_ONLY_PNG
#include "stb_image.h"

#include "acfa_save_paths.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace acfa {
namespace {

constexpr uint32_t kAcfaTitleId = 0x465307DAu;

constexpr uint32_t kXShaderMagicVS = 0x102A1101u;
constexpr uint32_t kXShaderMagicPS = 0x102A1100u;

constexpr uint32_t kXshMagic = 0x48534558u;   // 'XESH'
constexpr uint32_t kXshVersion = 0x20201219u;
constexpr uint32_t kXpsoMagic = 0x53504558u;  // 'XEPS'
constexpr uint32_t kXpsoApiRtv = 0x54525844u; // 'DXRT'
constexpr uint32_t kXpsoApiRov = 0x4F525844u; // 'DXRO'

inline uint32_t ReadBE32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline uint32_t ByteSwap32(uint32_t v) {
  return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) | ((v & 0x00FF0000u) >> 8) |
         ((v & 0xFF000000u) >> 24);
}

inline uint8_t ReverseBits8(uint8_t b) {
  uint8_t r = 0;
  for (int i = 0; i < 8; ++i) {
    r = static_cast<uint8_t>((r << 1) | ((b >> i) & 1u));
  }
  return r;
}

std::string ToLowerAscii(std::string_view sv) {
  std::string out(sv);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

bool ReadWholeFile(const std::filesystem::path& path, std::vector<uint8_t>& out) {
  std::ifstream f(path, std::ios::binary | std::ios::ate);
  if (!f.is_open()) {
    return false;
  }
  const auto end_pos = f.tellg();
  if (end_pos < 0) {
    return false;
  }
  const size_t size = static_cast<size_t>(end_pos);
  out.resize(size);
  f.seekg(0, std::ios::beg);
  if (size > 0 && !f.read(reinterpret_cast<char*>(out.data()), static_cast<std::streamsize>(size))) {
    out.clear();
    return false;
  }
  return true;
}

bool WriteFileAtomically(const std::filesystem::path& path, const void* data, size_t size,
                         std::string& error_out) {
  std::error_code ec;
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) {
      error_out = std::format("Failed to create directory '{}': {}",
                              path.parent_path().string(), ec.message());
      return false;
    }
  }

  std::filesystem::path tmp_path = path;
  tmp_path += L".tmp";

#if defined(_WIN32)
  HANDLE h = CreateFileW(tmp_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    error_out = std::format("CreateFileW failed for '{}' (err {})", tmp_path.string(),
                            GetLastError());
    return false;
  }
  const uint8_t* ptr = reinterpret_cast<const uint8_t*>(data);
  size_t remaining = size;
  bool ok = true;
  while (remaining > 0) {
    const DWORD chunk = remaining > 0x40000000u ? 0x40000000u : static_cast<DWORD>(remaining);
    DWORD written = 0;
    if (!WriteFile(h, ptr, chunk, &written, nullptr) || written == 0) {
      error_out = std::format("WriteFile failed for '{}' (err {})", tmp_path.string(),
                              GetLastError());
      ok = false;
      break;
    }
    ptr += written;
    remaining -= written;
  }
  if (ok) {
    FlushFileBuffers(h);
  }
  CloseHandle(h);
  if (!ok) {
    DeleteFileW(tmp_path.c_str());
    return false;
  }
  if (!MoveFileExW(tmp_path.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
    error_out = std::format("MoveFileExW failed for '{}' (err {})", path.string(),
                            GetLastError());
    DeleteFileW(tmp_path.c_str());
    return false;
  }
  return true;
#else
  std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
  if (!out.is_open()) {
    error_out = "Failed to open temporary file for writing";
    return false;
  }
  if (size > 0) {
    out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
  }
  out.flush();
  if (!out.good()) {
    out.close();
    std::filesystem::remove(tmp_path, ec);
    error_out = "Failed to write temporary file";
    return false;
  }
  out.close();
  std::filesystem::rename(tmp_path, path, ec);
  if (ec) {
    std::filesystem::remove(tmp_path, ec);
    error_out = ec.message();
    return false;
  }
  return true;
#endif
}

struct Bnd3Entry {
  std::string name;
  std::vector<uint8_t> data;
};

bool ParseBnd3Smart(const uint8_t* raw, size_t raw_size, std::vector<Bnd3Entry>& out) {
  if (!raw || raw_size < 32 || std::memcmp(raw, "BND3", 4) != 0) {
    return false;
  }
  const uint8_t fmt_raw = raw[0x0C];
  const uint32_t count = ReadBE32(raw + 16);
  // AC:FA uses both standard BE format bytes (0x24, 0x2C) and bit-reversed format bytes
  // (0xE0=rev 0x07, 0xF0=rev 0x0F, 0x70, 0x74, 0x54, 0x64) inside nested shader BNDs.
  uint8_t fmt = fmt_raw;
  if (fmt_raw == 0xE0u || fmt_raw == 0xF0u || fmt_raw == 0x70u || fmt_raw == 0x74u ||
      fmt_raw == 0x54u || fmt_raw == 0x64u) {
    fmt = ReverseBits8(fmt_raw);
  }
  const bool has_id = (fmt & 0x02u) != 0;
  const bool has_name = (fmt & 0x0Cu) != 0;
  const bool has_comp = (fmt & 0x20u) != 0;
  const size_t stride = 12u + (has_id ? 4u : 0u) + (has_name ? 4u : 0u) + (has_comp ? 4u : 0u);
  if (32ull + static_cast<uint64_t>(count) * stride > raw_size) {
    return false;
  }

  out.clear();
  out.reserve(count);
  size_t pos = 32;
  for (uint32_t i = 0; i < count; ++i, pos += stride) {
    const uint8_t* e = raw + pos;
    const uint32_t csize = ReadBE32(e + 4);
    const uint32_t doff = ReadBE32(e + 8);
    size_t p = 12;
    if (has_id) p += 4;
    const uint32_t noff = has_name ? ReadBE32(e + p) : 0u;
    if (has_name) p += 4;
    const uint32_t usize = has_comp ? ReadBE32(e + p) : csize;

    if (static_cast<uint64_t>(doff) + csize > raw_size) {
      continue;
    }

    Bnd3Entry ent;
    if (has_name && noff > 0 && noff < raw_size) {
      const char* ns = reinterpret_cast<const char*>(raw + noff);
      const size_t nmax = std::min<size_t>(raw_size - noff, 512u);
      ent.name.assign(ns, strnlen(ns, nmax));
    } else {
      ent.name = std::format("e{}", i);
    }

    const uint8_t* payload = raw + doff;
    const bool looks_zlib =
        csize >= 2 && payload[0] == 0x78 &&
        (payload[1] == 0x9C || payload[1] == 0xDA || payload[1] == 0x01);
    if ((has_comp && usize != csize && csize > 0) || looks_zlib) {
      constexpr uint32_t kMaxBndEntryBytes = 64u * 1024u * 1024u;
      if (csize <= kMaxBndEntryBytes && usize <= kMaxBndEntryBytes) {
        int out_len = 0;
        const uint64_t hint64 = std::min<uint64_t>(
            std::max<uint64_t>(usize, static_cast<uint64_t>(csize) * 2ull), kMaxBndEntryBytes);
        const int hint = static_cast<int>(std::max<uint64_t>(hint64, 64ull));
        char* decoded = stbi_zlib_decode_malloc_guesssize(
            reinterpret_cast<const char*>(payload), static_cast<int>(csize), hint, &out_len);
        if (decoded && out_len > 0) {
          ent.data.resize(static_cast<size_t>(out_len));
          std::memcpy(ent.data.data(), decoded, static_cast<size_t>(out_len));
          stbi_image_free(decoded);
        } else {
          if (decoded) stbi_image_free(decoded);
          ent.data.assign(payload, payload + csize);
        }
      } else {
        ent.data.assign(payload, payload + csize);
      }
    } else {
      ent.data.assign(payload, payload + csize);
    }

    out.push_back(std::move(ent));
  }
  return true;
}

bool ExtractXShaderMicrocode(const std::string& name, const uint8_t* data, size_t size,
                             ExtractedShader& out) {
  if (!data || size < 32) {
    return false;
  }
  const uint32_t magic = ReadBE32(data + 0x00);
  if (magic != kXShaderMagicVS && magic != kXShaderMagicPS) {
    return false;
  }
  const uint32_t cached_size = ReadBE32(data + 0x04);
  const uint32_t phys_size = ReadBE32(data + 0x08);
  const uint32_t desc_off = ReadBE32(data + 0x18);
  if (static_cast<uint64_t>(cached_size) + phys_size > size ||
      static_cast<uint64_t>(desc_off) + 8 > cached_size) {
    return false;
  }

  const uint32_t ucode_off = ReadBE32(data + desc_off);
  const uint32_t ucode_size = ReadBE32(data + desc_off + 4);
  if (ucode_size == 0 || (ucode_size % 4u) != 0 ||
      static_cast<uint64_t>(ucode_off) + ucode_size > phys_size) {
    return false;
  }

  const uint8_t* ucode_ptr = data + cached_size + ucode_off;
  const size_t dword_count = ucode_size / 4u;

  out.type = (magic == kXShaderMagicVS) ? rex::gpu::d3d12::OfflineShaderType::kVertex
                                        : rex::gpu::d3d12::OfflineShaderType::kPixel;
  out.ucode_dwords_be.resize(dword_count);
  std::memcpy(out.ucode_dwords_be.data(), ucode_ptr, ucode_size);
  out.ucode_data_hash = rex::gpu::d3d12::ComputeXenosStorageHash(ucode_ptr, ucode_size);
  out.name = name;
  out.interpolator_mask_hint = 0;
  out.param_gen_pos_hint = 0xFFFFFFFFu;
  out.num_reg_hint = 0;
  out.is_alpha_blended_hint = false;

  if (static_cast<uint64_t>(desc_off) + 12 <= cached_size) {
    const uint32_t sq_program_cntl = ReadBE32(data + desc_off + 8);
    if (magic == kXShaderMagicVS) {
      out.num_reg_hint = sq_program_cntl & 0x3Fu;
    } else {
      out.num_reg_hint = (sq_program_cntl >> 8) & 0x3Fu;
    }
  }
  if (magic == kXShaderMagicPS && static_cast<uint64_t>(desc_off) + 28 <= cached_size) {
    const uint32_t tail6 = ReadBE32(data + desc_off + 24);
    const uint32_t lo = tail6 & 0xFFFFu;
    const uint32_t hi = (tail6 >> 16) & 0xFFFFu;
    if (hi != 0) {
      out.interpolator_mask_hint = hi;
      const uint32_t extra = lo & ~hi;
      if (extra != 0) {
        out.param_gen_pos_hint = static_cast<uint32_t>(std::countr_zero(extra));
      }
    } else {
      out.interpolator_mask_hint = lo;
    }
  }

  if (magic == kXShaderMagicPS) {
    const std::string lower = ToLowerAscii(name);
    if (lower.find("alpha") != std::string::npos || lower.find("blend") != std::string::npos ||
        lower.find("water") != std::string::npos || lower.find("sfx_") != std::string::npos ||
        lower.find("decal") != std::string::npos) {
      out.is_alpha_blended_hint = true;
    }
  }
  return true;
}

#pragma pack(push, 1)
struct XshFileHeader {
  uint32_t magic;
  uint32_t version_be;
};
struct XshShaderHeader {
  uint64_t ucode_data_hash;
  uint32_t ucode_dword_count : 31;
  uint32_t type : 1;
};
struct XpsoFileHeader {
  uint32_t magic;
  uint32_t magic_api;
  uint32_t version_be;
};
#pragma pack(pop)
static_assert(sizeof(XshFileHeader) == 8);
static_assert(sizeof(XshShaderHeader) == 12);
static_assert(sizeof(XpsoFileHeader) == 12);

void LoadExistingXshFile(const std::filesystem::path& xsh_path,
                         std::vector<ExtractedShader>& shaders_out) {
  std::vector<uint8_t> buf;
  if (!ReadWholeFile(xsh_path, buf) || buf.size() < sizeof(XshFileHeader)) {
    return;
  }
  XshFileHeader hdr{};
  std::memcpy(&hdr, buf.data(), sizeof(hdr));
  if (hdr.magic != kXshMagic || ByteSwap32(hdr.version_be) != kXshVersion) {
    return;
  }
  size_t pos = sizeof(XshFileHeader);
  while (pos + sizeof(XshShaderHeader) <= buf.size()) {
    XshShaderHeader sh{};
    std::memcpy(&sh, buf.data() + pos, sizeof(sh));
    pos += sizeof(sh);
    const size_t byte_count = static_cast<size_t>(sh.ucode_dword_count) * sizeof(uint32_t);
    if (pos + byte_count > buf.size()) {
      break;
    }
    const uint64_t computed = rex::gpu::d3d12::ComputeXenosStorageHash(buf.data() + pos, byte_count);
    if (computed != sh.ucode_data_hash) {
      break;
    }
    ExtractedShader in;
    in.type = (sh.type == 0) ? rex::gpu::d3d12::OfflineShaderType::kVertex
                             : rex::gpu::d3d12::OfflineShaderType::kPixel;
    in.ucode_data_hash = sh.ucode_data_hash;
    in.ucode_dwords_be.resize(sh.ucode_dword_count);
    if (byte_count > 0) {
      std::memcpy(in.ucode_dwords_be.data(), buf.data() + pos, byte_count);
    }
    shaders_out.push_back(std::move(in));
    pos += byte_count;
  }
}

void LoadXpsoFile(const std::filesystem::path& xpso_path, uint32_t expected_version,
                  bool allow_rov,
                  std::vector<rex::gpu::d3d12::OfflineStoredPipelineRecord>& psos_out) {
  std::vector<uint8_t> buf;
  if (!ReadWholeFile(xpso_path, buf) || buf.size() < sizeof(XpsoFileHeader)) {
    return;
  }
  XpsoFileHeader hdr{};
  std::memcpy(&hdr, buf.data(), sizeof(hdr));
  const uint32_t expected_api = allow_rov ? kXpsoApiRov : kXpsoApiRtv;
  const uint32_t file_version = ByteSwap32(hdr.version_be);
  if (hdr.magic != kXpsoMagic || hdr.magic_api != expected_api ||
      file_version != expected_version) {
    return;
  }
  const size_t count =
      (buf.size() - sizeof(XpsoFileHeader)) / sizeof(rex::gpu::d3d12::OfflineStoredPipelineRecord);
  psos_out.reserve(psos_out.size() + count);
  for (size_t i = 0; i < count; ++i) {
    const uint8_t* rec_ptr =
        buf.data() + sizeof(XpsoFileHeader) +
        i * sizeof(rex::gpu::d3d12::OfflineStoredPipelineRecord);
    uint64_t stored_hash = 0;
    std::memcpy(&stored_hash, rec_ptr, sizeof(stored_hash));
    const uint64_t computed_hash = rex::gpu::d3d12::ComputeXenosStorageHash(
        rec_ptr + sizeof(uint64_t),
        sizeof(rex::gpu::d3d12::OfflineStoredPipelineRecord) - sizeof(uint64_t));
    if (computed_hash != stored_hash) {
      break;
    }
    rex::gpu::d3d12::OfflineStoredPipelineRecord rec{};
    std::memcpy(rec.bytes, rec_ptr, sizeof(rec.bytes));
    psos_out.push_back(rec);
  }
}

bool WriteMergedXshFile(const std::filesystem::path& xsh_path,
                        const std::vector<ExtractedShader>& shaders,
                        const std::unordered_set<uint64_t>& keep_hashes,
                        std::string& error_out) {
  std::vector<uint8_t> out;
  out.reserve(sizeof(XshFileHeader) + shaders.size() * 512);
  XshFileHeader hdr{};
  hdr.magic = kXshMagic;
  hdr.version_be = ByteSwap32(kXshVersion);
  out.insert(out.end(), reinterpret_cast<const uint8_t*>(&hdr),
             reinterpret_cast<const uint8_t*>(&hdr) + sizeof(hdr));

  std::unordered_set<uint64_t> written;
  written.reserve(shaders.size());
  for (const auto& s : shaders) {
    if (s.ucode_dwords_be.empty()) {
      continue;
    }
    if (!keep_hashes.empty() && keep_hashes.find(s.ucode_data_hash) == keep_hashes.end()) {
      continue;
    }
    if (!written.insert(s.ucode_data_hash).second) {
      continue;
    }
    XshShaderHeader sh{};
    std::memset(&sh, 0, sizeof(sh));
    sh.ucode_data_hash = s.ucode_data_hash;
    sh.ucode_dword_count = static_cast<uint32_t>(s.ucode_dwords_be.size());
    sh.type = (s.type == rex::gpu::d3d12::OfflineShaderType::kVertex) ? 0u : 1u;
    out.insert(out.end(), reinterpret_cast<const uint8_t*>(&sh),
               reinterpret_cast<const uint8_t*>(&sh) + sizeof(sh));
    const uint8_t* raw_ptr = reinterpret_cast<const uint8_t*>(s.ucode_dwords_be.data());
    const size_t raw_len = s.ucode_dwords_be.size() * sizeof(uint32_t);
    out.insert(out.end(), raw_ptr, raw_ptr + raw_len);
  }
  return WriteFileAtomically(xsh_path, out.data(), out.size(), error_out);
}

bool WriteVerifiedXpsoFile(
    const std::filesystem::path& xpso_path, uint32_t storage_version, bool edram_rov_used,
    const std::vector<rex::gpu::d3d12::OfflineStoredPipelineRecord>& valid_psos,
    std::string& error_out) {
  std::vector<uint8_t> out;
  out.reserve(sizeof(XpsoFileHeader) +
              valid_psos.size() * sizeof(rex::gpu::d3d12::OfflineStoredPipelineRecord));
  XpsoFileHeader hdr{};
  hdr.magic = kXpsoMagic;
  hdr.magic_api = edram_rov_used ? kXpsoApiRov : kXpsoApiRtv;
  hdr.version_be = ByteSwap32(storage_version);
  out.insert(out.end(), reinterpret_cast<const uint8_t*>(&hdr),
             reinterpret_cast<const uint8_t*>(&hdr) + sizeof(hdr));
  for (const auto& rec : valid_psos) {
    out.insert(out.end(), rec.bytes, rec.bytes + sizeof(rec.bytes));
  }
  return WriteFileAtomically(xpso_path, out.data(), out.size(), error_out);
}

bool WritePrecompileStateIni(const std::filesystem::path& ini_path,
                             const AcfaPrecompileSummary& s, std::string& error_out) {
  std::string text;
  text.reserve(512);
  text += "version=1\n";
  text += std::format("vendor_id=0x{:04x}\n", s.adapter.vendor_id);
  text += std::format("device_id=0x{:04x}\n", s.adapter.device_id);
  text += std::format("subsys_id=0x{:08x}\n", s.adapter.subsys_id);
  text += std::format("revision=0x{:02x}\n", s.adapter.revision);
  text += std::format("umd_driver_version=0x{:016x}\n", s.adapter.umd_driver_version);
  text += std::format("pipeline_storage_version=0x{:08x}\n", s.pipeline_storage_version);
  text += std::format("resolution_scale_x={}\n", s.effective_scale_x);
  text += std::format("resolution_scale_y={}\n", s.effective_scale_y);
  text += std::format("resolution_scale_x_denom={}\n", s.effective_scale_x_denom);
  text += std::format("resolution_scale_y_denom={}\n", s.effective_scale_y_denom);
  text += std::format("disable_2x_msaa={}\n", s.disable_2x_msaa ? 1 : 0);
  text += std::format("shadow_pancaking={}\n", s.shadow_pancaking ? 1 : 0);
  text += std::format("catalog_hash=0x{:016x}\n", s.catalog_hash);
  text += std::format("boot2nd_hash=0x{:016x}\n", s.boot2nd_hash);
  text += std::format("compiled_shaders={}\n", s.compiled_shaders);
  text += std::format("compiled_psos={}\n", s.compiled_psos);
  text += std::format("plib_size_bytes={}\n", s.plib_size_bytes);
  return WriteFileAtomically(ini_path, text.data(), text.size(), error_out);
}

}  // namespace

uint64_t ComputeFileFnv1a64(const std::filesystem::path& path) {
  if (path.empty()) {
    return 0;
  }
  std::vector<uint8_t> data;
  if (!ReadWholeFile(path, data)) {
    return 0;
  }
  uint64_t h = 0xcbf29ce484222325ULL;
  for (uint8_t b : data) {
    h ^= static_cast<uint64_t>(b);
    h *= 0x100000001b3ULL;
  }
  return h;
}

bool LoadAcfaTomlGpuSettings(const std::filesystem::path& toml_path, AcfaTomlGpuSettings& out,
                             std::string& error_out) {
  out = AcfaTomlGpuSettings{};
  if (toml_path.empty()) {
    return true;
  }
  std::error_code ec;
  if (!std::filesystem::exists(toml_path, ec)) {
    return true;
  }
  try {
    std::ifstream toml_in(toml_path, std::ios::binary);
    if (!toml_in) {
      return true;
    }
    toml::table tbl = toml::parse(toml_in, std::wstring_view(toml_path.wstring()));
    if (auto app = tbl["app"].as_table()) {
      if (auto v = (*app)["user_root"].value<std::string>()) {
        out.user_root_override = *v;
      }
    }
    if (auto gpu = tbl["gpu"].as_table()) {
      if (auto v = (*gpu)["resolution_scale_x"].value<int64_t>()) {
        out.resolution_scale_x = static_cast<uint32_t>(std::clamp<int64_t>(*v, 1, 16));
      }
      if (auto v = (*gpu)["resolution_scale_y"].value<int64_t>()) {
        out.resolution_scale_y = static_cast<uint32_t>(std::clamp<int64_t>(*v, 1, 16));
      }
      if (auto v = (*gpu)["resolution_scale_x_denom"].value<int64_t>()) {
        out.resolution_scale_x_denom = static_cast<uint32_t>(std::clamp<int64_t>(*v, 1, 4));
      }
      if (auto v = (*gpu)["resolution_scale_y_denom"].value<int64_t>()) {
        out.resolution_scale_y_denom = static_cast<uint32_t>(std::clamp<int64_t>(*v, 1, 4));
      }
      if (auto xenos = (*gpu)["xenos"].as_table()) {
        if (auto v = (*xenos)["native_2x_msaa"].value<bool>()) {
          out.native_2x_msaa = *v;
        }
        if (auto v = (*xenos)["disable_2x_msaa"].value<bool>()) {
          out.disable_2x_msaa = *v;
        }
        if (auto v = (*xenos)["shadow_pancaking"].value<bool>()) {
          out.shadow_pancaking = *v;
        }
        if (auto v = (*xenos)["gamma_render_target_as_unorm16"].value<bool>()) {
          out.gamma_render_target_as_unorm16 = *v;
        }
        if (auto v = (*xenos)["depth_float24_round"].value<bool>()) {
          out.depth_float24_round = *v;
        }
        if (auto v = (*xenos)["depth_float24_convert_in_pixel_shader"].value<bool>()) {
          out.depth_float24_convert_in_pixel_shader = *v;
        }
      }
      if (auto d3d12 = (*gpu)["d3d12"].as_table()) {
        if (auto v = (*d3d12)["adapter"].value<int64_t>()) {
          out.adapter_index = static_cast<int32_t>(*v);
        }
        if (auto v = (*d3d12)["bindless"].value<bool>()) {
          out.bindless = *v;
        }
        if (auto v = (*d3d12)["render_target_path"].value<std::string>()) {
          out.render_target_path = *v;
        }
        if (auto v = (*d3d12)["dxbc_source_map"].value<bool>()) {
          out.dxbc_source_map = *v;
        }
        if (auto v = (*d3d12)["dxbc_switch"].value<bool>()) {
          out.dxbc_switch = *v;
        }
        if (auto v = (*d3d12)["use_fuzzy_alpha_epsilon"].value<bool>()) {
          out.use_fuzzy_alpha_epsilon = *v;
        }
        if (auto v = (*d3d12)["draw_resolution_scaled_texture_offsets"].value<bool>()) {
          out.draw_resolution_scaled_texture_offsets = *v;
        }
        if (auto v = (*d3d12)["tessellation_wireframe"].value<bool>()) {
          out.tessellation_wireframe = *v;
        }
      }
    }
    return true;
  } catch (const toml::parse_error& err) {
    error_out = std::format("Failed to parse TOML '{}': {}", toml_path.string(), err.description());
    return false;
  }
}

bool ExtractAcfaShaders(const std::filesystem::path& game_data_root,
                        std::vector<ExtractedShader>& shaders_out,
                        AcfaBindExtractStats& stats_out, std::string& error_out,
                        const PrecompileProgressFn& progress_cb) {
  stats_out = AcfaBindExtractStats{};
  const std::array<std::filesystem::path, 2> bind_files = {
      game_data_root / "bind" / "boot.bnd",
      game_data_root / "bind" / "boot_2nd.bnd",
  };

  auto ingest_blob = [&](const std::string& name, const std::vector<uint8_t>& blob) {
    if (ToLowerAscii(name).ends_with(".mtd")) {
      ++stats_out.mtd_count;
      return;
    }
    ExtractedShader s;
    if (ExtractXShaderMicrocode(name, blob.data(), blob.size(), s)) {
      if (s.type == rex::gpu::d3d12::OfflineShaderType::kVertex) {
        ++stats_out.xvu_count;
      } else {
        ++stats_out.xpu_count;
      }
      shaders_out.push_back(std::move(s));
    }
  };

  uint32_t done_files = 0;
  for (const auto& bpath : bind_files) {
    std::vector<uint8_t> buf;
    if (ReadWholeFile(bpath, buf)) {
      std::vector<Bnd3Entry> top_entries;
      if (ParseBnd3Smart(buf.data(), buf.size(), top_entries)) {
        for (const auto& ent : top_entries) {
          const std::string lower = ToLowerAscii(ent.name);
          if (ent.data.size() >= 32 && std::memcmp(ent.data.data(), "BND3", 4) == 0 &&
              lower.find("shader") != std::string::npos) {
            std::vector<Bnd3Entry> nested;
            if (ParseBnd3Smart(ent.data.data(), ent.data.size(), nested)) {
              ++stats_out.archives_found;
              for (const auto& sub : nested) {
                ingest_blob(sub.name, sub.data);
              }
            }
          } else {
            ingest_blob(ent.name, ent.data);
          }
        }
      }
    }
    ++done_files;
    if (progress_cb) {
      progress_cb("Extracting AC:FA shader archives", done_files,
                  static_cast<uint32_t>(bind_files.size()),
                  std::format("{} XVUs, {} XPUs, {} MTDs", stats_out.xvu_count,
                              stats_out.xpu_count, stats_out.mtd_count));
    }
  }

  if (stats_out.archives_found == 0 || (stats_out.xvu_count + stats_out.xpu_count) == 0) {
    error_out = "No X360 shader archives could be extracted from bind/boot.bnd or bind/boot_2nd.bnd.";
    return false;
  }
  return true;
}

AcfaPrecompileSummary RunAcfaShaderPrecompile(const AcfaPrecompileOptions& options,
                                              const PrecompileProgressFn& progress_cb) {
  const auto start_tp = std::chrono::steady_clock::now();
  AcfaPrecompileSummary summary;
  summary.pipeline_storage_version = rex::gpu::d3d12::GetCombinedPipelineStorageVersion();

  auto emit = [&](const std::string& stage, uint32_t done, uint32_t total,
                  const std::string& detail) {
    if (progress_cb) {
      progress_cb(stage, done, total, detail);
    }
  };

  AcfaTomlGpuSettings toml_cfg;
  if (!LoadAcfaTomlGpuSettings(options.config_file, toml_cfg, summary.error)) {
    return summary;
  }

  std::filesystem::path user_root = options.user_root;
  if (user_root.empty() && !toml_cfg.user_root_override.empty()) {
    user_root = std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(toml_cfg.user_root_override.data()),
        toml_cfg.user_root_override.size()));
  }
  if (user_root.empty()) {
    user_root = GetCentralUserRoot();
  }
  if (user_root.empty()) {
    summary.error = "Unable to resolve user_root directory.";
    return summary;
  }

  const std::filesystem::path cache_root = user_root / "cache";
  const std::filesystem::path shareable_root = cache_root / "shaders" / "shareable";
  const std::filesystem::path local_root = cache_root / "shaders" / "local";
  const std::filesystem::path plib_path = local_root / "d3d12_pso_cache.plib";
  const std::filesystem::path xsh_path =
      shareable_root / std::format("{:08X}.xsh", kAcfaTitleId);

  summary.catalog_hash = ComputeFileFnv1a64(options.catalog_path);
  summary.boot2nd_hash = ComputeFileFnv1a64(options.game_data_root / "bind" / "boot_2nd.bnd");

  std::vector<ExtractedShader> all_shaders;
  all_shaders.reserve(1024);
  emit("Loading existing shader cache", 0, 1, "");
  LoadExistingXshFile(xsh_path, all_shaders);
  const size_t existing_xsh_count = all_shaders.size();
  emit("Loading existing shader cache", 1, 1,
       std::format("{} cached shaders", existing_xsh_count));

  AcfaBindExtractStats ext_stats;
  if (!ExtractAcfaShaders(options.game_data_root, all_shaders, ext_stats, summary.error,
                          progress_cb)) {
    return summary;
  }
  summary.extracted_xvu = ext_stats.xvu_count;
  summary.extracted_xpu = ext_stats.xpu_count;
  summary.parsed_mtds = ext_stats.mtd_count;

  // AC:FA's G-Buffer MRT, Z-Prepass, and Terrain Tessellation rely on the RTV path across all
  // vendors (NVIDIA/AMD/Intel). Default empty render_target_path to "rtv" so Intel GPUs don't
  // silently flip to ROV and mismatch the RTV catalog/user cache.
  if (toml_cfg.render_target_path.empty()) {
    toml_cfg.render_target_path = "rtv";
  }
  const bool prefer_rov = (toml_cfg.render_target_path == "rov");
  const std::filesystem::path user_xpso_path =
      shareable_root /
      std::format("{:08X}.{}.d3d12.xpso", kAcfaTitleId, prefer_rov ? "rov" : "rtv");

  std::vector<rex::gpu::d3d12::OfflineStoredPipelineRecord> all_psos;
  emit("Loading PSO catalog", 0, 1, "");
  if (!options.catalog_path.empty()) {
    LoadXpsoFile(options.catalog_path, summary.pipeline_storage_version, prefer_rov, all_psos);
  }
  LoadXpsoFile(user_xpso_path, summary.pipeline_storage_version, prefer_rov, all_psos);
  emit("Loading PSO catalog", 1, 1, std::format("{} catalog/user PSOs", all_psos.size()));

  std::vector<rex::gpu::d3d12::OfflineShaderView> shader_views;
  shader_views.reserve(all_shaders.size());
  for (const ExtractedShader& s : all_shaders) {
    rex::gpu::d3d12::OfflineShaderView v{};
    v.type = s.type;
    v.ucode_data_hash = s.ucode_data_hash;
    v.ucode_dwords_be = s.ucode_dwords_be.data();
    v.ucode_dword_count = static_cast<uint32_t>(s.ucode_dwords_be.size());
    v.name = s.name.empty() ? nullptr : s.name.c_str();
    v.interpolator_mask_hint = s.interpolator_mask_hint;
    v.param_gen_pos_hint = s.param_gen_pos_hint;
    v.num_reg_hint = s.num_reg_hint;
    v.is_alpha_blended_hint = s.is_alpha_blended_hint;
    shader_views.push_back(v);
  }

  const std::wstring plib_path_w = plib_path.wstring();
  rex::gpu::d3d12::OfflinePrecompileParams pre_cfg{};
  pre_cfg.plib_path = plib_path_w.c_str();
  pre_cfg.adapter_index = toml_cfg.adapter_index;
  pre_cfg.force_rebuild = options.force;
  pre_cfg.resolution_scale_x = toml_cfg.resolution_scale_x;
  pre_cfg.resolution_scale_y = toml_cfg.resolution_scale_y;
  pre_cfg.resolution_scale_x_denom = toml_cfg.resolution_scale_x_denom;
  pre_cfg.resolution_scale_y_denom = toml_cfg.resolution_scale_y_denom;
  pre_cfg.bindless = toml_cfg.bindless;
  pre_cfg.render_target_path =
      toml_cfg.render_target_path.empty() ? nullptr : toml_cfg.render_target_path.c_str();
  pre_cfg.native_2x_msaa = toml_cfg.native_2x_msaa;
  pre_cfg.disable_2x_msaa = toml_cfg.disable_2x_msaa;
  pre_cfg.gamma_render_target_as_unorm16 = toml_cfg.gamma_render_target_as_unorm16;
  pre_cfg.depth_float24_round = toml_cfg.depth_float24_round;
  pre_cfg.depth_float24_convert_in_pixel_shader = toml_cfg.depth_float24_convert_in_pixel_shader;
  pre_cfg.shadow_pancaking = toml_cfg.shadow_pancaking;
  pre_cfg.dxbc_source_map = toml_cfg.dxbc_source_map;
  pre_cfg.dxbc_switch = toml_cfg.dxbc_switch;
  pre_cfg.use_fuzzy_alpha_epsilon = toml_cfg.use_fuzzy_alpha_epsilon;
  pre_cfg.draw_resolution_scaled_texture_offsets = toml_cfg.draw_resolution_scaled_texture_offsets;
  pre_cfg.tessellation_wireframe = toml_cfg.tessellation_wireframe;
  pre_cfg.worker_threads = 0;
  pre_cfg.synthesize_missing_psos = true;
  pre_cfg.synthesize_acfa_gbuf_mrt = true;
  pre_cfg.synthesize_acfa_terrain_tess = true;

  struct CallbackCtx {
    const PrecompileProgressFn* progress_cb = nullptr;
    std::vector<rex::gpu::d3d12::OfflineStoredPipelineRecord> valid_psos;
    std::unordered_set<uint64_t> valid_shader_hashes;
  };
  CallbackCtx cb_ctx;
  cb_ctx.progress_cb = &progress_cb;

  rex::gpu::d3d12::OfflinePrecompileCallbacks cbs{};
  cbs.user_data = &cb_ctx;
  cbs.on_progress = [](void* ud, const char* stage, uint32_t done, uint32_t total,
                       const char* detail) {
    auto* ctx = static_cast<CallbackCtx*>(ud);
    if (ctx->progress_cb && *ctx->progress_cb) {
      (*ctx->progress_cb)(stage ? std::string(stage) : std::string(), done, total,
                          detail ? std::string(detail) : std::string());
    }
  };
  cbs.on_valid_pso = [](void* ud, const rex::gpu::d3d12::OfflineStoredPipelineRecord* rec) {
    if (rec) {
      static_cast<CallbackCtx*>(ud)->valid_psos.push_back(*rec);
    }
  };
  cbs.on_valid_shader = [](void* ud, uint64_t ucode_hash) {
    static_cast<CallbackCtx*>(ud)->valid_shader_hashes.insert(ucode_hash);
  };

  rex::gpu::d3d12::OfflinePrecompileResult res = rex::gpu::d3d12::RunOfflineD3D12Precompile(
      pre_cfg, shader_views.data(), shader_views.size(), all_psos.data(), all_psos.size(), &cbs);
  if (!res.ok) {
    summary.error =
        res.error[0] != '\0' ? std::string(res.error) : "Offline D3D12 precompilation failed.";
    return summary;
  }

  summary.adapter = res.adapter;
  summary.effective_scale_x = res.effective_scale_x;
  summary.effective_scale_y = res.effective_scale_y;
  summary.effective_scale_x_denom = res.effective_scale_x_denom;
  summary.effective_scale_y_denom = res.effective_scale_y_denom;
  summary.disable_2x_msaa = toml_cfg.disable_2x_msaa;
  summary.shadow_pancaking = toml_cfg.shadow_pancaking;
  summary.compiled_shaders = res.compiled_shaders;
  summary.compiled_psos = res.compiled_psos;
  summary.library_hits = res.library_hits;
  summary.newly_compiled = res.newly_compiled;
  summary.plib_size_bytes = res.plib_size_bytes;

  emit("Updating shareable shader cache", 0, 2, "");
  for (size_t i = 0; i < existing_xsh_count; ++i) {
    cb_ctx.valid_shader_hashes.insert(all_shaders[i].ucode_data_hash);
  }
  if (!WriteMergedXshFile(xsh_path, all_shaders, cb_ctx.valid_shader_hashes, summary.error)) {
    return summary;
  }
  emit("Updating shareable shader cache", 1, 2, "");

  const std::filesystem::path final_xpso_path =
      shareable_root /
      std::format("{:08X}.{}.d3d12.xpso", kAcfaTitleId, res.edram_rov_used ? "rov" : "rtv");
  if (!WriteVerifiedXpsoFile(final_xpso_path, res.pipeline_storage_version, res.edram_rov_used,
                             cb_ctx.valid_psos, summary.error)) {
    return summary;
  }
  emit("Updating shareable shader cache", 2, 2, "");

  const std::filesystem::path state_ini_path = local_root / "precompile_state.ini";
  if (!WritePrecompileStateIni(state_ini_path, summary, summary.error)) {
    return summary;
  }

  if (options.bake_pbr) {
    AcfaPrecompileSummary pbr_summary = RunAcfaNeuralPbrPrebakeOnly(options, progress_cb);
    if (!pbr_summary.ok) {
      summary.error = pbr_summary.error;
      return summary;
    }
    summary.pbr_unique_textures = pbr_summary.pbr_unique_textures;
    summary.pbr_normals_baked = pbr_summary.pbr_normals_baked;
    summary.pbr_normals_cached = pbr_summary.pbr_normals_cached;
    summary.pbr_specs_baked = pbr_summary.pbr_specs_baked;
    summary.pbr_specs_cached = pbr_summary.pbr_specs_cached;
    summary.pbr_used_directml = pbr_summary.pbr_used_directml;
  }

  const auto end_tp = std::chrono::steady_clock::now();
  summary.elapsed_ms = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(end_tp - start_tp).count());
  summary.ok = true;
  return summary;
}

namespace {

struct ExtractedXprRaw {
  std::string name;
  uint32_t tf0_fc[6]{};
  std::vector<uint8_t> tf0_data;
  bool has_tf1 = false;
  uint32_t tf1_fc[6]{};
  std::vector<uint8_t> tf1_data;
  bool has_native_normal_sibling = false;
};

bool ParseFirstXpr2Tx2d(const uint8_t* data, size_t size, uint32_t out_fc[6],
                        const uint8_t*& out_tex_ptr, uint32_t& out_tex_size) {
  if (!data || size < 32 || std::memcmp(data, "XPR2", 4) != 0) {
    return false;
  }
  const uint32_t hdr_size = ReadBE32(data + 4);
  const uint32_t data_size = ReadBE32(data + 8);
  const uint32_t res_count = ReadBE32(data + 12);
  if (res_count == 0 || res_count > 4096u || 12ull + hdr_size >= size || data_size == 0) {
    return false;
  }
  const size_t data_off = 12ull + hdr_size;
  const uint32_t avail_data = static_cast<uint32_t>(std::min<size_t>(data_size, size - data_off));

  for (uint32_t ri = 0; ri < res_count; ++ri) {
    const size_t ent_off = 16ull + static_cast<size_t>(ri) * 16ull;
    if (ent_off + 16ull > size) {
      break;
    }
    if (std::memcmp(data + ent_off, "TX2D", 4) != 0) {
      continue;
    }
    const uint32_t roff = ReadBE32(data + ent_off + 4);
    const size_t rbase = 12ull + roff;
    if (rbase + 52ull > size) {
      continue;
    }
    // D3DBaseTexture has 7 header dwords + 6 Xenos fetch-constant dwords at +28 (0x1C).
    for (int k = 0; k < 6; ++k) {
      out_fc[k] = ReadBE32(data + rbase + 28ull + static_cast<size_t>(k) * 4ull);
    }
    out_tex_ptr = data + data_off;
    out_tex_size = avail_data;
    return true;
  }
  return false;
}

std::string StemLowerFromArchiveName(const std::string& name) {
  std::string base = name;
  const size_t slash = base.find_last_of("/\\");
  if (slash != std::string::npos) {
    base = base.substr(slash + 1);
  }
  const size_t dot = base.find_last_of('.');
  if (dot != std::string::npos) {
    base = base.substr(0, dot);
  }
  return ToLowerAscii(base);
}

bool IsNonAlbedoTextureStem(const std::string& stem_lower) {
  static constexpr std::string_view kSkipSuffixes[] = {"_n", "_s", "_e", "_h", "_m", "_r", "_g"};
  for (std::string_view suf : kSkipSuffixes) {
    if (stem_lower.size() > suf.size() && stem_lower.ends_with(suf)) {
      return true;
    }
  }
  return false;
}

void ScanBndForXpr2Textures(const uint8_t* raw, size_t raw_size, int depth,
                            std::unordered_set<uint64_t>& seen_raw_sigs,
                            std::vector<ExtractedXprRaw>& out_textures, uint32_t max_textures) {
  if (depth > 3 || !raw || raw_size < 32 || std::memcmp(raw, "BND3", 4) != 0) {
    return;
  }
  if (max_textures > 0 && out_textures.size() >= max_textures) {
    return;
  }
  std::vector<Bnd3Entry> entries;
  if (!ParseBnd3Smart(raw, raw_size, entries)) {
    return;
  }

  std::unordered_map<std::string, size_t> xpr_by_stem;
  xpr_by_stem.reserve(entries.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].data.size() >= 32 && std::memcmp(entries[i].data.data(), "XPR2", 4) == 0) {
      xpr_by_stem.emplace(StemLowerFromArchiveName(entries[i].name), i);
    }
  }

  for (size_t i = 0; i < entries.size(); ++i) {
    if (max_textures > 0 && out_textures.size() >= max_textures) {
      return;
    }
    const auto& ent = entries[i];
    if (ent.data.size() >= 32 && std::memcmp(ent.data.data(), "BND3", 4) == 0) {
      ScanBndForXpr2Textures(ent.data.data(), ent.data.size(), depth + 1, seen_raw_sigs,
                             out_textures, max_textures);
      continue;
    }
    if (ent.data.size() < 32 || std::memcmp(ent.data.data(), "XPR2", 4) != 0) {
      continue;
    }
    const std::string stem = StemLowerFromArchiveName(ent.name);
    if (IsNonAlbedoTextureStem(stem)) {
      continue;
    }

    uint32_t fc0[6]{};
    const uint8_t* ptr0 = nullptr;
    uint32_t sz0 = 0;
    if (!ParseFirstXpr2Tx2d(ent.data.data(), ent.data.size(), fc0, ptr0, sz0)) {
      continue;
    }
    const uint32_t fmt0 = fc0[1] & 0x3Fu;
    // Skip DXN normal maps (0x31) and non-albedo formats early to save memory.
    if (fmt0 != 0x12u && fmt0 != 0x13u && fmt0 != 0x14u && fmt0 != 0x06u) {
      continue;
    }
    const uint32_t w = (fc0[2] & 0x1FFFu) + 1u;
    const uint32_t h = ((fc0[2] >> 13) & 0x1FFFu) + 1u;
    if (w < 32u || h < 32u || w > 2048u || h > 2048u || (w & 3u) != 0u || (h & 3u) != 0u) {
      continue;
    }

    // Fast deduplication key (format + dims + first 64 KB of tiled mip 0) to bound peak RAM.
    uint64_t raw_sig = rex::gpu::d3d12::ComputeXenosStorageHash(
        ptr0, std::min<size_t>(sz0, 65536u));
    raw_sig ^= (static_cast<uint64_t>(fc0[1]) << 32) ^ static_cast<uint64_t>(fc0[2]);
    if (!seen_raw_sigs.insert(raw_sig).second) {
      continue;
    }

    ExtractedXprRaw item;
    item.name = ent.name;
    // OfflineParseXprTextureMeta calls OfflineByteSwap32 on tf0_fetch_dwords_be, so store
    // big-endian byte-swapped form matching raw XPR2 dword bytes.
    for (int k = 0; k < 6; ++k) {
      item.tf0_fc[k] = ByteSwap32(fc0[k]);
    }
    // Cap stored slice to base mip upper bound (at most 2048*2048*4 = 16 MiB, typically <= 512 KB).
    const uint32_t keep0 = std::min<uint32_t>(sz0, 16u * 1024u * 1024u);
    item.tf0_data.assign(ptr0, ptr0 + keep0);
    item.has_native_normal_sibling = xpr_by_stem.contains(stem + "_n");

    if (auto sit = xpr_by_stem.find(stem + "_s"); sit != xpr_by_stem.end()) {
      const auto& sent = entries[sit->second];
      uint32_t fc1[6]{};
      const uint8_t* ptr1 = nullptr;
      uint32_t sz1 = 0;
      if (ParseFirstXpr2Tx2d(sent.data.data(), sent.data.size(), fc1, ptr1, sz1)) {
        item.has_tf1 = true;
        for (int k = 0; k < 6; ++k) {
          item.tf1_fc[k] = ByteSwap32(fc1[k]);
        }
        const uint32_t keep1 = std::min<uint32_t>(sz1, 16u * 1024u * 1024u);
        item.tf1_data.assign(ptr1, ptr1 + keep1);
      }
    }

    out_textures.push_back(std::move(item));
  }
}

bool RunNeuralPbrPrebakeStage(const AcfaPrecompileOptions& options,
                              const AcfaTomlGpuSettings& toml_cfg,
                              const std::filesystem::path& user_root,
                              AcfaPrecompileSummary& summary,
                              const PrecompileProgressFn& progress_cb) {
  auto emit = [&](const std::string& stage, uint32_t done, uint32_t total,
                  const std::string& detail) {
    if (progress_cb) {
      progress_cb(stage, done, total, detail);
    }
  };

  const std::filesystem::path model_dir = options.game_data_root / "bind" / "model";
  std::error_code ec;
  if (!std::filesystem::exists(model_dir, ec)) {
    summary.error = "bind/model directory not found under game_data_root.";
    return false;
  }

  std::vector<std::filesystem::path> bnd_files;
  for (const auto& entry : std::filesystem::recursive_directory_iterator(model_dir, ec)) {
    if (!ec && entry.is_regular_file(ec)) {
      if (ToLowerAscii(entry.path().extension().string()) == ".bnd") {
        bnd_files.push_back(entry.path());
      }
    }
  }
  std::sort(bnd_files.begin(), bnd_files.end());

  std::unordered_set<uint64_t> seen_raw_sigs;
  std::vector<ExtractedXprRaw> extracted;
  extracted.reserve(4096);

  const uint32_t total_bnds = static_cast<uint32_t>(std::max<size_t>(bnd_files.size(), 1u));
  emit("Scanning AC:FA texture archives", 0, total_bnds, "");
  for (size_t bi = 0; bi < bnd_files.size(); ++bi) {
    if (options.max_pbr_textures > 0 && extracted.size() >= options.max_pbr_textures) {
      break;
    }
    std::vector<uint8_t> raw;
    if (ReadWholeFile(bnd_files[bi], raw)) {
      ScanBndForXpr2Textures(raw.data(), raw.size(), 0, seen_raw_sigs, extracted,
                             options.max_pbr_textures);
    }
    emit("Scanning AC:FA texture archives", static_cast<uint32_t>(bi + 1), total_bnds,
         std::format("{} textures found", extracted.size()));
  }

  std::vector<rex::gpu::d3d12::OfflineXprTextureView> views;
  views.reserve(extracted.size());
  for (const auto& tex : extracted) {
    rex::gpu::d3d12::OfflineXprTextureView v{};
    std::memcpy(v.tf0_fetch_dwords_be, tex.tf0_fc, sizeof(v.tf0_fetch_dwords_be));
    v.tf0_data = tex.tf0_data.data();
    v.tf0_data_size = static_cast<uint32_t>(tex.tf0_data.size());
    v.has_tf1 = tex.has_tf1;
    std::memcpy(v.tf1_fetch_dwords_be, tex.tf1_fc, sizeof(v.tf1_fetch_dwords_be));
    v.tf1_data = tex.has_tf1 ? tex.tf1_data.data() : nullptr;
    v.tf1_data_size = tex.has_tf1 ? static_cast<uint32_t>(tex.tf1_data.size()) : 0u;
    v.has_native_normal_sibling = tex.has_native_normal_sibling;
    v.name = tex.name.c_str();
    views.push_back(v);
  }

  const std::wstring cache_root_w = (user_root / "cache").wstring();
  const std::wstring exe_dir_w = options.exe_dir.wstring();
  rex::gpu::d3d12::OfflineNeuralBakeParams bake_params{};
  bake_params.cache_root = cache_root_w.c_str();
  bake_params.exe_dir = exe_dir_w.empty() ? nullptr : exe_dir_w.c_str();
  bake_params.adapter_index = toml_cfg.adapter_index;
  bake_params.force_rebuild = options.force ? 1u : 0u;
  bake_params.bake_normals = 1u;
  bake_params.bake_speculars = 1u;

  struct BakeCbCtx {
    const PrecompileProgressFn* progress_cb = nullptr;
  } cb_ctx{&progress_cb};

  rex::gpu::d3d12::OfflinePrecompileCallbacks cbs{};
  cbs.user_data = &cb_ctx;
  cbs.on_progress = [](void* ud, const char* stage, uint32_t done, uint32_t total,
                       const char* detail) {
    auto* ctx = static_cast<BakeCbCtx*>(ud);
    if (ctx->progress_cb && *ctx->progress_cb) {
      (*ctx->progress_cb)(stage ? std::string(stage) : std::string(), done, total,
                          detail ? std::string(detail) : std::string());
    }
  };

  const rex::gpu::d3d12::OfflineNeuralBakeResult bake_res =
      rex::gpu::d3d12::RunOfflineNeuralPbrBake(bake_params, views.data(), views.size(), &cbs);
  if (!bake_res.ok) {
    summary.error =
        bake_res.error[0] != '\0' ? std::string(bake_res.error) : "Offline neural PBR bake failed.";
    return false;
  }

  summary.pbr_unique_textures = bake_res.total_unique_textures;
  summary.pbr_normals_baked = bake_res.normals_baked;
  summary.pbr_normals_cached = bake_res.normals_skipped_cached;
  summary.pbr_specs_baked = bake_res.speculars_baked;
  summary.pbr_specs_cached = bake_res.speculars_skipped_cached;
  summary.pbr_used_directml = bake_res.used_directml;
  return true;
}

}  // namespace

AcfaPrecompileSummary RunAcfaNeuralPbrPrebakeOnly(const AcfaPrecompileOptions& options,
                                                  const PrecompileProgressFn& progress_cb) {
  const auto start_tp = std::chrono::steady_clock::now();
  AcfaPrecompileSummary summary;

  AcfaTomlGpuSettings toml_cfg;
  if (!LoadAcfaTomlGpuSettings(options.config_file, toml_cfg, summary.error)) {
    return summary;
  }

  std::filesystem::path user_root = options.user_root;
  if (user_root.empty() && !toml_cfg.user_root_override.empty()) {
    user_root = std::filesystem::path(std::u8string_view(
        reinterpret_cast<const char8_t*>(toml_cfg.user_root_override.data()),
        toml_cfg.user_root_override.size()));
  }
  if (user_root.empty()) {
    user_root = GetCentralUserRoot();
  }
  if (user_root.empty()) {
    summary.error = "Unable to resolve AC:FA user cache directory.";
    return summary;
  }

  if (!RunNeuralPbrPrebakeStage(options, toml_cfg, user_root, summary, progress_cb)) {
    return summary;
  }

  const auto end_tp = std::chrono::steady_clock::now();
  summary.elapsed_ms = static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(end_tp - start_tp).count());
  summary.ok = true;
  return summary;
}

}  // namespace acfa
