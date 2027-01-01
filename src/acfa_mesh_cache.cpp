#include "acfa_mesh_cache.h"
#include "acfa_mission_presets.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include <rex/gpu/acfa_foundation_bridge.h>
#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace acfa {
namespace {

inline uint16_t ReadBE16(const uint8_t* p) noexcept {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) |
                               static_cast<uint16_t>(p[1]));
}

inline int16_t ReadBES16(const uint8_t* p) noexcept {
  return static_cast<int16_t>(ReadBE16(p));
}

inline uint32_t ReadBE32(const uint8_t* p) noexcept {
  return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

inline float ReadBEF32(const uint8_t* p) noexcept {
  const uint32_t u = ReadBE32(p);
  float f = 0.0f;
  std::memcpy(&f, &u, sizeof(f));
  return f;
}

uint64_t HashBytesFnv1a64(const uint8_t* data, size_t len) noexcept {
  uint64_t h = 14695981039346656037ull;
  // Mix length first so prefix-similar payloads stay distinct.
  h ^= static_cast<uint64_t>(len);
  h *= 1099511628211ull;
  const size_t step = (len > 65536u) ? (len / 16384u) : 1u;
  for (size_t i = 0; i < len; i += step) {
    h ^= static_cast<uint64_t>(data[i]);
    h *= 1099511628211ull;
  }
  // Always mix the final 64 bytes for tail uniqueness.
  const size_t tail = (len > 64u) ? (len - 64u) : 0u;
  for (size_t i = tail; i < len; ++i) {
    h ^= static_cast<uint64_t>(data[i]);
    h *= 1099511628211ull;
  }
  return h ? h : 1ull;
}

std::string ReadCStringBounded(const uint8_t* base, size_t limit, uint32_t off,
                               size_t max_len = 256) {
  if (off == 0 || off >= limit) {
    return {};
  }
  const size_t avail = std::min(limit - off, max_len);
  size_t len = 0;
  while (len < avail && base[off + len] != 0) {
    ++len;
  }
  return std::string(reinterpret_cast<const char*>(base + off), len);
}

enum class MtdClass : uint8_t {
  kOpaque = 0,
  kAlphaTest = 1,
  kSkipTranslucent = 2,
};

MtdClass ClassifyMtd(std::string_view mtd_path) {
  size_t slash = mtd_path.find_last_of("/\\");
  std::string_view base = (slash == std::string_view::npos) ? mtd_path : mtd_path.substr(slash + 1);
  std::string lower;
  lower.reserve(base.size());
  for (char c : base) {
    lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  if (lower.find("blend") != std::string::npos || lower.find("water") != std::string::npos ||
      lower.find("nolight") != std::string::npos) {
    return MtdClass::kSkipTranslucent;
  }
  if (lower.find("alpha") != std::string::npos) {
    // Skip translucent/alpha cards in M1/M2 opaque pass (M2.5 will enable alpha-test AnyHit).
    return MtdClass::kSkipTranslucent;
  }
  return MtdClass::kOpaque;
}

struct MaterialLayoutInfo {
  MtdClass mtd_class = MtdClass::kOpaque;
  bool is_explicit_terrain_mtd = false;
  bool is_architectural_mat = false;
  bool is_emissive = false;
  uint8_t biome_hint = 0;  // 0=Earth/Rock, 1=Desert/Sand, 2=Snow, 3=Grass/Hills
  int pos_off = 0;
  int normal_off = -1;
  uint32_t normal_type = 0x12u;
  int color_off = -1;
  int uv_off = -1;
  uint32_t uv_type = 0x15u;
  int rigid_bone_byte_off = -1;
  uint64_t diffuse_tex_hash = 0;
  std::string mat_name;
  std::string mtd_base;
};

bool IsPureStructureMap(std::string_view map_id) noexcept {
  // Maps composed exclusively of man-made structures, highways, concrete megastructures,
  // or indoor facilities (zero natural mountains/earth terrain).
  static constexpr std::string_view kNonTerrainMaps[] = {
      "line_ark",        "cradles",         "big_box",         "gear_tunnel",
      "mega_float",      "normal_factory",  "shanghai",        "arteria_carpals",
      "arteria_cranium", "b7",              "northwest_sea",   "underground",
      "virtual_space_a", "virtual_space_b", "ac_test_range",   "test_room",
  };
  for (const auto id : kNonTerrainMaps) {
    if (map_id == id) {
      return true;
    }
  }
  return false;
}

bool IsArchitecturalName(std::string_view name) {
  if (name.empty()) {
    return false;
  }
  std::string lower;
  lower.reserve(name.size());
  for (char c : name) {
    lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  static constexpr std::string_view kArchTokens[] = {
      "road",   "brdg",   "bridge", "bldg",    "build",  "wall",   "conc",    "asph",
      "iron",   "steel",  "metal",  "pipe",    "roof",   "crane",  "tank",    "ship",
      "dock",   "pier",   "tower",  "rail",    "deck",   "floor",  "panel",   "pillar",
      "gate",   "door",   "window", "fence",   "hangar", "highway","hwy",     "kabe",
      "hashi",  "doro",   "tate",   "biru",    "yane",   "kousoku","koujou",  "m250_",
      "m010_",
  };
  for (const auto tok : kArchTokens) {
    if (lower.find(tok) != std::string::npos) {
      return true;
    }
  }
  return false;
}

void ClassifyTerrainMtd(std::string_view mtd_path, bool& out_explicit, uint8_t& out_biome) {
  out_explicit = false;
  out_biome = 0u;
  size_t slash = mtd_path.find_last_of("/\\");
  std::string_view base = (slash == std::string_view::npos) ? mtd_path : mtd_path.substr(slash + 1);
  std::string lower;
  lower.reserve(base.size());
  for (char c : base) {
    lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  if (lower.find("desert") != std::string::npos) {
    out_explicit = true;
    out_biome = 1u;
  } else if (lower.find("snow") != std::string::npos) {
    out_explicit = true;
    out_biome = 2u;
  } else if (lower.find("grassfield") != std::string::npos) {
    out_explicit = true;
    out_biome = 3u;
  } else if (lower.find("multiground") != std::string::npos) {
    out_explicit = true;
    out_biome = 0u;
  }
}

uint64_t HashTerrainVbPrefix256(const uint8_t* raw_be_vb, uint32_t avail_bytes) noexcept {
  if (!raw_be_vb || avail_bytes < 256u) {
    return 0ull;
  }
  uint64_t h = 14695981039346656037ull;
  for (uint32_t i = 0u; i < 256u; ++i) {
    h ^= static_cast<uint64_t>(raw_be_vb[i]);
    h *= 1099511628211ull;
  }
  return h ? h : 1ull;
}

uint64_t HashSubmeshVbSig128(const uint8_t* raw_be_vb, uint32_t avail_bytes) noexcept {
  if (!raw_be_vb || avail_bytes < 12u) {
    return 0ull;
  }
  const uint32_t n = std::min(avail_bytes, 128u);
  uint64_t h = 14695981039346656037ull;
  for (uint32_t i = 0u; i < n; ++i) {
    h ^= static_cast<uint64_t>(raw_be_vb[i]);
    h *= 1099511628211ull;
  }
  return h ? h : 1ull;
}

uint64_t HashLowerBasename(std::string_view path) noexcept {
  if (path.empty()) return 0ull;
  const size_t slash = path.find_last_of("/\\");
  std::string_view base = (slash == std::string_view::npos) ? path : path.substr(slash + 1u);
  const size_t dot = base.find_last_of('.');
  if (dot != std::string_view::npos) {
    base = base.substr(0u, dot);
  }
  if (base.empty()) return 0ull;
  uint64_t h = 14695981039346656037ull;
  for (char c : base) {
    h ^= static_cast<uint64_t>(static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(c))));
    h *= 1099511628211ull;
  }
  return h ? h : 1ull;
}

inline uint32_t PackOct16x2(float nx, float ny, float nz) noexcept {
  const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
  if (!std::isfinite(len) || len < 1e-5f) {
    nx = 0.0f; ny = 1.0f; nz = 0.0f;
  } else {
    const float inv = 1.0f / len;
    nx *= inv; ny *= inv; nz *= inv;
  }
  const float inv_l1 = 1.0f / std::max(std::fabs(nx) + std::fabs(ny) + std::fabs(nz), 1e-6f);
  float ox = nx * inv_l1;
  float oy = ny * inv_l1;
  if (nz < 0.0f) {
    const float ax = (1.0f - std::fabs(oy)) * ((ox >= 0.0f) ? 1.0f : -1.0f);
    const float ay = (1.0f - std::fabs(ox)) * ((oy >= 0.0f) ? 1.0f : -1.0f);
    ox = ax;
    oy = ay;
  }
  const int16_t ix = static_cast<int16_t>(std::lround(std::clamp(ox, -1.0f, 1.0f) * 32767.0f));
  const int16_t iy = static_cast<int16_t>(std::lround(std::clamp(oy, -1.0f, 1.0f) * 32767.0f));
  return static_cast<uint32_t>(static_cast<uint16_t>(ix)) |
         (static_cast<uint32_t>(static_cast<uint16_t>(iy)) << 16u);
}

inline uint16_t FloatToHalfBits(float v) noexcept {
  if (!std::isfinite(v)) return 0u;
  v = std::clamp(v, -65000.0f, 65000.0f);
  uint32_t x = 0u;
  std::memcpy(&x, &v, sizeof(x));
  const uint32_t sign = (x >> 16u) & 0x8000u;
  const int32_t exp = static_cast<int32_t>((x >> 23u) & 0xFFu) - 127 + 15;
  uint32_t mant = x & 0x007FFFFFu;
  if (exp <= 0) {
    if (exp < -10) return static_cast<uint16_t>(sign);
    mant = (mant | 0x00800000u) >> (1 - exp);
    return static_cast<uint16_t>(sign | ((mant + 0x00001000u) >> 13u));
  }
  if (exp >= 31) {
    return static_cast<uint16_t>(sign | 0x7BFFu);
  }
  return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exp) << 10u) |
                               ((mant + 0x00001000u) >> 13u));
}

inline uint32_t PackHalf2(float u, float v) noexcept {
  return static_cast<uint32_t>(FloatToHalfBits(u)) |
         (static_cast<uint32_t>(FloatToHalfBits(v)) << 16u);
}

inline void DecodeFlverNormalAt(const uint8_t* sv, int off, uint32_t ntype,
                                float out_n[3]) noexcept {
  // FLVER0 raw BE bytes at off+0..+3 are [bone_slot, nz, ny, nx] (X360 k8in32 k_8_8_8_8).
  float nx = 0.0f, ny = 1.0f, nz = 0.0f;
  if (ntype == 0x13u) {
    nx = (static_cast<float>(sv[off + 3]) - 127.0f) * (1.0f / 127.0f);
    ny = (static_cast<float>(sv[off + 2]) - 127.0f) * (1.0f / 127.0f);
    nz = (static_cast<float>(sv[off + 1]) - 127.0f) * (1.0f / 127.0f);
  } else {
    nx = static_cast<float>(static_cast<int8_t>(sv[off + 3])) * (1.0f / 127.0f);
    ny = static_cast<float>(static_cast<int8_t>(sv[off + 2])) * (1.0f / 127.0f);
    nz = static_cast<float>(static_cast<int8_t>(sv[off + 1])) * (1.0f / 127.0f);
  }
  const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
  if (len > 1e-4f) {
    const float inv = 1.0f / len;
    out_n[0] = nx * inv;
    out_n[1] = ny * inv;
    out_n[2] = nz * inv;
  } else {
    out_n[0] = 0.0f;
    out_n[1] = 1.0f;
    out_n[2] = 0.0f;
  }
}

inline void DecodeFlverNormalS8x4(const uint8_t* sv, float out_n[3]) noexcept {
  DecodeFlverNormalAt(sv, 12, 0x12u, out_n);
}

MaterialLayoutInfo ParseMaterialInfo(const uint8_t* flv, uint32_t data_off, uint32_t mat_off) {
  MaterialLayoutInfo info{};
  if (mat_off + 0x20u > data_off) {
    return info;
  }
  const uint32_t name_off = ReadBE32(flv + mat_off + 0x00u);
  if (name_off > 0 && name_off < data_off) {
    info.mat_name = ReadCStringBounded(flv, data_off, name_off, 96);
  }
  const uint32_t mtd_off = ReadBE32(flv + mat_off + 0x04u);
  if (mtd_off > 0 && mtd_off < data_off) {
    const std::string mtd = ReadCStringBounded(flv, data_off, mtd_off);
    const size_t slash = mtd.find_last_of("/\\");
    info.mtd_base = (slash == std::string::npos) ? mtd : mtd.substr(slash + 1);
    info.mtd_class = ClassifyMtd(mtd);
    ClassifyTerrainMtd(mtd, info.is_explicit_terrain_mtd, info.biome_hint);
    std::string mlow;
    mlow.reserve(info.mtd_base.size());
    for (char c : info.mtd_base) {
      mlow.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (mlow.find("emissive") != std::string::npos || mlow.find("glow") != std::string::npos ||
        mlow.find("neon") != std::string::npos || mlow.find("selfillum") != std::string::npos) {
      info.is_emissive = true;
    }
  }
  info.is_architectural_mat =
      IsArchitecturalName(info.mat_name) || IsArchitecturalName(info.mtd_base);

  // Parse FLVER0 Material Texture Table at mat+0x08 (16B header: u8 tex_cnt, then 16B entries).
  const uint32_t tex_hdr_off = ReadBE32(flv + mat_off + 0x08u);
  if (tex_hdr_off > 0u && tex_hdr_off + 16u <= data_off) {
    const uint32_t tex_cnt = flv[tex_hdr_off];
    if (tex_cnt > 0u && tex_cnt <= 16u &&
        tex_hdr_off + 16u + tex_cnt * 16u <= data_off) {
      uint64_t first_tex_hash = 0ull;
      for (uint32_t ti = 0u; ti < tex_cnt; ++ti) {
        const uint32_t to = tex_hdr_off + 16u + ti * 16u;
        const uint32_t path_off = ReadBE32(flv + to + 0u);
        const uint32_t type_off = ReadBE32(flv + to + 4u);
        const std::string tpath = ReadCStringBounded(flv, data_off, path_off, 160);
        const std::string ttype = ReadCStringBounded(flv, data_off, type_off, 64);
        std::string tlow;
        tlow.reserve(ttype.size());
        for (char c : ttype) {
          tlow.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
        if (tlow.find("emissive") != std::string::npos) {
          info.is_emissive = true;
        }
        const uint64_t h = HashLowerBasename(tpath);
        if (h != 0ull) {
          if (first_tex_hash == 0ull && tlow.find("bump") == std::string::npos &&
              tlow.find("normal") == std::string::npos && tlow.find("spec") == std::string::npos) {
            first_tex_hash = h;
          }
          if (info.diffuse_tex_hash == 0ull &&
              (tlow.find("diffuse") != std::string::npos || tlow == "g_albedo")) {
            info.diffuse_tex_hash = h;
          }
        }
      }
      if (info.diffuse_tex_hash == 0ull) {
        info.diffuse_tex_hash = first_tex_hash;
      }
    }
  }
  if (info.diffuse_tex_hash == 0ull && !info.mat_name.empty()) {
    info.diffuse_tex_hash = HashLowerBasename(info.mat_name);
  }

  // Parse FLVER0 Vertex Layout (20-byte elements: unk, struct_off, type, sem, index).
  const uint32_t lhdr_off = ReadBE32(flv + mat_off + 0x14u);
  if (lhdr_off > 0 && lhdr_off + 8u <= data_off) {
    const uint32_t lcnt = ReadBE32(flv + lhdr_off + 0u);
    const uint32_t ltbl = ReadBE32(flv + lhdr_off + 4u);
    if (lcnt >= 1u && lcnt <= 8u && ltbl > 0 && ltbl + 4u <= data_off) {
      const uint32_t layout_off = ReadBE32(flv + ltbl);
      if (layout_off > 0 && layout_off + 16u <= data_off) {
        const uint16_t elem_cnt = ReadBE16(flv + layout_off + 0u);
        const uint32_t elems_base = layout_off + 16u;
        if (elem_cnt <= 32u && elems_base + static_cast<uint32_t>(elem_cnt) * 20u <= data_off) {
          for (uint16_t ei = 0; ei < elem_cnt; ++ei) {
            const uint8_t* e = flv + elems_base + static_cast<uint32_t>(ei) * 20u;
            const uint32_t struct_off = ReadBE32(e + 0x04u);
            const uint32_t type = ReadBE32(e + 0x08u);
            const uint32_t sem = ReadBE32(e + 0x0Cu);
            const uint32_t sem_idx = ReadBE32(e + 0x10u);
            if (sem == 0u && type == 2u) {
              info.pos_off = static_cast<int>(struct_off);
            } else if (sem == 2u) {
              info.rigid_bone_byte_off = static_cast<int>(struct_off);
            } else if (sem == 3u && (type == 0x12u || type == 0x13u)) {
              if (info.normal_off < 0) {
                info.normal_off = static_cast<int>(struct_off);
                info.normal_type = type;
              }
              if (info.rigid_bone_byte_off < 0) {
                info.rigid_bone_byte_off = static_cast<int>(struct_off);
              }
            } else if (sem == 10u && info.color_off < 0) {
              info.color_off = static_cast<int>(struct_off);
            } else if (sem == 5u && sem_idx == 0u && info.uv_off < 0) {
              info.uv_off = static_cast<int>(struct_off);
              info.uv_type = type;
            }
          }
        }
      }
    }
  }
  return info;
}

// Row-vector 4x4 matrix helpers (matching FromSoftware D3DX FLVER0 bone hierarchy).
struct Mat4 {
  float m[16];
};

Mat4 Mat4Identity() noexcept {
  Mat4 r{};
  r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1.0f;
  return r;
}

Mat4 Mat4Mul(const Mat4& a, const Mat4& b) noexcept {
  Mat4 r{};
  for (int row = 0; row < 4; ++row) {
    for (int col = 0; col < 4; ++col) {
      r.m[row * 4 + col] = a.m[row * 4 + 0] * b.m[0 * 4 + col] +
                           a.m[row * 4 + 1] * b.m[1 * 4 + col] +
                           a.m[row * 4 + 2] * b.m[2 * 4 + col] +
                           a.m[row * 4 + 3] * b.m[3 * 4 + col];
    }
  }
  return r;
}

// FromSoftware FLVER local bone matrix (row-vector): S * Rx(rx) * Rz(rz) * Ry(ry) * T
Mat4 BuildFlverBoneLocal(const float t[3], const float r[3], const float s[3]) noexcept {
  const float sx = (std::fabs(s[0]) < 1e-6f && std::fabs(s[1]) < 1e-6f && std::fabs(s[2]) < 1e-6f)
                       ? 1.0f
                       : s[0];
  const float sy = (std::fabs(s[0]) < 1e-6f && std::fabs(s[1]) < 1e-6f && std::fabs(s[2]) < 1e-6f)
                       ? 1.0f
                       : s[1];
  const float sz = (std::fabs(s[0]) < 1e-6f && std::fabs(s[1]) < 1e-6f && std::fabs(s[2]) < 1e-6f)
                       ? 1.0f
                       : s[2];

  const float cx = std::cos(r[0]), snx = std::sin(r[0]);
  const float cy = std::cos(r[1]), sny = std::sin(r[1]);
  const float cz = std::cos(r[2]), snz = std::sin(r[2]);

  Mat4 mS = Mat4Identity();
  mS.m[0] = sx;
  mS.m[5] = sy;
  mS.m[10] = sz;

  Mat4 mRx = Mat4Identity();
  mRx.m[5] = cx;
  mRx.m[6] = snx;
  mRx.m[9] = -snx;
  mRx.m[10] = cx;

  Mat4 mRz = Mat4Identity();
  mRz.m[0] = cz;
  mRz.m[1] = snz;
  mRz.m[4] = -snz;
  mRz.m[5] = cz;

  Mat4 mRy = Mat4Identity();
  mRy.m[0] = cy;
  mRy.m[2] = -sny;
  mRy.m[8] = sny;
  mRy.m[10] = cy;

  Mat4 mT = Mat4Identity();
  mT.m[12] = t[0];
  mT.m[13] = t[1];
  mT.m[14] = t[2];

  return Mat4Mul(Mat4Mul(Mat4Mul(Mat4Mul(mS, mRx), mRz), mRy), mT);
}

inline void TransformPointRowVec(const Mat4& m, const float in[3], float out[3]) noexcept {
  out[0] = in[0] * m.m[0] + in[1] * m.m[4] + in[2] * m.m[8] + m.m[12];
  out[1] = in[0] * m.m[1] + in[1] * m.m[5] + in[2] * m.m[9] + m.m[13];
  out[2] = in[0] * m.m[2] + in[1] * m.m[6] + in[2] * m.m[10] + m.m[14];
}

// Transforms a row-vector normal by the cofactor (inverse-transpose) of upper-3x3 of `m`.
inline void TransformNormalRowVec(const Mat4& m, const float in[3], float out[3]) noexcept {
  const float a00 = m.m[0], a01 = m.m[1], a02 = m.m[2];
  const float a10 = m.m[4], a11 = m.m[5], a12 = m.m[6];
  const float a20 = m.m[8], a21 = m.m[9], a22 = m.m[10];
  const float c00 = a11 * a22 - a12 * a21;
  const float c01 = -(a10 * a22 - a12 * a20);
  const float c02 = a10 * a21 - a11 * a20;
  const float c10 = -(a01 * a22 - a02 * a21);
  const float c11 = a00 * a22 - a02 * a20;
  const float c12 = -(a00 * a21 - a01 * a20);
  const float c20 = a01 * a12 - a02 * a11;
  const float c21 = -(a00 * a12 - a02 * a10);
  const float c22 = a00 * a11 - a01 * a10;
  const float ox = in[0] * c00 + in[1] * c10 + in[2] * c20;
  const float oy = in[0] * c01 + in[1] * c11 + in[2] * c21;
  const float oz = in[0] * c02 + in[1] * c12 + in[2] * c22;
  const float len = std::sqrt(ox * ox + oy * oy + oz * oz);
  if (std::isfinite(len) && len > 1e-6f) {
    const float inv = 1.0f / len;
    out[0] = ox * inv;
    out[1] = oy * inv;
    out[2] = oz * inv;
  } else {
    out[0] = in[0];
    out[1] = in[1];
    out[2] = in[2];
  }
}

#ifdef _WIN32
HMODULE GetD3d12Module() noexcept {
  static std::atomic<HMODULE> cached{nullptr};
  HMODULE mod = cached.load(std::memory_order_acquire);
  if (mod) return mod;
  mod = GetModuleHandleW(L"rexgpu-xenos-d3d12.dll");
  if (!mod) mod = GetModuleHandleW(L"rexgpu-xenos-d3d12rd.dll");
  if (!mod) mod = GetModuleHandleW(L"rexgpu-xenos-d3d12d.dll");
  if (mod) cached.store(mod, std::memory_order_release);
  return mod;
}

rex::gpu::AcfaFoundationBridge* GetBridge() noexcept {
  static std::atomic<rex::gpu::AcfaFoundationBridge*> cached{nullptr};
  rex::gpu::AcfaFoundationBridge* bridge = cached.load(std::memory_order_acquire);
  if (bridge) return bridge;
  if (HMODULE mod = GetD3d12Module()) {
    auto* fn = reinterpret_cast<rex::gpu::AcfaGetFoundationBridgeFn>(
        GetProcAddress(mod, "AcfaGetFoundationBridge"));
    if (fn) {
      bridge = fn();
      if (bridge) cached.store(bridge, std::memory_order_release);
    }
  }
  return bridge;
}

void InvokeSubmitHostMesh(const rex::gpu::AcfaHostMeshUploadDesc& desc) noexcept {
  static std::atomic<rex::gpu::AcfaHostMeshSubmitFn> cached_fn{nullptr};
  auto fn = cached_fn.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaHostMeshSubmitFn>(
          GetProcAddress(mod, "AcfaHostMeshSubmit"));
      if (fn) cached_fn.store(fn, std::memory_order_release);
    }
  }
  if (fn) fn(&desc);
}

void InvokeUpdateSceneInstances(const rex::gpu::AcfaSceneInstanceUpload* insts,
                                uint32_t count) noexcept {
  static std::atomic<rex::gpu::AcfaSceneInstancesUpdateFn> cached_fn{nullptr};
  auto fn = cached_fn.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaSceneInstancesUpdateFn>(
          GetProcAddress(mod, "AcfaSceneInstancesUpdate"));
      if (fn) cached_fn.store(fn, std::memory_order_release);
    }
  }
  if (fn) fn(insts, count);
}

void InvokeSubmitTerrainSubmesh(const rex::gpu::AcfaTerrainSubmeshDesc& desc) noexcept {
  static std::atomic<rex::gpu::AcfaTerrainSubmeshSubmitFn> cached_fn{nullptr};
  auto fn = cached_fn.load(std::memory_order_acquire);
  if (!fn) {
    if (HMODULE mod = GetD3d12Module()) {
      fn = reinterpret_cast<rex::gpu::AcfaTerrainSubmeshSubmitFn>(
          GetProcAddress(mod, "AcfaTerrainSubmeshSubmit"));
      if (fn) cached_fn.store(fn, std::memory_order_release);
    }
  }
  if (fn) fn(&desc);
}
#else
rex::gpu::AcfaFoundationBridge* GetBridge() noexcept { return nullptr; }
void InvokeSubmitHostMesh(const rex::gpu::AcfaHostMeshUploadDesc&) noexcept {}
void InvokeUpdateSceneInstances(const rex::gpu::AcfaSceneInstanceUpload*, uint32_t) noexcept {}
void InvokeSubmitTerrainSubmesh(const rex::gpu::AcfaTerrainSubmeshDesc&) noexcept {}
#endif

#ifdef _WIN32
// Fast thread-local page-region cache for VirtualQuery.
// ReXGlue's 4 GiB guest VA aperture can contain thousands of mappings, making raw VirtualQuery
// ~0.5 ms per call; caching committed readable (and uncommitted invalid) regions for a 25 ms
// window reduces validation to ~3 ns per hot check while staying 100% VEH-safe (never raising
// hardware 0xC0000005 faults into ReXGlue's Vectored Exception Handler on unmapped guest pages).
struct GuestRangeCache {
  struct Range {
    uintptr_t lo = 0;
    uintptr_t hi = 0;
  };
  static constexpr size_t kGoodSlots = 16;
  static constexpr size_t kBadSlots = 8;
  Range good[kGoodSlots]{};
  Range bad[kBadSlots]{};
  size_t good_count = 0;
  size_t good_next = 0;
  size_t bad_count = 0;
  size_t bad_next = 0;
  ULONGLONG epoch_ms = 0;

  bool IsReadable(const void* ptr, size_t size) noexcept {
    if (!ptr || size == 0u) {
      return false;
    }
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    if (size > (std::numeric_limits<uintptr_t>::max() - start)) {
      return false;
    }
    const uintptr_t end = start + size;
    const ULONGLONG now_ms = GetTickCount64();
    if (now_ms - epoch_ms >= 25ull) {
      good_count = 0;
      good_next = 0;
      bad_count = 0;
      bad_next = 0;
      epoch_ms = now_ms;
    }
    // Fast path: entire [start, end) lives inside one cached committed readable region.
    for (size_t i = 0; i < good_count; ++i) {
      if (start >= good[i].lo && end <= good[i].hi) {
        return true;
      }
    }
    uintptr_t cursor = start;
    while (cursor < end) {
      uintptr_t matched_hi = 0;
      for (size_t i = 0; i < good_count; ++i) {
        if (cursor >= good[i].lo && cursor < good[i].hi) {
          matched_hi = good[i].hi;
          break;
        }
      }
      if (matched_hi != 0) {
        cursor = (matched_hi >= end) ? end : matched_hi;
        continue;
      }
      for (size_t i = 0; i < bad_count; ++i) {
        if (cursor >= bad[i].lo && cursor < bad[i].hi) {
          return false;
        }
      }
      MEMORY_BASIC_INFORMATION mbi{};
      if (VirtualQuery(reinterpret_cast<const void*>(cursor), &mbi, sizeof(mbi)) == 0) {
        return false;
      }
      const uintptr_t lo = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
      const uintptr_t hi = lo + mbi.RegionSize;
      const DWORD p = mbi.Protect;
      const bool ok =
          (mbi.State == MEM_COMMIT) && ((p & (PAGE_NOACCESS | PAGE_GUARD)) == 0u) &&
          ((p & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                 PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0u);
      if (ok && hi > lo) {
        good[good_next] = {lo, hi};
        good_next = (good_next + 1u) % kGoodSlots;
        if (good_count < kGoodSlots) {
          ++good_count;
        }
        cursor = (hi >= end) ? end : hi;
      } else {
        if (hi > lo) {
          bad[bad_next] = {lo, hi};
          bad_next = (bad_next + 1u) % kBadSlots;
          if (bad_count < kBadSlots) {
            ++bad_count;
          }
        }
        return false;
      }
    }
    return true;
  }
};

thread_local GuestRangeCache g_guest_range_cache;
#endif

struct RegisteredSceneObj {
  uint8_t part_type = 0;
  uint16_t flags = 0;
  uint32_t last_model_inst = 0;
  std::array<uint32_t, 3> last_slot0_res{};
  std::array<float, 12> last_world_3x4{};
  bool has_last = false;
};

std::shared_mutex g_scene_objs_mtx;
std::unordered_map<uint32_t, RegisteredSceneObj> g_scene_objs;
// Live model_inst pointers that have been observed in at least one SyncSceneInstancesAndSun frame.
// Only mutations on already-live model_insts (from sub_8254E9E0) count as runtime destruction,
// avoiding load-time initialization false positives.
std::unordered_set<uint32_t> g_live_model_insts;
std::unordered_set<uint32_t> g_mutated_model_insts;

bool IsValidGuestHeapPtr32(uint32_t ptr) noexcept {
  // Match IsValidGuestHeapSpan32: allow X360 user virtual (0x00010000..0x7EFFFFFF)
  // and XEX/physical/mapped (0x80000000..0xFFCFFFFF) 4-byte aligned addresses.
  if ((ptr & 3u) != 0u) {
    return false;
  }
  return (ptr >= 0x10000u && ptr <= 0x7EFFFF00u) || (ptr >= 0x80000000u && ptr <= 0xFFCFFF00u);
}

bool ResolveStateSlot0(const uint8_t* base, uint32_t model_inst, uint32_t state,
                       uint32_t& out_slot0) noexcept {
  if (!base || state >= 3u || !IsGuestHeapReadable(base, model_inst, 288u, 4u)) {
    return false;
  }
  // Verified from sub_8254E478 + sub_82551428 + sub_8254E1E0:
  // model_inst + 44 = model_res (shared resource containing slot0_res from sub_825327F8).
  // model_inst + ((state * 5 + lod + 3) * 4 + 0) * 4 = per-instance drawable wrapper (slot=0).
  const uint32_t model_res = rex::memory::load_and_swap<uint32_t>(base + model_inst + 44u);
  if (!IsGuestHeapReadable(base, model_res, 48u, 4u)) {
    return false;
  }

  const uint32_t state_table =
      rex::memory::load_and_swap<uint32_t>(base + model_res + (state + 8u) * 4u);
  if (!IsGuestHeapReadable(base, state_table, 20u, 4u)) {
    return false;
  }
  bool any_inst_drawable = false;
  uint32_t fallback_slot0 = 0u;
  for (uint32_t lod = 0u; lod < 5u; ++lod) {
    const uint32_t inst_off = (state * 5u + lod + 3u) * 16u;
    const uint32_t inst_drawable =
        rex::memory::load_and_swap<uint32_t>(base + model_inst + inst_off);
    const bool has_inst_drawable = IsValidGuestHeapPtr32(inst_drawable);
    if (has_inst_drawable) {
      any_inst_drawable = true;
    }

    const uint32_t lod_ptr =
        rex::memory::load_and_swap<uint32_t>(base + state_table + lod * 4u);
    if (!IsGuestHeapReadable(base, lod_ptr, 4u, 4u)) {
      continue;
    }
    const uint32_t slot0_res = rex::memory::load_and_swap<uint32_t>(base + lod_ptr + 0u);
    if (!IsValidGuestHeapPtr32(slot0_res)) {
      continue;
    }
    if (has_inst_drawable) {
      out_slot0 = slot0_res;
      return true;
    }
    if (fallback_slot0 == 0u) {
      fallback_slot0 = slot0_res;
    }
  }
  if (any_inst_drawable && fallback_slot0 != 0u) {
    out_slot0 = fallback_slot0;
    return true;
  }
  return false;
}

}  // namespace

bool IsValidGuestHeapSpan32(uint32_t ptr, uint32_t size, uint32_t align) noexcept {
  if (size == 0u) {
    return false;
  }
  if (align > 1u && (ptr & (align - 1u)) != 0u) {
    return false;
  }
  const uint64_t end = static_cast<uint64_t>(ptr) + static_cast<uint64_t>(size);
  if (end > 0xFFFFFFFFull) {
    return false;
  }
  // Allow full Xbox 360 user virtual (including stack 0x70xxxxxx & heap 0x6xxxxxxx) and
  // physical/mapped (0x80000000..0xFFCFFF00, including 64KB-page physical 0xE0xxxxxx);
  // IsGuestHeapReadable follows up with VirtualQuery-backed IsHostMemoryReadable so unmapped
  // pages never fault.
  return (ptr >= 0x10000u && end <= 0x7EFFFF00ull) ||
         (ptr >= 0x80000000u && end <= 0xFFCFFF00ull);
}

bool IsHostMemoryReadable(const void* ptr, size_t size) noexcept {
#ifdef _WIN32
  return g_guest_range_cache.IsReadable(ptr, size);
#else
  return ptr != nullptr && size > 0u;
#endif
}

bool IsGuestHeapReadable(const uint8_t* guest_base, uint32_t ptr, uint32_t size,
                         uint32_t align) noexcept {
  return guest_base != nullptr && IsValidGuestHeapSpan32(ptr, size, align) &&
         IsHostMemoryReadable(guest_base + ptr, size);
}

bool IsGuestSpanReadable(const uint8_t* guest_base, uint32_t ptr, uint32_t size,
                         uint32_t align) noexcept {
  if (!guest_base || size == 0u) {
    return false;
  }
  if (align > 1u && (ptr & (align - 1u)) != 0u) {
    return false;
  }
  const uint64_t end = static_cast<uint64_t>(ptr) + static_cast<uint64_t>(size);
  if (ptr < 0x10000u || end > 0xFFCFFF00ull) {
    return false;
  }
  return IsHostMemoryReadable(guest_base + ptr, size);
}

bool ExtractHostMeshFromFlver0(const uint8_t* flv, size_t max_bytes, HostMeshExtractResult& out) {
  out = {};
  if (!flv || max_bytes < 0x80u) {
    return false;
  }
  if (std::memcmp(flv, "FLVER\0", 6) != 0 || flv[6] != 'B') {
    return false;
  }
  const uint32_t ver = ReadBE32(flv + 0x08u);
  if (ver != 0x12u && ver != 0x14u) {
    return false;
  }
  const uint32_t data_off = ReadBE32(flv + 0x0Cu);
  const uint32_t data_sz = ReadBE32(flv + 0x10u);
  const uint32_t dum_cnt = ReadBE32(flv + 0x14u);
  const uint32_t mat_cnt = ReadBE32(flv + 0x18u);
  const uint32_t bone_cnt = ReadBE32(flv + 0x1Cu);
  const uint32_t mesh_cnt = ReadBE32(flv + 0x20u);

  if (data_off < 0x80u || data_sz == 0u || mesh_cnt == 0u || mesh_cnt > 1024u ||
      mat_cnt > 1024u || bone_cnt > 1024u || dum_cnt > 2048u) {
    return false;
  }
  const size_t total_flv_size = static_cast<size_t>(data_off) + static_cast<size_t>(data_sz);
  if (total_flv_size > max_bytes || total_flv_size > (64u * 1024u * 1024u)) {
    return false;
  }

  constexpr size_t kDummyStride = 0x40u;
  constexpr size_t kMatStride = 0x20u;
  constexpr size_t kBoneStride = 0x80u;
  constexpr size_t kMeshStride = 0x64u;

  const size_t mats_off = 0x80u + static_cast<size_t>(dum_cnt) * kDummyStride;
  const size_t bones_off = mats_off + static_cast<size_t>(mat_cnt) * kMatStride;
  const size_t meshes_off = bones_off + static_cast<size_t>(bone_cnt) * kBoneStride;
  if (meshes_off + static_cast<size_t>(mesh_cnt) * kMeshStride > data_off) {
    return false;
  }

  std::vector<MaterialLayoutInfo> materials(mat_cnt);
  for (uint32_t mi = 0; mi < mat_cnt; ++mi) {
    materials[mi] =
        ParseMaterialInfo(flv, data_off, static_cast<uint32_t>(mats_off + mi * kMatStride));
  }

  // Compute model-space bind-pose hierarchy matrices for rigid bones.
  std::vector<Mat4> bone_world(std::max(bone_cnt, 1u), Mat4Identity());
  if (bone_cnt > 0u) {
    std::vector<Mat4> bone_local(bone_cnt, Mat4Identity());
    std::vector<int16_t> bone_parent(bone_cnt, -1);
    for (uint32_t bi = 0; bi < bone_cnt; ++bi) {
      const uint8_t* sb = flv + bones_off + static_cast<size_t>(bi) * kBoneStride;
      const float t[3] = {ReadBEF32(sb + 0x00u), ReadBEF32(sb + 0x04u), ReadBEF32(sb + 0x08u)};
      const float r[3] = {ReadBEF32(sb + 0x10u), ReadBEF32(sb + 0x14u), ReadBEF32(sb + 0x18u)};
      const float s[3] = {ReadBEF32(sb + 0x20u), ReadBEF32(sb + 0x24u), ReadBEF32(sb + 0x28u)};
      bone_local[bi] = BuildFlverBoneLocal(t, r, s);
      bone_parent[bi] = ReadBES16(sb + 0x1Cu);
    }
    std::vector<uint8_t> computed(bone_cnt, 0u);
    for (uint32_t bi = 0; bi < bone_cnt; ++bi) {
      if (computed[bi]) continue;
      // Walk chain up to root (max depth 64 to guard cyclic data).
      uint32_t chain[64];
      uint32_t depth = 0u;
      int32_t cur = static_cast<int32_t>(bi);
      while (cur >= 0 && static_cast<uint32_t>(cur) < bone_cnt && !computed[cur] && depth < 64u) {
        chain[depth++] = static_cast<uint32_t>(cur);
        cur = bone_parent[cur];
      }
      for (int32_t k = static_cast<int32_t>(depth) - 1; k >= 0; --k) {
        const uint32_t idx = chain[k];
        const int16_t p = bone_parent[idx];
        if (p >= 0 && static_cast<uint32_t>(p) < bone_cnt && computed[p]) {
          bone_world[idx] = Mat4Mul(bone_local[idx], bone_world[p]);
        } else {
          bone_world[idx] = bone_local[idx];
        }
        computed[idx] = 1u;
      }
    }
  }

  const bool is_multibone = (bone_cnt > 1u);
  float bmin[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                   std::numeric_limits<float>::max()};
  float bmax[3] = {std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
                   std::numeric_limits<float>::lowest()};

  for (uint32_t mi = 0; mi < mesh_cnt; ++mi) {
    const uint8_t* m = flv + meshes_off + static_cast<size_t>(mi) * kMeshStride;
    const uint8_t dyn = m[0];
    const uint8_t mat_idx = m[1];
    const uint32_t icnt = ReadBE32(m + 0x04u);
    const uint32_t vcnt = ReadBE32(m + 0x08u);
    const uint32_t ib_sz = ReadBE32(m + 0x48u);
    const uint32_t ib_off = ReadBE32(m + 0x4Cu);
    const uint32_t vb_sz = ReadBE32(m + 0x50u);
    const uint32_t vb_off = ReadBE32(m + 0x54u);

    if (dyn != 0u) {
      // Skinned meshes are captured live via GPU CS skinning in Track B.
      continue;
    }
    if (mat_idx < mat_cnt && materials[mat_idx].mtd_class == MtdClass::kSkipTranslucent) {
      continue;
    }
    if (icnt < 3u || icnt > 65535u || vcnt == 0u || ib_sz != icnt * 2u || (vb_sz % vcnt) != 0u) {
      continue;
    }
    const uint32_t stride = vb_sz / vcnt;
    if (stride < 12u || static_cast<size_t>(ib_off) + ib_sz > data_sz ||
        static_cast<size_t>(vb_off) + vb_sz > data_sz) {
      continue;
    }
    const int pos_off = (mat_idx < mat_cnt) ? materials[mat_idx].pos_off : 0;
    if (pos_off < 0 || static_cast<uint32_t>(pos_off) + 12u > stride) {
      continue;
    }
    const int rigid_bone_byte_off =
        (mat_idx < mat_cnt) ? materials[mat_idx].rigid_bone_byte_off : -1;

    int16_t mesh_bones[28];
    uint32_t active_bones = 0u;
    if (!is_multibone) {
      mesh_bones[0] = 0;
      active_bones = 1u;
    } else {
      for (int k = 0; k < 28; ++k) {
        const int16_t b = ReadBES16(m + 0x10u + static_cast<size_t>(k) * 2u);
        if (b < 0 || static_cast<uint32_t>(b) >= bone_cnt) {
          break;
        }
        mesh_bones[active_bones++] = b;
      }
      if (active_bones == 0u) {
        mesh_bones[0] = 0;
        active_bones = 1u;
      }
    }

    const uint32_t base_vertex = static_cast<uint32_t>(out.positions_xyz.size() / 3u);
    out.positions_xyz.reserve(out.positions_xyz.size() + static_cast<size_t>(vcnt) * 3u);
    out.surf_verts.reserve(out.surf_verts.size() + static_cast<size_t>(vcnt));

    const uint8_t* src_vb = flv + data_off + vb_off;
    const bool read_vtx_bone = is_multibone && active_bones > 1u && rigid_bone_byte_off >= 0 &&
                               static_cast<uint32_t>(rigid_bone_byte_off) < stride;
    const int nrm_off = (mat_idx < mat_cnt) ? materials[mat_idx].normal_off : -1;
    const uint32_t nrm_type = (mat_idx < mat_cnt) ? materials[mat_idx].normal_type : 0x12u;
    const bool has_vtx_nrm = (nrm_off >= 0 && static_cast<uint32_t>(nrm_off) + 4u <= stride);
    const int col_off = (mat_idx < mat_cnt) ? materials[mat_idx].color_off : -1;
    const bool has_vtx_col = (col_off >= 0 && static_cast<uint32_t>(col_off) + 4u <= stride);
    const int uv_off = (mat_idx < mat_cnt) ? materials[mat_idx].uv_off : -1;
    const uint32_t uv_type = (mat_idx < mat_cnt) ? materials[mat_idx].uv_type : 0x15u;
    const uint32_t uv_bytes = (uv_type == 0x01u || uv_type == 0x16u) ? 8u : 4u;
    const bool has_vtx_uv = (uv_off >= 0 && static_cast<uint32_t>(uv_off) + uv_bytes <= stride);

    const bool map_is_pure_structure = IsPureStructureMap(GetLiveMissionSnapshot().map_id);
    const bool can_classify_terrain =
        !map_is_pure_structure && !is_multibone &&
        (stride == 24u || stride == 28u || stride == 32u) && vb_sz >= 256u &&
        (mat_idx >= mat_cnt || !materials[mat_idx].is_architectural_mat);
    std::vector<std::array<float, 3>> sub_nrms;
    if (can_classify_terrain) {
      sub_nrms.resize(vcnt);
    }
    float sbmin[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                      std::numeric_limits<float>::max()};
    float sbmax[3] = {std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(),
                      std::numeric_limits<float>::lowest()};

    for (uint32_t vi = 0; vi < vcnt; ++vi) {
      const uint8_t* sv = src_vb + static_cast<size_t>(vi) * stride;
      const float raw_p[3] = {ReadBEF32(sv + pos_off + 0), ReadBEF32(sv + pos_off + 4),
                              ReadBEF32(sv + pos_off + 8)};
      uint32_t b_idx = static_cast<uint32_t>(mesh_bones[0]);
      if (read_vtx_bone) {
        const uint8_t slot = sv[rigid_bone_byte_off];
        if (slot < active_bones) {
          b_idx = static_cast<uint32_t>(mesh_bones[slot]);
        }
      }
      float p[3];
      if (b_idx < bone_world.size()) {
        TransformPointRowVec(bone_world[b_idx], raw_p, p);
      } else {
        p[0] = raw_p[0];
        p[1] = raw_p[1];
        p[2] = raw_p[2];
      }
      if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) {
        p[0] = p[1] = p[2] = 0.0f;
      }
      out.positions_xyz.push_back(p[0]);
      out.positions_xyz.push_back(p[1]);
      out.positions_xyz.push_back(p[2]);

      float n_raw[3] = {0.0f, 1.0f, 0.0f};
      if (has_vtx_nrm) {
        DecodeFlverNormalAt(sv, nrm_off, nrm_type, n_raw);
      } else if (stride >= 16u) {
        DecodeFlverNormalS8x4(sv, n_raw);
      }
      float n_tr[3];
      if (b_idx < bone_world.size()) {
        TransformNormalRowVec(bone_world[b_idx], n_raw, n_tr);
      } else {
        n_tr[0] = n_raw[0]; n_tr[1] = n_raw[1]; n_tr[2] = n_raw[2];
      }
      uint32_t packed_col = 0xFFFFFFFFu;
      if (has_vtx_col) {
        // X360 FLVER0 UBYTE4N COLOR stores bytes in [R, G, B, A] order in memory (byte3=A is 255).
        // Pack LE RGBA8 (R | G<<8 | B<<16 | A<<24) so UnpackRgba8Rtr decodes true RGB without
        // putting Alpha=255 into the Blue channel.
        const uint8_t cr = sv[col_off + 0];
        const uint8_t cg = sv[col_off + 1];
        const uint8_t cb = sv[col_off + 2];
        const uint8_t ca = sv[col_off + 3];
        packed_col = static_cast<uint32_t>(cr) | (static_cast<uint32_t>(cg) << 8u) |
                     (static_cast<uint32_t>(cb) << 16u) | (static_cast<uint32_t>(ca) << 24u);
      }
      float uv0 = 0.0f, uv1 = 0.0f;
      if (has_vtx_uv) {
        if (uv_type == 0x01u) {
          uv0 = ReadBEF32(sv + uv_off + 0);
          uv1 = ReadBEF32(sv + uv_off + 4);
        } else {
          uv0 = static_cast<float>(ReadBES16(sv + uv_off + 0)) * (1.0f / 1024.0f);
          uv1 = static_cast<float>(ReadBES16(sv + uv_off + 2)) * (1.0f / 1024.0f);
        }
      }
      rex::gpu::AcfaRtSurfVertex sv_out{};
      sv_out.packed_nrm = PackOct16x2(n_tr[0], n_tr[1], n_tr[2]);
      sv_out.packed_color = packed_col;
      sv_out.packed_uv = PackHalf2(uv0, uv1);
      out.surf_verts.push_back(sv_out);

      for (int c = 0; c < 3; ++c) {
        bmin[c] = std::min(bmin[c], p[c]);
        bmax[c] = std::max(bmax[c], p[c]);
        sbmin[c] = std::min(sbmin[c], p[c]);
        sbmax[c] = std::max(sbmax[c], p[c]);
      }
      if (can_classify_terrain) {
        sub_nrms[vi] = {n_tr[0], n_tr[1], n_tr[2]};
      }
    }

    // Unroll BE u16 triangle strip (0xFFFF restart) to u32 triangle list with consistent winding.
    const uint8_t* src_ib = flv + data_off + ib_off;
    const size_t sub_idx_start = out.indices.size();
    out.indices.reserve(out.indices.size() + static_cast<size_t>(icnt) * 3u);
    uint32_t strip_run = 0u;
    uint16_t prev0 = 0xFFFFu;
    uint16_t prev1 = 0xFFFFu;
    uint32_t sub_tris = 0u;
    uint32_t sub_up_sloped = 0u;
    uint32_t sub_vertical_wall = 0u;
    uint32_t sub_curved = 0u;
    double sub_edge_sum = 0.0;
    for (uint32_t ii = 0; ii < icnt; ++ii) {
      const uint16_t cur = ReadBE16(src_ib + static_cast<size_t>(ii) * 2u);
      if (cur == 0xFFFFu) {
        strip_run = 0u;
        prev0 = prev1 = 0xFFFFu;
        continue;
      }
      if (strip_run >= 2u) {
        if (prev0 != prev1 && prev1 != cur && prev0 != cur && prev0 < vcnt && prev1 < vcnt &&
            cur < vcnt) {
          const uint32_t i0 = ((strip_run & 1u) == 0u) ? prev0 : prev1;
          const uint32_t i1 = ((strip_run & 1u) == 0u) ? prev1 : prev0;
          const uint32_t i2 = cur;
          out.indices.push_back(base_vertex + i0);
          out.indices.push_back(base_vertex + i1);
          out.indices.push_back(base_vertex + i2);
          if (can_classify_terrain) {
            ++sub_tris;
            const float* pa = &out.positions_xyz[(base_vertex + i0) * 3u];
            const float* pb = &out.positions_xyz[(base_vertex + i1) * 3u];
            const float* pc = &out.positions_xyz[(base_vertex + i2) * 3u];
            auto dist3 = [](const float* u, const float* v) noexcept -> float {
              const float dx = u[0] - v[0], dy = u[1] - v[1], dz = u[2] - v[2];
              return std::sqrt(dx * dx + dy * dy + dz * dz);
            };
            sub_edge_sum += static_cast<double>(dist3(pa, pb) + dist3(pb, pc) + dist3(pc, pa)) *
                            (1.0 / 3.0);
            const float abx = pb[0] - pa[0], aby = pb[1] - pa[1], abz = pb[2] - pa[2];
            const float acx = pc[0] - pa[0], acy = pc[1] - pa[1], acz = pc[2] - pa[2];
            const float fnx = aby * acz - abz * acy;
            const float fny = abz * acx - abx * acz;
            const float fnz = abx * acy - aby * acx;
            const float flen = std::sqrt(fnx * fnx + fny * fny + fnz * fnz);
            if (flen > 1e-5f) {
              const float ay = std::fabs(fny / flen);
              if (ay > 0.15f && ay < 0.992f) {
                ++sub_up_sloped;
              }
              if (ay < 0.10f) {
                ++sub_vertical_wall;
              }
            }
            const auto& na = sub_nrms[i0];
            const auto& nb = sub_nrms[i1];
            const auto& nc = sub_nrms[i2];
            const float d01 = na[0] * nb[0] + na[1] * nb[1] + na[2] * nb[2];
            const float d12 = nb[0] * nc[0] + nb[1] * nc[1] + nb[2] * nc[2];
            const float d20 = nc[0] * na[0] + nc[1] * na[1] + nc[2] * na[2];
            const float dmin = std::min({d01, d12, d20});
            if (dmin > 0.35f && dmin < 0.9985f) {
              ++sub_curved;
            }
          }
        }
      }
      prev0 = prev1;
      prev1 = cur;
      ++strip_run;
    }

    if (can_classify_terrain && sub_tris >= 16u) {
      const float ext_x = sbmax[0] - sbmin[0];
      const float ext_y = sbmax[1] - sbmin[1];
      const float ext_z = sbmax[2] - sbmin[2];
      const float horiz_ext = std::max(ext_x, ext_z);
      const float min_horiz = std::min(ext_x, ext_z);
      const float avg_edge = static_cast<float>(sub_edge_sum / static_cast<double>(sub_tris));
      const float up_sloped_ratio =
          static_cast<float>(sub_up_sloped) / static_cast<float>(sub_tris);
      const float wall_ratio =
          static_cast<float>(sub_vertical_wall) / static_cast<float>(sub_tris);
      const float curved_ratio = static_cast<float>(sub_curved) / static_cast<float>(sub_tris);
      const bool is_explicit = (mat_idx < mat_cnt) && materials[mat_idx].is_explicit_terrain_mtd;
      const uint8_t biome = (mat_idx < mat_cnt) ? materials[mat_idx].biome_hint : 0u;

      // Strict Natural-Landform-Only Predicate (verified across all 35 maps + 1,245 obj.bnd FLVERs):
      // Rejects ALL highways, bridges, parapet walls, concrete piers, hangars, and buildings:
      //   - Explicit terrain MTDs (MultiGround/desert/snow/SnowBumpmap/GrassField): require broad
      //     footprint (>=150x80m), non-flat relief (ext_y>=6m or up_slop>=8%), low vertical walls (<=15%).
      //   - Generic MTDs (Default/Bumpmap on mountains/dunes/hills): require massive 3D organic
      //     landform (>=350x150m, ext_y>=18m, avg_edge>=28m), upward slopes (>=22%),
      //     smooth shared normals (curved>=20%), and <=12% vertical walls.
      const bool qualifies_candidate =
          (is_explicit && horiz_ext >= 150.0f && min_horiz >= 80.0f &&
           (ext_y >= 6.0f || up_sloped_ratio >= 0.08f) && wall_ratio <= 0.15f) ||
          (!is_explicit && horiz_ext >= 350.0f && min_horiz >= 150.0f && ext_y >= 18.0f &&
           avg_edge >= 28.0f && up_sloped_ratio >= 0.22f && wall_ratio <= 0.12f &&
           curved_ratio >= 0.20f);
      if (qualifies_candidate) {
        rex::gpu::AcfaTerrainSubmeshDesc tdesc{};
        tdesc.vb_sig_hash = HashTerrainVbPrefix256(src_vb, vb_sz);
        tdesc.vb_size_bytes = vb_sz;
        tdesc.index_count = icnt;
        tdesc.vertex_count = vcnt;
        tdesc.stride_bytes = static_cast<uint16_t>(stride);
        tdesc.uv_offset_bytes = (stride == 24u) ? 20u : 24u;
        tdesc.is_explicit_mtd = is_explicit ? 1u : 0u;
        tdesc.biome_hint = biome;
        tdesc.horiz_extent_m = horiz_ext;
        tdesc.avg_edge_m = avg_edge;
        tdesc.sloped_ratio = up_sloped_ratio;
        tdesc.curved_ratio = curved_ratio;
        InvokeSubmitTerrainSubmesh(tdesc);
        REXSYS_INFO(
            "AcfaTerrainTess: Registered mtd='{}' mat='{}' biome={} exp={} ext=({:.0f}x{:.0f}x{:.0f}) avgE={:.1f} upS={:.0f}% wall={:.0f}% curv={:.0f}%",
            (mat_idx < mat_cnt) ? materials[mat_idx].mtd_base : "",
            (mat_idx < mat_cnt) ? materials[mat_idx].mat_name : "", static_cast<uint32_t>(biome),
            is_explicit ? 1u : 0u, ext_x, ext_y, ext_z, avg_edge, up_sloped_ratio * 100.0f,
            wall_ratio * 100.0f, curved_ratio * 100.0f);

        // Coarse 2x adaptive Phong subdivision on terrain shadow casters so VSM & DXR mountain/dune
        // silhouettes curve smoothly with GPU hardware tessellation (zero concave self-shadowing).
        auto* bridge = GetBridge();
        const bool do_shadow_subdiv =
            !bridge || (bridge->terrain_tess_enabled.load(std::memory_order_relaxed) != 0u &&
                        bridge->terrain_tess_shadow_subdiv.load(std::memory_order_relaxed) != 0u);
        const float phong_alpha =
            bridge ? std::clamp(bridge->terrain_tess_phong_alpha.load(std::memory_order_relaxed),
                                0.0f, 1.0f)
                   : 0.65f;
        const float min_ext =
            bridge ? bridge->terrain_tess_min_extent.load(std::memory_order_relaxed) : 300.0f;
        const bool qualifies_shadow_subdiv =
            do_shadow_subdiv && phong_alpha > 0.05f &&
            (is_explicit || (horiz_ext >= min_ext && up_sloped_ratio >= 0.22f));
        if (qualifies_shadow_subdiv) {
          const size_t orig_idx_end = out.indices.size();
          std::vector<uint32_t> new_indices;
          new_indices.reserve((orig_idx_end - sub_idx_start) * 2u);
          std::unordered_map<uint64_t, uint32_t> edge_mid_cache;
          edge_mid_cache.reserve(sub_tris * 2u);

          auto get_or_make_phong_mid = [&](uint32_t ga, uint32_t gb) -> uint32_t {
            const uint32_t lo = std::min(ga, gb);
            const uint32_t hi = std::max(ga, gb);
            const uint64_t ekey = (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
            auto it = edge_mid_cache.find(ekey);
            if (it != edge_mid_cache.end()) {
              return it->second;
            }
            const float* pa = &out.positions_xyz[lo * 3u];
            const float* pb = &out.positions_xyz[hi * 3u];
            const auto& na = sub_nrms[lo - base_vertex];
            const auto& nb = sub_nrms[hi - base_vertex];
            const float mx = 0.5f * (pa[0] + pb[0]);
            const float my = 0.5f * (pa[1] + pb[1]);
            const float mz = 0.5f * (pa[2] + pb[2]);
            // Boubekeur & Alexa (2008) symmetric edge Phong projection (matches GPU DS!)
            const float da = (mx - pa[0]) * na[0] + (my - pa[1]) * na[1] + (mz - pa[2]) * na[2];
            const float db = (mx - pb[0]) * nb[0] + (my - pb[1]) * nb[1] + (mz - pb[2]) * nb[2];
            const float ndot = na[0] * nb[0] + na[1] * nb[1] + na[2] * nb[2];
            const float crease_fade = std::clamp((ndot - 0.35f) * (1.0f / 0.30f), 0.0f, 1.0f);
            const float w = phong_alpha * crease_fade;
            const float px = mx - 0.5f * w * (da * na[0] + db * nb[0]);
            const float py = my - 0.5f * w * (da * na[1] + db * nb[1]);
            const float pz = mz - 0.5f * w * (da * na[2] + db * nb[2]);
            const uint32_t mid_idx = static_cast<uint32_t>(out.positions_xyz.size() / 3u);
            out.positions_xyz.push_back(px);
            out.positions_xyz.push_back(py);
            out.positions_xyz.push_back(pz);
            rex::gpu::AcfaRtSurfVertex msv = out.surf_verts[lo];
            msv.packed_nrm = PackOct16x2(na[0] + nb[0], na[1] + nb[1], na[2] + nb[2]);
            out.surf_verts.push_back(msv);
            for (int c = 0; c < 3; ++c) {
              const float v = (c == 0) ? px : ((c == 1) ? py : pz);
              bmin[c] = std::min(bmin[c], v);
              bmax[c] = std::max(bmax[c], v);
            }
            edge_mid_cache.emplace(ekey, mid_idx);
            return mid_idx;
          };

          if (sub_tris <= 8192u) {
            // Pin open boundary edges so subdivided shadow casters never pull away from
            // untessellated concrete walls or adjacent submeshes (matches GPU HS/DS pin_w).
            std::unordered_map<uint64_t, uint32_t> sub_edge_counts;
            sub_edge_counts.reserve(sub_tris * 3u);
            auto add_e = [&](uint32_t a, uint32_t b) {
              const uint64_t k =
                  (static_cast<uint64_t>(std::min(a, b)) << 32) | static_cast<uint64_t>(std::max(a, b));
              ++sub_edge_counts[k];
            };
            for (size_t k = sub_idx_start; k + 2u < orig_idx_end; k += 3u) {
              add_e(out.indices[k + 0u], out.indices[k + 1u]);
              add_e(out.indices[k + 1u], out.indices[k + 2u]);
              add_e(out.indices[k + 2u], out.indices[k + 0u]);
            }
            std::vector<uint8_t> sub_vtx_pinned(vcnt, 0u);
            for (const auto& [ek, cnt] : sub_edge_counts) {
              if (cnt != 2u) {
                const uint32_t ga = static_cast<uint32_t>(ek >> 32);
                const uint32_t gb = static_cast<uint32_t>(ek & 0xFFFFFFFFu);
                if (ga >= base_vertex && (ga - base_vertex) < vcnt) {
                  sub_vtx_pinned[ga - base_vertex] = 1u;
                }
                if (gb >= base_vertex && (gb - base_vertex) < vcnt) {
                  sub_vtx_pinned[gb - base_vertex] = 1u;
                }
              }
            }
            auto get_or_make_pinned_mid = [&](uint32_t ga, uint32_t gb) -> uint32_t {
              const bool pa_pin = (ga >= base_vertex && (ga - base_vertex) < vcnt &&
                                   sub_vtx_pinned[ga - base_vertex] != 0u);
              const bool pb_pin = (gb >= base_vertex && (gb - base_vertex) < vcnt &&
                                   sub_vtx_pinned[gb - base_vertex] != 0u);
              if (pa_pin && pb_pin) {
                const uint32_t lo = std::min(ga, gb);
                const uint32_t hi = std::max(ga, gb);
                const uint64_t ekey =
                    (static_cast<uint64_t>(lo) << 32) | static_cast<uint64_t>(hi);
                auto it = edge_mid_cache.find(ekey);
                if (it != edge_mid_cache.end()) return it->second;
                const float* pa = &out.positions_xyz[lo * 3u];
                const float* pb = &out.positions_xyz[hi * 3u];
                // Compute midpoint into locals BEFORE push_back (push_back may reallocate out.positions_xyz!).
                const float mx = 0.5f * (pa[0] + pb[0]);
                const float my = 0.5f * (pa[1] + pb[1]);
                const float mz = 0.5f * (pa[2] + pb[2]);
                const uint32_t mid_idx = static_cast<uint32_t>(out.positions_xyz.size() / 3u);
                out.positions_xyz.push_back(mx);
                out.positions_xyz.push_back(my);
                out.positions_xyz.push_back(mz);
                out.surf_verts.push_back(out.surf_verts[lo]);
                edge_mid_cache.emplace(ekey, mid_idx);
                return mid_idx;
              }
              return get_or_make_phong_mid(ga, gb);
            };
            for (size_t k = sub_idx_start; k + 2u < orig_idx_end; k += 3u) {
              const uint32_t g0 = out.indices[k + 0u];
              const uint32_t g1 = out.indices[k + 1u];
              const uint32_t g2 = out.indices[k + 2u];
              const uint32_t m01 = get_or_make_pinned_mid(g0, g1);
              const uint32_t m12 = get_or_make_pinned_mid(g1, g2);
              const uint32_t m20 = get_or_make_pinned_mid(g2, g0);
              new_indices.push_back(g0);  new_indices.push_back(m01); new_indices.push_back(m20);
              new_indices.push_back(m01); new_indices.push_back(g1);  new_indices.push_back(m12);
              new_indices.push_back(m20); new_indices.push_back(m12); new_indices.push_back(g2);
              new_indices.push_back(m01); new_indices.push_back(m12); new_indices.push_back(m20);
            }
            out.indices.resize(sub_idx_start);
            out.indices.insert(out.indices.end(), new_indices.begin(), new_indices.end());
          }
        }
      }
    }

    const size_t sub_idx_end = out.indices.size();
    if (sub_idx_end > sub_idx_start) {
      rex::gpu::AcfaRtSubmeshRange rng{};
      rng.first_tri = static_cast<uint32_t>(sub_idx_start / 3u);
      rng.tri_count = static_cast<uint32_t>((sub_idx_end - sub_idx_start) / 3u);
      rng.diffuse_tex_hash = (mat_idx < mat_cnt) ? materials[mat_idx].diffuse_tex_hash : 0ull;
      rng.vb_sig_hash = HashSubmeshVbSig128(src_vb, vb_sz);
      rng.flags = ((mat_idx < mat_cnt && materials[mat_idx].is_emissive) ? 1u : 0u) |
                  (has_vtx_col ? 2u : 0u);
      out.submesh_ranges.push_back(rng);
    }
  }

  if (out.positions_xyz.empty() || out.indices.size() < 3u) {
    out = {};
    return false;
  }

  out.content_hash = HashBytesFnv1a64(flv, total_flv_size);
  out.flags = is_multibone ? 2u : 0u;
  for (int c = 0; c < 3; ++c) {
    out.aabb_min[c] = bmin[c];
    out.aabb_max[c] = bmax[c];
  }
  return true;
}

void SubmitHostMeshToRenderer(uint32_t guest_slot0_res, const HostMeshExtractResult& mesh) {
  if (guest_slot0_res == 0u || mesh.positions_xyz.empty() || mesh.indices.size() < 3u) {
    return;
  }
  rex::gpu::AcfaHostMeshUploadDesc desc{};
  desc.content_hash = mesh.content_hash;
  desc.guest_slot0_res = guest_slot0_res;
  desc.vertex_count = static_cast<uint32_t>(mesh.positions_xyz.size() / 3u);
  desc.index_count = static_cast<uint32_t>(mesh.indices.size());
  desc.flags = mesh.flags;
  desc.positions_xyz = mesh.positions_xyz.data();
  desc.indices = mesh.indices.data();
  if (mesh.surf_verts.size() == desc.vertex_count) {
    desc.surf_verts = mesh.surf_verts.data();
  }
  if (!mesh.submesh_ranges.empty()) {
    desc.submesh_ranges = mesh.submesh_ranges.data();
    desc.submesh_range_count = static_cast<uint32_t>(mesh.submesh_ranges.size());
  }
  std::memcpy(desc.aabb_min, mesh.aabb_min, sizeof(desc.aabb_min));
  std::memcpy(desc.aabb_max, mesh.aabb_max, sizeof(desc.aabb_max));
  InvokeSubmitHostMesh(desc);
}

void RegisterSceneObjectByPtr(uint32_t obj_addr) {
  if (obj_addr < 0x10000u || obj_addr > 0xFFFFFE00u) {
    return;
  }
  uint32_t prev_count = 0u;
  uint32_t new_count = 0u;
  {
    std::unique_lock<std::shared_mutex> lk(g_scene_objs_mtx);
    prev_count = static_cast<uint32_t>(g_scene_objs.size());
    g_scene_objs.try_emplace(obj_addr, RegisteredSceneObj{});
    new_count = static_cast<uint32_t>(g_scene_objs.size());
  }
  if (prev_count == 0u && new_count > 0u) {
    OnSceneObjectCountSampled(new_count);
  }
}

void RegisterSceneObjectForShadows(uint32_t obj_addr, uint8_t part_type, uint16_t flags) {
  if (obj_addr < 0x10000u || obj_addr > 0xFFFFFE00u) {
    return;
  }
  // Keep MapPieces (0) and Objects (1) that are visible in main pass (0x0010) and not skybox (0xC000).
  const bool eligible =
      (part_type == 0u || part_type == 1u) && ((flags & 0x0010u) != 0u) && ((flags & 0xC000u) == 0u);
  uint32_t prev_count = 0u;
  uint32_t new_count = 0u;
  {
    std::unique_lock<std::shared_mutex> lk(g_scene_objs_mtx);
    prev_count = static_cast<uint32_t>(g_scene_objs.size());
    if (!eligible) {
      g_scene_objs.erase(obj_addr);
    } else {
      RegisteredSceneObj entry{};
      entry.part_type = part_type;
      entry.flags = flags;
      g_scene_objs[obj_addr] = entry;
    }
    new_count = static_cast<uint32_t>(g_scene_objs.size());
  }
  if ((prev_count == 0u && new_count > 0u) || (prev_count > 0u && new_count == 0u)) {
    OnSceneObjectCountSampled(new_count);
  }
}

void UnregisterSceneObjectForShadows(uint32_t obj_addr) {
  uint32_t remaining = 0u;
  {
    std::unique_lock<std::shared_mutex> lk(g_scene_objs_mtx);
    auto it = g_scene_objs.find(obj_addr);
    if (it != g_scene_objs.end()) {
      if (it->second.last_model_inst != 0u) {
        g_live_model_insts.erase(it->second.last_model_inst);
        g_mutated_model_insts.erase(it->second.last_model_inst);
      }
      g_scene_objs.erase(it);
    }
    remaining = static_cast<uint32_t>(g_scene_objs.size());
    if (remaining == 0u) {
      g_live_model_insts.clear();
      g_mutated_model_insts.clear();
    }
  }
  if (remaining == 0u) {
    OnSceneObjectCountSampled(0u);
  }
}

void NotifyModelInstSubmeshVisibilityChanged(uint32_t model_inst) {
  if (!IsValidGuestHeapPtr32(model_inst)) {
    return;
  }
  std::unique_lock<std::shared_mutex> lk(g_scene_objs_mtx);
  if (g_live_model_insts.find(model_inst) != g_live_model_insts.end()) {
    g_mutated_model_insts.insert(model_inst);
  }
}

void SyncSceneInstancesAndSun(const uint8_t* guest_base, uint32_t light_dir_addr) {
  if (!guest_base) {
    return;
  }
  auto* bridge = GetBridge();

  // 1. Publish exact CPU sun direction from sub_82717A98 r5 (+0, +4, +8).
  if (bridge && IsGuestSpanReadable(guest_base, light_dir_addr, 12u, 4u)) {
    const float sx = rex::memory::load_and_swap<float>(guest_base + light_dir_addr + 0u);
    const float sy = rex::memory::load_and_swap<float>(guest_base + light_dir_addr + 4u);
    const float sz = rex::memory::load_and_swap<float>(guest_base + light_dir_addr + 8u);
    const float len2 = sx * sx + sy * sy + sz * sz;
    if (std::isfinite(len2) && len2 > 1e-6f && len2 < 1e6f) {
      const float inv_len = 1.0f / std::sqrt(len2);
      bridge->cpu_sun_seq.fetch_add(1u, std::memory_order_acq_rel);
      bridge->cpu_sun_dir[0] = sx * inv_len;
      bridge->cpu_sun_dir[1] = sy * inv_len;
      bridge->cpu_sun_dir[2] = sz * inv_len;
      bridge->cpu_sun_valid.store(1u, std::memory_order_release);
      bridge->cpu_sun_seq.fetch_add(1u, std::memory_order_release);
    }
  }

  static uint32_t s_last_sent_count = ~0u;
  static uint32_t s_last_sent_evict = ~0u;
  static uint64_t s_last_sent_sig_hash = 0ull;

  // Only walk the scene object table when DXR/VSM shadows, DXR RTAO, OR DXR RTR is selected.
  const bool need_rt_scene =
      bridge &&
      (bridge->shadow_backend_mode.load(std::memory_order_relaxed) != 0u ||
       (bridge->gtao_enabled.load(std::memory_order_relaxed) != 0u &&
        bridge->ao_backend_mode.load(std::memory_order_relaxed) == 1u) ||
       bridge->refl_backend_mode.load(std::memory_order_relaxed) == 2u);
  if (!need_rt_scene) {
    s_last_sent_count = ~0u;
    s_last_sent_evict = ~0u;
    s_last_sent_sig_hash = 0ull;
    uint32_t count = 0u;
    {
      std::shared_lock<std::shared_mutex> lk(g_scene_objs_mtx);
      count = static_cast<uint32_t>(g_scene_objs.size());
    }
    OnSceneObjectCountSampled(count);
    return;
  }

  thread_local std::vector<rex::gpu::AcfaSceneInstanceUpload> s_uploads;
  s_uploads.clear();

  uint32_t diag_reg = 0u;
  uint32_t diag_alive = 0u;
  uint32_t diag_eligible = 0u;
  uint32_t diag_resolved = 0u;
  uint32_t diag_skip_sky = 0u;
  uint32_t diag_skip_other = 0u;
  uint32_t diag_skip_broken2 = 0u;
  uint32_t diag_skip_hide406 = 0u;
  uint32_t diag_skip_partial = 0u;
  uint32_t diag_rubble = 0u;
  uint32_t diag_dyn_tracked = 0u;
  uint8_t diag_skip_pt = 0u;
  uint16_t diag_skip_flags = 0u;
  bool diag_has_sample = false;
  float diag_tx = 0.0f, diag_ty = 0.0f, diag_tz = 0.0f;
  std::array<float, 16> diag_raw_m{};
  bool diag_was_row_vec = true;
  bool any_changed = false;
  uint64_t emit_sig_hash = 0ull;

  auto load_obj_world_3x4 = [&](uint32_t obj_addr, std::array<float, 12>& out_w3x4,
                                float out_raw_m[16], bool& out_row_vec) noexcept -> bool {
    auto load_mat = [&](uint32_t mat_off, float out_m[16]) noexcept -> bool {
      float basis_energy = 0.0f;
      for (uint32_t i = 0; i < 16u; ++i) {
        out_m[i] = rex::memory::load_and_swap<float>(guest_base + obj_addr + mat_off + i * 4u);
        if (!std::isfinite(out_m[i]) || std::fabs(out_m[i]) > 1e7f) {
          return false;
        }
        if (i == 0u || i == 5u || i == 10u || i == 1u || i == 2u || i == 4u || i == 6u ||
            i == 8u || i == 9u) {
          basis_energy += out_m[i] * out_m[i];
        }
      }
      return basis_energy > 1e-6f;
    };
    if (!load_mat(144u, out_raw_m) && !load_mat(80u, out_raw_m)) {
      return false;
    }
    const float row_vec_err = std::fabs(out_raw_m[3]) + std::fabs(out_raw_m[7]) +
                              std::fabs(out_raw_m[11]) + std::fabs(out_raw_m[15] - 1.0f);
    const float col_vec_err = std::fabs(out_raw_m[12]) + std::fabs(out_raw_m[13]) +
                              std::fabs(out_raw_m[14]) + std::fabs(out_raw_m[15] - 1.0f);
    out_row_vec = (row_vec_err <= col_vec_err);
    if (out_row_vec) {
      out_w3x4[0] = out_raw_m[0];   out_w3x4[1] = out_raw_m[4];   out_w3x4[2] = out_raw_m[8];   out_w3x4[3] = out_raw_m[12];
      out_w3x4[4] = out_raw_m[1];   out_w3x4[5] = out_raw_m[5];   out_w3x4[6] = out_raw_m[9];   out_w3x4[7] = out_raw_m[13];
      out_w3x4[8] = out_raw_m[2];   out_w3x4[9] = out_raw_m[6];   out_w3x4[10] = out_raw_m[10]; out_w3x4[11] = out_raw_m[14];
    } else {
      std::memcpy(out_w3x4.data(), out_raw_m, 12u * sizeof(float));
    }
    return true;
  };

  auto emit_dynamic_tracked = [&](uint32_t obj_addr, RegisteredSceneObj& rec, uint8_t part_type,
                                  uint32_t opt_slot0_res) noexcept {
    std::array<float, 12> w3x4{};
    float raw_m[16]{};
    bool row_vec = true;
    if (!load_obj_world_3x4(obj_addr, w3x4, raw_m, row_vec)) {
      return;
    }
    bool mat_dirty = !rec.has_last;
    if (!mat_dirty) {
      for (int k = 0; k < 12; ++k) {
        if (std::fabs(w3x4[k] - rec.last_world_3x4[k]) > 1e-4f) {
          mat_dirty = true;
          break;
        }
      }
    }
    rec.last_world_3x4 = w3x4;
    rec.has_last = true;
    if (mat_dirty) {
      any_changed = true;
    }
    rex::gpu::AcfaSceneInstanceUpload up{};
    up.obj_key = static_cast<uint64_t>(obj_addr);
    up.guest_slot0_res = opt_slot0_res;
    // bit3 (0x8) = kInstFlagDynamicTracked (excluded from Track A static pool; tracks live
    // obj+144 world transform for persistent frustum-proof Track B BLASes & cold-start pt=2).
    up.flags = 8u | (part_type == 1u ? 1u : 0u) | (mat_dirty ? 2u : 0u);
    std::memcpy(up.world_3x4, w3x4.data(), sizeof(up.world_3x4));
    emit_sig_hash ^= (up.obj_key * 0x517CC1B727220A95ull) ^
                     (static_cast<uint64_t>(opt_slot0_res) * 0x94D049BB133111EBull);
    s_uploads.push_back(up);
    ++diag_dyn_tracked;
  };

  {
    std::unique_lock<std::shared_mutex> lk(g_scene_objs_mtx);
    diag_reg = static_cast<uint32_t>(g_scene_objs.size());
    s_uploads.reserve(g_scene_objs.size());
    for (auto& [obj_addr, rec] : g_scene_objs) {
      // Verified in sub_8229CD10 (acfa_recomp.163.cpp:3055) + sub_822B3830 + sub_822B37B0 +
      // sub_8254F1F0 (acfa_recomp.29.cpp:13264) + sub_8254E328:
      // - obj+264: 0=intact, 1=simple-destroyed, 2=breakable-destroyed (sub_822B37B0), 3=dead.
      // - obj+276 != 0: live visibility/draw gate (cleared to 0 when simple objects/ships despawn).
      // - obj+260: model_inst; model_inst+288 = cur_state (0..2);
      //   model_inst+406+s != 0 -> state s is COMPLETELY HIDDEN (all meshes destroyed, sub_8254E328);
      //   model_inst+403+s == 1 -> secondary broken/rubble state s (s > cur_state) is ACTIVE.
      // - obj+144: live 4x4 world matrix (obj+80 is initial spawn matrix);
      // - obj+320: draw_info (u8 part_type at +320, u16 flags at +326);
      // - obj+456: breakable destruction controller (brk+12 = bone collapse animation controller).
      if (!IsGuestHeapReadable(guest_base, obj_addr, 460u, 4u)) {
        continue;
      }
      const uint32_t alive_state = rex::memory::load_and_swap<uint32_t>(guest_base + obj_addr + 264u);
      if (alive_state >= 3u) {
        continue;
      }
      const uint32_t draw_visible =
          rex::memory::load_and_swap<uint32_t>(guest_base + obj_addr + 276u);
      if (draw_visible == 0u) {
        continue;
      }
      ++diag_alive;

      const uint8_t part_type = guest_base[obj_addr + 320u];
      const uint16_t flags = rex::memory::load_and_swap<uint16_t>(guest_base + obj_addr + 326u);
      // MapPieces (0) and intact Objects (1) go into Track A static FLVER0 BLAS pool.
      // Enemies, Arms Forts, Ships, Turrets, and NEXTs (part_type == 2) are published as
      // dynamic-tracked live transforms (flags & 0x8) so Track B can persist their GPU-skinned
      // BLASes across camera frustum exits with live obj+144 rigid motion!
      const bool is_skybox = ((flags & 0x8000u) != 0u);
      const bool is_map_or_obj = (part_type == 0u || part_type == 1u);
      const bool is_dynamic_entity = (part_type == 2u);
      const bool is_next_or_scripted = (part_type == 255u);
      const bool is_shadow_src = ((flags & 0x0040u) != 0u);
      const bool is_visible_part = ((flags & 0x0010u) != 0u) && ((flags & 0x4000u) == 0u);
      if (is_skybox) {
        ++diag_skip_sky;
        continue;
      }
      if ((is_dynamic_entity || is_next_or_scripted) && (is_shadow_src || is_visible_part)) {
        bool allow_emit = is_dynamic_entity;
        if (is_next_or_scripted) {
          // Enemy/ally NEXTs (e.g. White Glint) and moving scripted actors use part_type == 0xFF.
          // Exclude origin-parked (0,0,0) scripted placeholders so static origin meshes never alias.
          std::array<float, 12> sw{};
          float sm[16]{};
          bool srv = true;
          if (load_obj_world_3x4(obj_addr, sw, sm, srv)) {
            const float pos_len2 = sw[3] * sw[3] + sw[7] * sw[7] + sw[11] * sw[11];
            allow_emit = (pos_len2 > 0.25f);
          }
        }
        if (allow_emit) {
          rec.part_type = part_type;
          rec.flags = flags;
          uint32_t dyn_slot0 = 0u;
          if (is_dynamic_entity) {
            const uint32_t model_inst =
                rex::memory::load_and_swap<uint32_t>(guest_base + obj_addr + 260u);
            if (IsGuestHeapReadable(guest_base, model_inst, 412u, 4u)) {
              const uint32_t cur_state =
                  rex::memory::load_and_swap<uint32_t>(guest_base + model_inst + 288u);
              if (cur_state < 3u) {
                ResolveStateSlot0(guest_base, model_inst, cur_state, dyn_slot0);
              }
            }
          }
          emit_dynamic_tracked(obj_addr, rec, part_type, dyn_slot0);
        }
        if (diag_skip_other == 0u) {
          diag_skip_pt = part_type;
          diag_skip_flags = flags;
        }
        ++diag_skip_other;
        continue;
      }
      if (!is_map_or_obj || (!is_shadow_src && !is_visible_part)) {
        if (diag_skip_other == 0u) {
          diag_skip_pt = part_type;
          diag_skip_flags = flags;
        }
        ++diag_skip_other;
        continue;
      }
      rec.part_type = part_type;
      rec.flags = flags;
      ++diag_eligible;

      const uint32_t model_inst = rex::memory::load_and_swap<uint32_t>(guest_base + obj_addr + 260u);
      if (!IsGuestHeapReadable(guest_base, model_inst, 412u, 4u)) {
        continue;
      }
      if (rec.last_model_inst != model_inst) {
        if (rec.last_model_inst != 0u) {
          g_live_model_insts.erase(rec.last_model_inst);
          g_mutated_model_insts.erase(rec.last_model_inst);
        }
        rec.last_model_inst = model_inst;
        g_live_model_insts.insert(model_inst);
      }

      const uint32_t cur_state =
          rex::memory::load_and_swap<uint32_t>(guest_base + model_inst + 288u);
      if (cur_state >= 3u) {
        continue;
      }
      const uint8_t hide_state[3] = {
          guest_base[model_inst + 406u],
          guest_base[model_inst + 407u],
          guest_base[model_inst + 408u],
      };
      const uint8_t overlay_state[3] = {
          guest_base[model_inst + 403u],
          guest_base[model_inst + 404u],
          guest_base[model_inst + 405u],
      };

      const bool is_object = (part_type == 1u);
      const bool is_partial_mutated =
          is_object && (g_mutated_model_insts.find(model_inst) != g_mutated_model_insts.end());

      // Check whether a breakable Object (part_type == 1) owns a bone-collapse animation
      // controller (obj+456 -> brk+12). Note: sub_825E9990 verifies state 1 is AC:FA's Havok
      // shattering/falling debris mesh (brk+8), which tumbles away in world space for ~3-4s
      // before despawning — NEVER freeze state 1 in Track A's static bind-pose BLAS (let Track B
      // capture falling debris live!). Only state 2 (permanent static ruin/stump, if present and
      // not bone-animated) belongs in Track A.
      bool has_break_anim = false;
      if (is_object && alive_state == 2u) {
        const uint32_t brk_ctrl =
            rex::memory::load_and_swap<uint32_t>(guest_base + obj_addr + 456u);
        if (IsGuestHeapReadable(guest_base, brk_ctrl, 16u, 4u)) {
          const uint32_t anim_ctrl =
              rex::memory::load_and_swap<uint32_t>(guest_base + brk_ctrl + 12u);
          has_break_anim = IsValidGuestHeapPtr32(anim_ctrl);
        }
      }

      // Build the exact list of active static states matching sub_8254F1F0 (loc_8254F340..F448).
      uint32_t emit_states[3];
      uint32_t emit_slot0[3];
      uint32_t emit_count = 0u;

      if (is_object && alive_state == 2u) {
        if (hide_state[cur_state] == 0u) {
          // Destroyed breakable Object whose primary state wasn't whole-hidden via +406:
          // it broke via bone collapse animation or partial sub-mesh hiding. Evict from Track A
          // so stale intact shadows/AO vanish and Track B captures any live collapsed/rubble draws.
          // Publish as dynamic-tracked (slot0=0) so surviving off-screen parts stay shadowed.
          emit_dynamic_tracked(obj_addr, rec, part_type, 0u);
          ++diag_skip_broken2;
          continue;
        }
        ++diag_skip_hide406;
        // Primary intact state is hidden; skip state 1 (Havok falling debris — handled live by
        // Track B) and only emit state 2 (permanent static ruined foundation) if active.
        if (!has_break_anim && cur_state < 2u && overlay_state[2] == 1u && hide_state[2] == 0u) {
          uint32_t s_slot0 = 0u;
          if (ResolveStateSlot0(guest_base, model_inst, 2u, s_slot0)) {
            emit_states[emit_count] = 2u;
            emit_slot0[emit_count] = s_slot0;
            ++emit_count;
            ++diag_rubble;
          }
        }
        if (emit_count == 0u) {
          continue;
        }
      } else {
        // Intact or partially damaged object (alive_state < 2):
        if (hide_state[cur_state] != 0u) {
          ++diag_skip_hide406;
        } else if (is_partial_mutated) {
          // Individual sub-meshes were hidden by sub_8254E9E0 while cur_state remains partially
          // visible. Evict the full-mesh CPU BLAS from Track A so Track B captures ONLY the
          // surviving visible sub-meshes live, and track obj+144 so it persists off-screen!
          emit_dynamic_tracked(obj_addr, rec, part_type, 0u);
          ++diag_skip_partial;
          continue;
        } else {
          uint32_t s_slot0 = 0u;
          if (ResolveStateSlot0(guest_base, model_inst, cur_state, s_slot0)) {
            emit_states[emit_count] = cur_state;
            emit_slot0[emit_count] = s_slot0;
            ++emit_count;
          }
        }
        // Skip state 1 (Havok falling debris) for destructible Objects (part_type == 1); only
        // emit static permanent ruin state 2 (or non-object overlays) into Track A.
        const uint32_t first_overlay = is_object ? std::max<uint32_t>(cur_state + 1u, 2u)
                                                 : (cur_state + 1u);
        for (uint32_t s = first_overlay; s < 3u; ++s) {
          if (overlay_state[s] == 1u && hide_state[s] == 0u) {
            uint32_t s_slot0 = 0u;
            if (ResolveStateSlot0(guest_base, model_inst, s, s_slot0)) {
              emit_states[emit_count] = s;
              emit_slot0[emit_count] = s_slot0;
              ++emit_count;
              ++diag_rubble;
            }
          }
        }
        if (emit_count == 0u) {
          continue;
        }
      }
      ++diag_resolved;

      float m[16]{};
      std::array<float, 12> w3x4{};
      bool is_row_vec = true;
      if (!load_obj_world_3x4(obj_addr, w3x4, m, is_row_vec)) {
        continue;
      }

      if (!diag_has_sample &&
          (std::fabs(w3x4[3]) + std::fabs(w3x4[7]) + std::fabs(w3x4[11]) > 0.1f)) {
        diag_tx = w3x4[3];
        diag_ty = w3x4[7];
        diag_tz = w3x4[11];
        std::memcpy(diag_raw_m.data(), m, sizeof(m));
        diag_was_row_vec = is_row_vec;
        diag_has_sample = true;
      }

      bool mat_dirty = !rec.has_last;
      if (!mat_dirty) {
        for (int k = 0; k < 12; ++k) {
          if (std::fabs(w3x4[k] - rec.last_world_3x4[k]) > 1e-4f) {
            mat_dirty = true;
            break;
          }
        }
      }
      rec.last_world_3x4 = w3x4;
      rec.has_last = true;

      for (uint32_t ei = 0u; ei < emit_count; ++ei) {
        const uint32_t st = emit_states[ei];
        const uint32_t slot0_res = emit_slot0[ei];
        const bool dirty = mat_dirty || (rec.last_slot0_res[st] != slot0_res);
        if (dirty) {
          any_changed = true;
        }
        rec.last_slot0_res[st] = slot0_res;

        rex::gpu::AcfaSceneInstanceUpload up{};
        up.obj_key = static_cast<uint64_t>(obj_addr) | (static_cast<uint64_t>(st) << 32);
        up.guest_slot0_res = slot0_res;
        up.flags = (rec.part_type == 1u ? 1u : 0u) | (dirty ? 2u : 0u) | 4u;
        std::memcpy(up.world_3x4, w3x4.data(), sizeof(up.world_3x4));
        emit_sig_hash ^= (up.obj_key * 0x9E3779B97F4A7C15ull) ^
                         (static_cast<uint64_t>(slot0_res) * 0xBF58476D1CE4E5B9ull);
        s_uploads.push_back(up);
      }
    }
  }

  OnSceneObjectCountSampled(diag_reg);

  static uint32_t s_last_logged_up = ~0u;
  static uint32_t s_last_logged_reg = ~0u;
  static uint32_t s_last_logged_evict = ~0u;
  const uint32_t cur_up = static_cast<uint32_t>(s_uploads.size());
  const uint32_t cur_evict =
      diag_skip_broken2 + diag_skip_hide406 + diag_skip_partial + diag_rubble;
  if (cur_up != s_last_logged_up || diag_reg != s_last_logged_reg ||
      cur_evict != s_last_logged_evict) {
    s_last_logged_up = cur_up;
    s_last_logged_reg = diag_reg;
    s_last_logged_evict = cur_evict;
    REXSYS_INFO(
        "AcfaMeshCache: Sync reg={} alive={} elig={} skip_sky={} skip_other={}(pt={},fl=0x{:04X}) "
        "dyn_tracked={} evict(brk2={},hide406={},partial={},rubble={}) resolved={} uploads={} sample_pos=({:.1f},{:.1f},{:.1f}) row_vec={}",
        diag_reg, diag_alive, diag_eligible, diag_skip_sky, diag_skip_other,
        static_cast<uint32_t>(diag_skip_pt), static_cast<uint32_t>(diag_skip_flags),
        diag_dyn_tracked, diag_skip_broken2, diag_skip_hide406, diag_skip_partial, diag_rubble,
        diag_resolved, cur_up, diag_tx, diag_ty, diag_tz, diag_was_row_vec ? 1 : 0);
  }

  // Wave 1.8: Skip IPC/mutex push into AcfaRtScene when no instance changed or was added/evicted.
  if (any_changed || cur_up != s_last_sent_count || cur_evict != s_last_sent_evict ||
      emit_sig_hash != s_last_sent_sig_hash) {
    s_last_sent_count = cur_up;
    s_last_sent_evict = cur_evict;
    s_last_sent_sig_hash = emit_sig_hash;
    InvokeUpdateSceneInstances(s_uploads.data(), cur_up);
  }
}

}  // namespace acfa
