// acfa - ReXGlue Recompiled Project

#include "acfa_lod_state.h"
#include "acfa_mesh_cache.h"
#include "acfa_music.h"
#include "acfa_smd4_synth.h"
#include "acfa_addresses.h"
#include "acfa_funcs.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <rex/gpu/acfa_foundation_bridge.h>
#include <rex/logging/log_category.h>
#include <rex/memory/endian.h>
#include <rex/ppc/call.h>
#include <rex/ppc/hook.h>
#include <rex/settings_registry.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace {

rex::gpu::AcfaFoundationBridge* GetBridge() {
#ifdef _WIN32
  static std::atomic<rex::gpu::AcfaFoundationBridge*> cached{nullptr};
  rex::gpu::AcfaFoundationBridge* bridge = cached.load(std::memory_order_acquire);
  if (bridge) {
    return bridge;
  }
  HMODULE module = GetModuleHandleW(L"rexgpu-xenos-d3d12.dll");
  if (!module) {
    module = GetModuleHandleW(L"rexgpu-xenos-d3d12rd.dll");
  }
  if (!module) {
    module = GetModuleHandleW(L"rexgpu-xenos-d3d12d.dll");
  }
  if (!module) {
    return nullptr;
  }
  auto* proc = reinterpret_cast<rex::gpu::AcfaGetFoundationBridgeFn>(
      GetProcAddress(module, "AcfaGetFoundationBridge"));
  if (!proc) {
    return nullptr;
  }
  bridge = proc();
  if (bridge) {
    cached.store(bridge, std::memory_order_release);
  }
  return bridge;
#else
  return nullptr;
#endif
}

}  // namespace

namespace acfa {

MeshLodState& GetMeshLodState() {
  static MeshLodState s_state{};
  return s_state;
}

MapShadowState& GetMapShadowState() {
  static MapShadowState s_state{};
  return s_state;
}

SkySunAlignState& GetSkySunAlignState() {
  static SkySunAlignState s_state{};
  return s_state;
}

}  // namespace acfa

REX_DETOUR(AcfaShadowMgrUpdate, void, (rex::u32 shadow_mgr, rex::u32 camera, rex::u32 light_dir)) {
  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  constexpr rex::u32 kCascadeSplitsOffset = 0xC530;
  constexpr rex::u32 kFadeOffset = 0xC548;  // 0xC548 = fade_start, 0xC54C = fade_range (meters)
  constexpr rex::u32 kBiasOffset = 0xC550;
  constexpr rex::u32 kCasterExtrusionOffset = 0xC570;
  constexpr rex::u32 kCameraFarOffset = 0x48;
  if (!frame || !frame->base ||
      !acfa::IsGuestSpanReadable(frame->base, shadow_mgr, kCasterExtrusionOffset + 4u, 4u)) {
    original(shadow_mgr, camera, light_dir);
    return;
  }

  rex::u8* base = frame->base;

  float cur[5];
  for (int i = 0; i < 5; ++i) {
    cur[i] = rex::memory::load_and_swap<rex::f32>(base + shadow_mgr + kCascadeSplitsOffset + i * 4);
  }
  float cur_fade[2];
  for (int i = 0; i < 2; ++i) {
    cur_fade[i] = rex::memory::load_and_swap<rex::f32>(base + shadow_mgr + kFadeOffset + i * 4);
  }
  float cur_bias[4];
  for (int i = 0; i < 4; ++i) {
    cur_bias[i] = rex::memory::load_and_swap<rex::f32>(base + shadow_mgr + kBiasOffset + i * 4);
  }
  const float cur_extrusion =
      rex::memory::load_and_swap<rex::f32>(base + shadow_mgr + kCasterExtrusionOffset);
  const bool camera_readable = acfa::IsGuestSpanReadable(base, camera, 400u, 4u);
  const float cam_far =
      camera_readable ? rex::memory::load_and_swap<rex::f32>(base + camera + kCameraFarOffset)
                      : 10000.0f;

  static rex::u32 last_mgr = 0;
  static float orig_splits[5] = {};
  static float last_written[5] = {};
  static float orig_fade[2] = {};
  static float last_written_fade[2] = {};
  static float orig_bias[4] = {};
  static float last_written_bias[4] = {};
  static float orig_extrusion = 0.0f;
  static float last_written_extrusion = 0.0f;
  static bool has_written = false;

  if (shadow_mgr != last_mgr || !has_written) {
    for (int i = 0; i < 5; ++i) {
      orig_splits[i] = cur[i];
    }
    for (int i = 0; i < 2; ++i) {
      orig_fade[i] = cur_fade[i];
    }
    for (int i = 0; i < 4; ++i) {
      orig_bias[i] = cur_bias[i];
    }
    orig_extrusion = cur_extrusion;
    last_mgr = shadow_mgr;
  } else {
    for (int i = 0; i < 5; ++i) {
      if (std::fabs(cur[i] - last_written[i]) > 1e-3f) {
        orig_splits[i] = cur[i];
      }
    }
    for (int i = 0; i < 2; ++i) {
      if (std::fabs(cur_fade[i] - last_written_fade[i]) > 1e-3f) {
        orig_fade[i] = cur_fade[i];
      }
    }
    for (int i = 0; i < 4; ++i) {
      if (std::fabs(cur_bias[i] - last_written_bias[i]) > 1e-6f) {
        orig_bias[i] = cur_bias[i];
      }
    }
    if (std::fabs(cur_extrusion - last_written_extrusion) > 1e-3f) {
      orig_extrusion = cur_extrusion;
    }
  }

  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
  float target[5];
  float target_fade[2];
  float target_bias[4];
  float target_ext = orig_extrusion;
  if (bridge && bridge->shadow_override_enabled.load(std::memory_order_relaxed) != 0) {
    const float scale =
        std::clamp(bridge->shadow_cascade_scale.load(std::memory_order_relaxed), 1.0f, 4.0f);
    const float c0_split_scale =
        std::clamp(bridge->shadow_c0_split_scale.load(std::memory_order_relaxed), 0.25f, 4.0f);
    const float max_dist = std::max(cam_far, 1000.0f);
    target[0] = (orig_splits[0] <= 5.0f) ? orig_splits[0]
                                         : std::min(orig_splits[0] * c0_split_scale, max_dist);
    target[1] = std::max(std::min(orig_splits[1] * c0_split_scale, max_dist), target[0]);
    for (int i = 2; i < 5; ++i) {
      target[i] = std::max(std::min(orig_splits[i] * scale, max_dist), target[i - 1]);
    }
    // Scale shadow fade start/range (0xC548/0xC54C) in proportion to splits[4] so extended
    // cascades actually draw shadows further out instead of fading at vanilla 1700m while
    // wasting Cascade 3 resolution on faded-out distant geometry.
    const float far_scale =
        (orig_splits[4] > 1.0f) ? std::clamp(target[4] / orig_splits[4], 1.0f, 4.0f) : scale;
    target_fade[0] = (orig_fade[0] > 1.0f) ? std::min(orig_fade[0] * far_scale, max_dist)
                                           : orig_fade[0];
    target_fade[1] = (orig_fade[1] > 1.0f) ? std::min(orig_fade[1] * far_scale, max_dist)
                                           : orig_fade[1];
    const float c0_scale =
        std::clamp(bridge->shadow_c0_bias_scale.load(std::memory_order_relaxed), 0.0f, 4.0f);
    const float c1_scale =
        std::clamp(bridge->shadow_c1_bias_scale.load(std::memory_order_relaxed), 0.0f, 4.0f);
    const float param_a_scale =
        std::clamp(bridge->shadow_param_a_scale.load(std::memory_order_relaxed), 0.0f, 4.0f);
    const float param_b_scale =
        std::clamp(bridge->shadow_param_b_scale.load(std::memory_order_relaxed), 0.0f, 4.0f);
    // Account for host shadow atlas resolution scaling (e.g. 2x -> 3840x3840 = half world texel
    // size vs 720p Xbox 360) so Cascade Dist Scale does NOT over-inflate light-space depth bias
    // and peter-pan/erase shadows on mountains and distant cliffs!
    const float res_scale =
        std::clamp(bridge->active_draw_res_scale.load(std::memory_order_relaxed), 1.0f, 4.0f);
    const float orig_c0_span = std::max(orig_splits[1] - orig_splits[0], 1.0f);
    const float active_c0_span = std::max(target[1] - target[0], 1.0f);
    const float c0_auto_bias_scale =
        std::clamp((active_c0_span / orig_c0_span) / res_scale, 1.0f, 4.0f);

    const float orig_c1_span = std::max(orig_splits[2] - orig_splits[1], 1.0f);
    const float active_c1_span = std::max(target[2] - target[1], 1.0f);
    const float c1_span_ratio = active_c1_span / orig_c1_span;
    const float c1_far_ratio = (orig_splits[2] > 1.0f) ? (target[2] / orig_splits[2]) : scale;
    const float c1_auto_bias_scale =
        std::clamp(std::max(c1_span_ratio, c1_far_ratio) / res_scale, 1.0f, 4.0f);

    float base_c0_bias = orig_bias[0];
    if (orig_bias[1] != 0.0f && (orig_bias[0] * orig_bias[1]) > 0.0f &&
        std::fabs(orig_bias[0]) > std::fabs(orig_bias[1])) {
      base_c0_bias = orig_bias[1];
    }
    target_bias[0] = base_c0_bias * c0_auto_bias_scale * c0_scale;
    target_bias[1] = orig_bias[1] * c1_auto_bias_scale * c1_scale;
    target_bias[2] = orig_bias[2] * param_a_scale;
    target_bias[3] = orig_bias[3] * param_b_scale;
    const float req_ext = bridge->shadow_caster_extrusion.load(std::memory_order_relaxed);
    target_ext = (req_ext > 1.0f) ? std::max(orig_extrusion, req_ext) : orig_extrusion;
  } else {
    for (int i = 0; i < 5; ++i) {
      target[i] = orig_splits[i];
    }
    for (int i = 0; i < 2; ++i) {
      target_fade[i] = orig_fade[i];
    }
    for (int i = 0; i < 4; ++i) {
      target_bias[i] = orig_bias[i];
    }
    target_ext = orig_extrusion;
  }

  // ACFA-05: Only extend CSM fade/split out to rt_shadow_max_dist when Clipmap VSM (mode 1)
  // OR hardware DXR 1.1 RT Shadows (mode 2 && dxr_supported) is actually active; non-DXR GPUs
  // with mode 2 in INI must keep normal CSM cascade splits instead of stretching C3 to 12 km.
  const auto is_host_shadow_active = [](const rex::gpu::AcfaFoundationBridge* b) noexcept -> bool {
    if (!b) return false;
    const rex::u32 mode = b->shadow_backend_mode.load(std::memory_order_relaxed);
    return (mode == 1u) || (mode == 2u && b->dxr_supported.load(std::memory_order_relaxed) != 0u);
  };
  if (is_host_shadow_active(bridge)) {
    const float rt_max =
        std::clamp(bridge->rt_shadow_max_dist.load(std::memory_order_relaxed), 500.0f, 30000.0f);
    if (target[4] < rt_max) {
      target[4] = rt_max;
    }
    if (target_fade[0] < rt_max) {
      target_fade[0] = rt_max;
    }
  }

  for (int i = 0; i < 5; ++i) {
    rex::memory::store_and_swap<rex::f32>(base + shadow_mgr + kCascadeSplitsOffset + i * 4,
                                          target[i]);
    last_written[i] = target[i];
  }
  for (int i = 0; i < 2; ++i) {
    rex::memory::store_and_swap<rex::f32>(base + shadow_mgr + kFadeOffset + i * 4, target_fade[i]);
    last_written_fade[i] = target_fade[i];
  }
  for (int i = 0; i < 4; ++i) {
    rex::memory::store_and_swap<rex::f32>(base + shadow_mgr + kBiasOffset + i * 4, target_bias[i]);
    last_written_bias[i] = target_bias[i];
  }
  rex::memory::store_and_swap<rex::f32>(base + shadow_mgr + kCasterExtrusionOffset, target_ext);
  last_written_extrusion = target_ext;
  has_written = true;

  if (bridge) {
    bridge->shadow_hook_active.store(1u, std::memory_order_relaxed);
    bridge->shadow_orig_split0.store(orig_splits[0], std::memory_order_relaxed);
    bridge->shadow_orig_split1.store(orig_splits[1], std::memory_order_relaxed);
    bridge->shadow_orig_split2.store(orig_splits[2], std::memory_order_relaxed);
    bridge->shadow_orig_split3.store(orig_splits[3], std::memory_order_relaxed);
    bridge->shadow_orig_split4.store(orig_splits[4], std::memory_order_relaxed);
    bridge->shadow_active_split0.store(target[0], std::memory_order_relaxed);
    bridge->shadow_active_split1.store(target[1], std::memory_order_relaxed);
    bridge->shadow_active_split2.store(target[2], std::memory_order_relaxed);
    bridge->shadow_active_split3.store(target[3], std::memory_order_relaxed);
    bridge->shadow_active_split4.store(target[4], std::memory_order_relaxed);
    bridge->shadow_orig_c0_bias.store(orig_bias[0], std::memory_order_relaxed);
    bridge->shadow_orig_c1_bias.store(orig_bias[1], std::memory_order_relaxed);
    bridge->shadow_active_c0_bias.store(target_bias[0], std::memory_order_relaxed);
    bridge->shadow_active_c1_bias.store(target_bias[1], std::memory_order_relaxed);
    bridge->shadow_orig_param_a.store(orig_bias[2], std::memory_order_relaxed);
    bridge->shadow_orig_param_b.store(orig_bias[3], std::memory_order_relaxed);
    bridge->shadow_orig_extrusion.store(orig_extrusion, std::memory_order_relaxed);
    bridge->shadow_active_extrusion.store(target_ext, std::memory_order_relaxed);
    const rex::u32 sc_calls =
        bridge->shadow_single_cascade_calls.exchange(0u, std::memory_order_relaxed);
    bridge->shadow_single_cascade_last_frame.store(sc_calls, std::memory_order_relaxed);
    const rex::u32 culled_calls =
        bridge->shadow_caster_culled_calls.exchange(0u, std::memory_order_relaxed);
    bridge->shadow_caster_culled_last_frame.store(culled_calls, std::memory_order_relaxed);
  }

  original(shadow_mgr, camera, light_dir);

  // Sync unified host scene instances (MapPieces + Objects) & exact CPU sun direction.
  acfa::SyncSceneInstancesAndSun(base, light_dir);

  // Publish exact CPU sun direction & frame counter for skybox/lens-flare alignment.
  {
    auto& sky = acfa::GetSkySunAlignState();
    const uint64_t cur_frame = sky.sun_frame.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (acfa::IsGuestSpanReadable(base, light_dir, 12u, 4u)) {
      const float sx = rex::memory::load_and_swap<rex::f32>(base + light_dir + 0u);
      const float sy = rex::memory::load_and_swap<rex::f32>(base + light_dir + 4u);
      const float sz = rex::memory::load_and_swap<rex::f32>(base + light_dir + 8u);
      const float len2 = sx * sx + sy * sy + sz * sz;
      if (std::isfinite(len2) && len2 > 1e-6f && len2 < 1e6f) {
        const float inv = 1.0f / std::sqrt(len2);
        sky.sun_dir_x.store(sx * inv, std::memory_order_relaxed);
        sky.sun_dir_y.store(sy * inv, std::memory_order_relaxed);
        sky.sun_dir_z.store(sz * inv, std::memory_order_relaxed);
      }
    }
    const uint64_t last_flare = sky.flare_frame.load(std::memory_order_relaxed);
    if (cur_frame > last_flare + 6u) {
      sky.active.store(0u, std::memory_order_relaxed);
      sky.rot_cos.store(1.0f, std::memory_order_relaxed);
      sky.rot_sin.store(0.0f, std::memory_order_relaxed);
      sky.delta_yaw_deg.store(0.0f, std::memory_order_relaxed);
    }
  }

  if (bridge && camera_readable &&
      bridge->cubemap_capture_active.load(std::memory_order_acquire) == 0u) {
    float raw_v[16]{};
    float raw_vp[16]{};
    bool all_finite = true;
    for (rex::u32 i = 0; i < 16u; ++i) {
      raw_v[i] = rex::memory::load_and_swap<rex::f32>(base + camera + 0u + i * 4u);
      raw_vp[i] = rex::memory::load_and_swap<rex::f32>(base + camera + 336u + i * 4u);
      if (!std::isfinite(raw_v[i]) || !std::isfinite(raw_vp[i]) || std::fabs(raw_v[i]) > 1e7f ||
          std::fabs(raw_vp[i]) > 1e7f) {
        all_finite = false;
        break;
      }
    }
    if (all_finite) {
      auto transpose4 = [](const float src[16], float dst[16]) {
        for (int r = 0; r < 4; ++r) {
          for (int c = 0; c < 4; ++c) {
            dst[r * 4 + c] = src[c * 4 + r];
          }
        }
      };
      auto dot3 = [](const float* a, const float* b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
      };
      auto check_pair = [&](const float vp[16], const float v[16]) -> bool {
        if (std::fabs(v[12]) >= 1e-2f || std::fabs(v[13]) >= 1e-2f || std::fabs(v[14]) >= 1e-2f ||
            std::fabs(v[15] - 1.0f) >= 1e-2f) {
          return false;
        }
        float max_pos = 0.0f;
        float max_neg = 0.0f;
        for (int k = 0; k < 4; ++k) {
          max_pos = std::max(max_pos, std::fabs(vp[12 + k] - v[8 + k]));
          max_neg = std::max(max_neg, std::fabs(vp[12 + k] + v[8 + k]));
        }
        if (max_pos >= 0.05f && max_neg >= 0.05f) {
          return false;
        }
        const float fx = dot3(&vp[0], &v[0]);
        const float fy = dot3(&vp[4], &v[4]);
        return (fx > 0.2f && fy > 0.2f);
      };

      float v_t[16]{};
      float vp_t[16]{};
      transpose4(raw_v, v_t);
      transpose4(raw_vp, vp_t);

      const float* chosen_vp = nullptr;
      const float* chosen_v = nullptr;
      if (check_pair(vp_t, v_t)) {
        chosen_vp = vp_t;
        chosen_v = v_t;
      } else if (check_pair(raw_vp, raw_v)) {
        chosen_vp = raw_vp;
        chosen_v = raw_v;
      }

      if (chosen_vp && chosen_v) {
        bridge->cpu_cam_seq.fetch_add(1u, std::memory_order_acq_rel);
        std::memcpy(bridge->cpu_cam_vp, chosen_vp, sizeof(float) * 16u);
        std::memcpy(bridge->cpu_cam_v, chosen_v, sizeof(float) * 16u);
        bridge->cpu_cam_valid.store(1u, std::memory_order_release);
        bridge->cpu_cam_seq.fetch_add(1u, std::memory_order_release);
      }
    }
  }
}

REX_DETOUR(AcfaShadowCascadeQuery, rex::u32, (rex::u32 shadow_mgr, rex::u32 cascade_idx)) {
  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
  if (bridge && cascade_idx <= 3u) {
    bridge->shadow_single_cascade_calls.fetch_add(1u, std::memory_order_relaxed);
    if (cascade_idx == 0u &&
        bridge->shadow_force_4cascade.load(std::memory_order_relaxed) != 0) {
      return original(shadow_mgr, 4u);
    }
  }
  return original(shadow_mgr, cascade_idx);
}

REX_DETOUR(AcfaShadowFrustumCull, rex::u32, (rex::u32 frustum, rex::u32 mat)) {
  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
  if (bridge &&
      (bridge->shadow_disable_caster_cull.load(std::memory_order_relaxed) != 0 ||
       bridge->cubemap_capture_active.load(std::memory_order_acquire) != 0u)) {
    return 1u;
  }
  const rex::u32 res = original(frustum, mat);
  if (bridge && res == 0u) {
    bridge->shadow_caster_culled_calls.fetch_add(1u, std::memory_order_relaxed);
  }
  return res;
}

// Main-scene & planar-reflection frustum culler (sub_821DD890(cam, xform, bbox_min, bbox_max)).
// When Material Studio multi-plane planar reflections are active, meshes outside the main camera
// frustum (behind the mech, to the sides, or further down a hallway) would normally be culled and
// vanish in the mirror. Keep any mesh within `planar_custom_cull_dist` meters of the camera alive!
REX_DETOUR(AcfaMainFrustumCull, rex::u32,
           (rex::u32 cam, rex::u32 xform, rex::u32 bbox_min, rex::u32 bbox_max)) {
  const rex::u32 res = original(cam, xform, bbox_min, bbox_max);
  if (res != 0u) {
    return res;
  }
  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
  if (!bridge || bridge->planar_custom_active_planes.load(std::memory_order_relaxed) == 0u ||
      bridge->planar_custom_static_baked.load(std::memory_order_relaxed) != 0u) {
    return 0u;
  }
  const float max_dist = bridge->planar_custom_cull_dist.load(std::memory_order_relaxed);
  if (max_dist <= 1.0f) {
    return 0u;
  }
  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  if (!frame || !frame->base || !acfa::IsGuestSpanReadable(frame->base, xform, 64u, 4u)) {
    return 0u;
  }
  const rex::u8* base = frame->base;
  float wx = rex::memory::load_and_swap<rex::f32>(base + xform + 48u);
  float wy = rex::memory::load_and_swap<rex::f32>(base + xform + 52u);
  float wz = rex::memory::load_and_swap<rex::f32>(base + xform + 56u);
  float radius = 0.0f;
  if (acfa::IsGuestSpanReadable(base, bbox_min, 12u, 4u) &&
      acfa::IsGuestSpanReadable(base, bbox_max, 12u, 4u)) {
    const float min_x = rex::memory::load_and_swap<rex::f32>(base + bbox_min + 0u);
    const float min_y = rex::memory::load_and_swap<rex::f32>(base + bbox_min + 4u);
    const float min_z = rex::memory::load_and_swap<rex::f32>(base + bbox_min + 8u);
    const float max_x = rex::memory::load_and_swap<rex::f32>(base + bbox_max + 0u);
    const float max_y = rex::memory::load_and_swap<rex::f32>(base + bbox_max + 4u);
    const float max_z = rex::memory::load_and_swap<rex::f32>(base + bbox_max + 8u);
    if (std::isfinite(min_x) && std::isfinite(max_x) && std::isfinite(min_y) &&
        std::isfinite(max_y) && std::isfinite(min_z) && std::isfinite(max_z)) {
      const float cx = 0.5f * (min_x + max_x);
      const float cy = 0.5f * (min_y + max_y);
      const float cz = 0.5f * (min_z + max_z);
      const float ex = 0.5f * (max_x - min_x);
      const float ey = 0.5f * (max_y - min_y);
      const float ez = 0.5f * (max_z - min_z);
      const float m00 = rex::memory::load_and_swap<rex::f32>(base + xform + 0u);
      const float m01 = rex::memory::load_and_swap<rex::f32>(base + xform + 4u);
      const float m02 = rex::memory::load_and_swap<rex::f32>(base + xform + 8u);
      const float m10 = rex::memory::load_and_swap<rex::f32>(base + xform + 16u);
      const float m11 = rex::memory::load_and_swap<rex::f32>(base + xform + 20u);
      const float m12 = rex::memory::load_and_swap<rex::f32>(base + xform + 24u);
      const float m20 = rex::memory::load_and_swap<rex::f32>(base + xform + 32u);
      const float m21 = rex::memory::load_and_swap<rex::f32>(base + xform + 36u);
      const float m22 = rex::memory::load_and_swap<rex::f32>(base + xform + 40u);
      wx += cx * m00 + cy * m10 + cz * m20;
      wy += cx * m01 + cy * m11 + cz * m21;
      wz += cx * m02 + cy * m12 + cz * m22;
      radius = std::sqrt(ex * ex + ey * ey + ez * ez);
    }
  }
  rex::gpu::AcfaLiveCameraSnapshot cam_snap{};
  if (!bridge->TryReadLiveCamera(cam_snap)) {
    return 0u;
  }
  const float dx = wx - cam_snap.cam_pos[0];
  const float dy = wy - cam_snap.cam_pos[1];
  const float dz = wz - cam_snap.cam_pos[2];
  const float limit = max_dist + radius;
  if (dx * dx + dy * dy + dz * dz <= limit * limit) {
    return 1u;
  }
  return 0u;
}

REX_DETOUR(AcfaShadowGlobalConstUpload, void, (rex::u32 shadow_mgr, rex::u32 mode)) {
  original(shadow_mgr, mode);

  if (mode == 0xFFFFFFFFu) {
    return;
  }

  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
  if (!frame || !frame->base || !bridge) {
    return;
  }

  rex::u8* base = frame->base;
  // Resolved per variant via [addresses] (USA: 0x82D7F560, JP: 0x82D6E8F0).
  const rex::u32 shadow_const_base = rex::ppc::AddressOf(kGlobalShadowConstBase);
  if (!acfa::IsGuestSpanReadable(base, shadow_const_base, 400u, 4u)) {
    return;
  }

  float rows[16 * 4];
  float c73[4];
  float c74[4];
  float splits[4];
  float rects[4 * 4];

  for (rex::u32 i = 0; i < 64u; ++i) {
    rows[i] = rex::memory::load_and_swap<rex::f32>(base + shadow_const_base + 16u + i * 4u);
    if (!std::isfinite(rows[i])) {
      return;
    }
  }
  for (rex::u32 i = 0; i < 4u; ++i) {
    c73[i] = rex::memory::load_and_swap<rex::f32>(base + shadow_const_base + 272u + i * 4u);
    c74[i] = rex::memory::load_and_swap<rex::f32>(base + shadow_const_base + 288u + i * 4u);
    splits[i] = rex::memory::load_and_swap<rex::f32>(base + shadow_const_base + 320u + i * 4u);
    if (!std::isfinite(c73[i]) || !std::isfinite(c74[i]) || !std::isfinite(splits[i])) {
      return;
    }
  }
  if (c74[1] <= 10.0f || splits[1] <= 1.0f || splits[2] <= splits[1]) {
    return;
  }
  for (rex::u32 i = 0; i < 16u; ++i) {
    rects[i] = rex::memory::load_and_swap<rex::f32>(base + shadow_const_base + 336u + i * 4u);
    if (!std::isfinite(rects[i])) {
      return;
    }
  }
  for (int c = 0; c < 4; ++c) {
    const float* r = &rects[c * 4];
    if (r[0] < -0.01f || r[1] < -0.01f || r[2] > 1.01f || r[3] > 1.01f ||
        (r[2] - r[0]) < 0.20f || (r[3] - r[1]) < 0.20f) {
      return;
    }
  }

  bridge->cpu_csm_seq.fetch_add(1u, std::memory_order_acq_rel);
  std::memcpy(bridge->cpu_csm_c73, c73, sizeof(c73));
  std::memcpy(bridge->cpu_csm_c74, c74, sizeof(c74));
  std::memcpy(bridge->cpu_csm_rows, rows, sizeof(rows));
  std::memcpy(bridge->cpu_csm_splits, splits, sizeof(splits));
  std::memcpy(bridge->cpu_csm_rects, rects, sizeof(rects));
  bridge->cpu_csm_valid.store(1u, std::memory_order_release);
  bridge->cpu_csm_seq.fetch_add(1u, std::memory_order_release);
}

// Wave 1B: Main Scene Predicated Tiling Elimination (1280x720 single-tile when disable_2x_msaa=true).
// sub_82640718(tiling_mgr, r4, r5) runs each frame before queueing BeginSceneTiling/EndSceneTiling
// and before sub_82640798(tiling_mgr) queries *(entry + 48). When *(entry + 48) == 0, AC:FA uses
// its built-in untiled 1x MSAA scene path (1280x720 = 1440 tiles <= 2048 EDRAM limit).
REX_DETOUR(AcfaTilingMgrUpdate, void, (rex::u32 tiling_mgr, rex::u32 arg1, rex::u32 arg2)) {
  {
    auto& lod_state = acfa::GetMeshLodState();
    lod_state.main_override_last_frame.store(
        lod_state.main_override_calls.exchange(0u, std::memory_order_relaxed),
        std::memory_order_relaxed);
    lod_state.shadow_override_last_frame.store(
        lod_state.shadow_override_calls.exchange(0u, std::memory_order_relaxed),
        std::memory_order_relaxed);
    lod_state.fallback_non_lod0_last_frame.store(
        lod_state.fallback_non_lod0_calls.exchange(0u, std::memory_order_relaxed),
        std::memory_order_relaxed);
  }
  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
  if (frame && frame->base && acfa::IsGuestSpanReadable(frame->base, tiling_mgr, 6164u, 4u)) {
    rex::u8* base = frame->base;
    const rex::i32 idx = rex::memory::load_and_swap<rex::i32>(base + tiling_mgr + 0u);
    const rex::i32 count = rex::memory::load_and_swap<rex::i32>(base + tiling_mgr + 6160u);
    if (idx >= 0 && idx < count && idx < 16) {
      // sub_82640E80 computes entry = (tiling_mgr + 16) + idx * 384.
      const rex::u32 entry = tiling_mgr + 16u + static_cast<rex::u32>(idx) * 384u;
      if (!acfa::IsGuestSpanReadable(base, entry, 52u, 4u)) {
        original(tiling_mgr, arg1, arg2);
        return;
      }
      static rex::i32 orig_tiling_enabled[16] = {-1, -1, -1, -1, -1, -1, -1, -1,
                                                 -1, -1, -1, -1, -1, -1, -1, -1};
      const rex::u32 cur_flag = rex::memory::load_and_swap<rex::u32>(base + entry + 48u);
      if (orig_tiling_enabled[idx] < 0 || cur_flag != 0u) {
        orig_tiling_enabled[idx] = static_cast<rex::i32>(cur_flag);
      }
      const bool want_untiled =
          bridge && (bridge->xenos_disable_2x_msaa.load(std::memory_order_relaxed) != 0u) &&
          (bridge->single_tile_enabled.load(std::memory_order_relaxed) != 0u);
      if (want_untiled) {
        if (cur_flag != 0u) {
          rex::memory::store_and_swap<rex::u32>(base + entry + 48u, 0u);
        }
        bridge->single_tile_hook_active.store(1u, std::memory_order_relaxed);
      } else {
        if (orig_tiling_enabled[idx] > 0 && cur_flag == 0u) {
          rex::memory::store_and_swap<rex::u32>(
              base + entry + 48u, static_cast<rex::u32>(orig_tiling_enabled[idx]));
        }
        if (bridge) {
          bridge->single_tile_hook_active.store(0u, std::memory_order_relaxed);
        }
      }
    }
  }
  original(tiling_mgr, arg1, arg2);
}

// Telemetry-only detour on XDK D3DDevice::BeginTiling (sub_82750D08) to verify remaining tiled passes.
REX_DETOUR(AcfaD3DBeginTiling, void, (PPCContext& ctx)) {
  if (rex::gpu::AcfaFoundationBridge* bridge = GetBridge()) {
    bridge->perf_begin_tiling_calls.fetch_add(1u, std::memory_order_relaxed);
    const rex::u32 num_rects = ctx.r5.u32;
    const rex::u32 p_rects = ctx.r6.u32;
    bridge->perf_begin_tiling_last_rects.store(num_rects, std::memory_order_relaxed);
    rex::ppc::detail::DetourFrame* frame = ctx.detour_frame;
    if (num_rects > 0u && frame && frame->base &&
        acfa::IsGuestSpanReadable(frame->base, p_rects, 16u, 4u)) {
      rex::u8* base = frame->base;
      const rex::i32 x1 = rex::memory::load_and_swap<rex::i32>(base + p_rects + 0u);
      const rex::i32 y1 = rex::memory::load_and_swap<rex::i32>(base + p_rects + 4u);
      const rex::i32 x2 = rex::memory::load_and_swap<rex::i32>(base + p_rects + 8u);
      const rex::i32 y2 = rex::memory::load_and_swap<rex::i32>(base + p_rects + 12u);
      if (x2 > x1 && y2 > y1) {
        bridge->perf_begin_tiling_last_w.store(static_cast<rex::u32>(x2 - x1),
                                               std::memory_order_relaxed);
        bridge->perf_begin_tiling_last_h.store(static_cast<rex::u32>(y2 - y1),
                                               std::memory_order_relaxed);
      }
    }
  }
  original(ctx);
}

// Planar Water Reflection Resolution Upgrade:
// sub_822020D0 (4-slot ocean/water reflection ring pool, fmt=57, msaa=2) and sub_821FA690
// (per-plane HDR planar reflection, fmt=93, msaa=2) call sub_82710220(obj, w, h, fmt, msaa=2, 0)
// with w=512, h=288. Upgrading guest size -> 640x360 ensures EVERY ocean/water planar reflection
// runs at exact half internal rendering resolution at every host scale (960x540 @ 1080p,
// 1280x720 @ 1440p, 1920x1080 @ 4K) while staying well inside the 2048-tile EDRAM budget (720 tiles).
REX_DETOUR(AcfaCreateRenderTarget, void, (PPCContext& ctx)) {
  const bool is_planar_rt =
      (ctx.r6.u32 == 93u || ctx.r6.u32 == 57u) && ctx.r7.u32 == 2u &&
      ctx.r4.u32 >= 128u && ctx.r4.u32 <= 512u && ctx.r5.u32 >= 72u && ctx.r5.u32 <= 288u;
  if (is_planar_rt) {
    rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
    const bool half_res =
        !bridge || (bridge->planar_reflection_half_res.load(std::memory_order_relaxed) != 0u);
    if (half_res) {
      ctx.r4.u64 = 640u;
      ctx.r5.u64 = 360u;
    }
    // When MSAA is disabled in the launcher (disable_2x_msaa=true), downgrade the planar water
    // reflection RT pair (color + paired depth) from 4x MSAA (r7=2) -> 1x MSAA (r7=0) so the
    // 227-307 reflection draws don't shade 4x samples, Resolve #1 hits HostBypass (instead of
    // FB(src_msaa)), and planar depth (184..367) stays disjoint from main-scene depth (720..1439).
    // Query REX_SETTINGS() as fallback so boot-time RT pool creation on the PPC thread cannot
    // race ahead of D3D12RenderTargetCache::Initialize() publishing xenos_disable_2x_msaa.
    bool disable_msaa =
        (bridge && bridge->xenos_disable_2x_msaa.load(std::memory_order_relaxed) != 0u);
    if (!disable_msaa) {
      if (auto s = REX_SETTINGS().Find("gpu.xenos.disable_2x_msaa"); s && *s) {
        const std::string txt = (*s)->GetText();
        disable_msaa = (txt == "true" || txt == "1");
      }
    }
    if (disable_msaa) {
      ctx.r7.u64 = 0u;
    }
    if (bridge) {
      bridge->planar_reflection_active_w.store(ctx.r4.u32, std::memory_order_relaxed);
      bridge->planar_reflection_active_h.store(ctx.r5.u32, std::memory_order_relaxed);
    }
  }
  original(ctx);
}

namespace {

// Resolves the lowest existing non-null LOD (0..3) drawable pointer in a model
// instance's [state=0..2][lod=0..4][slot=0..3] table (matching sub_8254E1E0 and
// sub_8254EF80: byte offset = ((state * 5 + lod + 3) * 4 + slot) * 4).
// Returns false only if inputs are out of range so the caller can defer to original().
bool ResolveHighestDetailDrawable(const rex::u8* base, rex::u32 model_inst, rex::u32 state,
                                  rex::u32 slot, acfa::MeshLodState& lod_state,
                                  rex::u32& out_lod, rex::u32& out_drawable) {
  if (!acfa::IsGuestSpanReadable(base, model_inst, 292u, 4u) || slot >= 4u) {
    return false;
  }
  if (state == 4u) {
    state = rex::memory::load_and_swap<rex::u32>(base + model_inst + 288u);
  }
  if (state >= 3u) {
    return false;
  }
  for (rex::u32 lod = 0u; lod < 4u; ++lod) {
    const rex::u32 offset = ((state * 5u + lod + 3u) * 4u + slot) * 4u;
    const rex::u32 drawable = rex::memory::load_and_swap<rex::u32>(base + model_inst + offset);
    if (drawable != 0u) {
      if (lod > 0u) {
        lod_state.fallback_non_lod0_calls.fetch_add(1u, std::memory_order_relaxed);
      }
      out_lod = lod;
      out_drawable = drawable;
      return true;
    }
  }
  out_lod = 0u;
  out_drawable = 0u;
  return true;
}

}  // namespace

// Mesh LOD & Pop-In Override (Mode A: slots 0/1 main+reflection, Mode C: slot 3 shadow).
// Uses REX_HOOK_RAW (not REX_DETOUR) for three reasons:
// 1. REX_DETOUR asserts frame.ran_original in Debug builds when returning early without calling
//    original(); REX_HOOK_RAW cleanly forwards to __imp__sub_* only when disabled/fallback.
// 2. Callers sub_8254F5D0/sub_8254F460 rely on sub_8254EDF8 preserving r4/r6, and sub_8254F148
//    relies on sub_8254EF80 preserving r4/r7; updating only ctx.r3.u64 preserves all registers.
// 3. Avoids per-model RunDetour/DetourScope overhead on the hot visibility loop.
REX_EXTERN(__imp__AcfaSelectMeshLodIndex);
REX_HOOK_RAW(AcfaSelectMeshLodIndex) {
  const rex::u32 slot = ctx.r6.u32;
  auto& lod_state = acfa::GetMeshLodState();
  const bool is_shadow = (slot == 3u);
  const bool is_main_or_refl = (slot == 0u || slot == 1u);
  const bool enabled =
      (is_shadow && lod_state.disable_shadow_lod.load(std::memory_order_relaxed) != 0u) ||
      (is_main_or_refl && lod_state.disable_mesh_lod.load(std::memory_order_relaxed) != 0u);
  if (!enabled) {
    __imp__AcfaSelectMeshLodIndex(ctx, base);
    return;
  }

  rex::u32 best_lod = 0u;
  rex::u32 best_drawable = 0u;
  if (!ResolveHighestDetailDrawable(base, ctx.r3.u32, 4u, slot, lod_state, best_lod,
                                    best_drawable)) {
    __imp__AcfaSelectMeshLodIndex(ctx, base);
    return;
  }

  if (is_shadow) {
    lod_state.shadow_override_calls.fetch_add(1u, std::memory_order_relaxed);
  } else {
    lod_state.main_override_calls.fetch_add(1u, std::memory_order_relaxed);
  }
  ctx.r3.u64 = best_lod;
}

REX_EXTERN(__imp__AcfaSelectMeshLodDrawable);
REX_HOOK_RAW(AcfaSelectMeshLodDrawable) {
  const rex::u32 slot = ctx.r6.u32;
  auto& lod_state = acfa::GetMeshLodState();
  const bool is_shadow = (slot == 3u);
  const bool is_main_or_refl = (slot == 0u || slot == 1u);
  const bool enabled =
      (is_shadow && lod_state.disable_shadow_lod.load(std::memory_order_relaxed) != 0u) ||
      (is_main_or_refl && lod_state.disable_mesh_lod.load(std::memory_order_relaxed) != 0u);
  if (!enabled) {
    __imp__AcfaSelectMeshLodDrawable(ctx, base);
    return;
  }

  rex::u32 best_lod = 0u;
  rex::u32 best_drawable = 0u;
  if (!ResolveHighestDetailDrawable(base, ctx.r3.u32, ctx.r7.u32, slot, lod_state, best_lod,
                                    best_drawable)) {
    __imp__AcfaSelectMeshLodDrawable(ctx, base);
    return;
  }

  if (is_shadow) {
    lod_state.shadow_override_calls.fetch_add(1u, std::memory_order_relaxed);
  } else {
    lod_state.main_override_calls.fetch_add(1u, std::memory_order_relaxed);
  }
  ctx.r3.u64 = best_drawable;
}

// ============================================================================
// All-FLVER Map & Object Shadow Casting (Gate 1 MSB + Gate 2 FLVER0 -> SMD4)
// ============================================================================
namespace {

std::shared_mutex g_promoted_draw_infos_mtx;
std::unordered_set<rex::u32> g_promoted_draw_infos;
std::unordered_set<rex::u32> g_promoted_refl_draw_infos;

struct PendingSynthSmd {
  acfa::Smd4SynthResult synth;
};

thread_local int t_model_load_depth = 0;
thread_local std::unordered_map<rex::u32, PendingSynthSmd> t_pending_smds;

struct ModelLoadScope {
  ModelLoadScope() noexcept { ++t_model_load_depth; }
  ~ModelLoadScope() noexcept {
    if (--t_model_load_depth <= 0) {
      t_model_load_depth = 0;
      t_pending_smds.clear();
    }
  }
};

// Inspects an existing slot-3 SMD4 resource's trueFaceCount (+0x38 in SMD4 header)
// for optional sparse-retail replacement (e.g., m060 stripped 152-tri hallway shadows).
bool TryReadRetailSmd4TriCount(const rex::u8* base, rex::u32 slot3_res,
                               uint32_t& out_tris) noexcept {
  if (!acfa::IsGuestSpanReadable(base, slot3_res, 60u, 4u)) {
    return false;
  }
  // smd_obj + 16 is inner SMD4 object; +40 is pointer to 96B SMD4 header ("SMD4").
  const rex::u32 hdr_ptr = rex::memory::load_and_swap<rex::u32>(base + slot3_res + 16u + 40u);
  if (!acfa::IsGuestSpanReadable(base, hdr_ptr, 0x3Cu, 4u)) {
    return false;
  }
  if (std::memcmp(base + hdr_ptr, "SMD4", 4) != 0) {
    return false;
  }
  out_tris = rex::memory::load_and_swap<rex::u32>(base + hdr_ptr + 0x38u);
  return true;
}

}  // namespace

// Gate 1: MSB PARTS_PARAM_ST unpacker -> draw_info + 6 (u16 flags).
// Bit 3 (0x0008) = IsReflectSrc (pass_type == 2 planar water reflection),
// Bit 4 (0x0010) = vis1 (visible in main pass),
// Bit 5 (0x0020) = IsShadowDest, Bit 6 (0x0040) = IsShadowSrc,
// Bit 13 (0x2000) = IsReflectiveSurface (water plane itself),
// Bits 14..15 (0xC000) = backdrop/skybox.
REX_DETOUR(AcfaMsbUnpackDrawInfo, void, (rex::u32 draw_info, rex::u32 msb_part)) {
  original(draw_info, msb_part);

  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  if (!frame || !frame->base || !acfa::IsGuestSpanReadable(frame->base, draw_info, 8u, 2u)) {
    return;
  }
  rex::u8* base = frame->base;
  auto& ms = acfa::GetMapShadowState();
  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();

  const rex::u8 part_type = base[draw_info + 0u];
  rex::u16 flags = rex::memory::load_and_swap<rex::u16>(base + draw_info + 6u);
  bool flags_dirty = false;

  const bool is_map_piece = (part_type == 0u);
  const bool is_object = (part_type == 1u);

  // Planar Reflection Promotion — Gate 1 (independent of shadow promotion):
  // Promote EVERY visible non-water scene part (vis1 && !IsReflectiveSurface) — including
  // MapPieces (part_type == 0), Buildings/Objects (part_type == 1, e.g. all 724 Line Ark
  // structures on m010, 484 objects on m040 B7, 178 objects on m070 Big Box), and
  // Enemies/Ships/Arms Forts (part_type == 2) — into AC:FA's planar water reflection pass
  // (pass_type == 2 -> flags & 0x0008). Gate 2 (sub_8254F5D0) provides the matching
  // slot-1 -> slot-0 FLVER0 fallback when no dedicated *_r.flv reflection mesh exists.
  const bool refl_part_type = (part_type == 0u || part_type == 1u || part_type == 2u);
  const bool refl_eligible =
      refl_part_type && ((flags & 0x0010u) != 0u) && ((flags & 0x2000u) == 0u);
  const bool already_refl_src = ((flags & 0x0008u) != 0u);
  if (refl_eligible && !already_refl_src) {
    flags |= 0x0008u;
    flags_dirty = true;
    {
      std::unique_lock<std::shared_mutex> lk(g_promoted_draw_infos_mtx);
      g_promoted_refl_draw_infos.insert(draw_info);
    }
    if (bridge) {
      bridge->planar_promoted_map_parts.fetch_add(1u, std::memory_order_relaxed);
    }
  } else {
    std::unique_lock<std::shared_mutex> lk(g_promoted_draw_infos_mtx);
    g_promoted_refl_draw_infos.erase(draw_info);
  }

  // Shadow Caster Promotion (never promote invisible parts or skyboxes/backdrops 0xC000).
  const bool want_type =
      is_map_piece || (is_object && ms.enable_object_shadows.load(std::memory_order_relaxed) != 0u);
  const bool eligible = want_type && ((flags & 0x0010u) != 0u) && ((flags & 0xC000u) == 0u);
  const bool already_caster = ((flags & 0x0040u) != 0u);

  if (!eligible || already_caster) {
    // Clear stale tracking if this guest address was recycled across missions.
    std::unique_lock<std::shared_mutex> lk(g_promoted_draw_infos_mtx);
    g_promoted_draw_infos.erase(draw_info);
  } else if (ms.enable_all_map_shadows.load(std::memory_order_relaxed) != 0u) {
    // Always promote at load time when enabled (or keep tracked so live A/B toggle in
    // sub_8229CD10 can flip promoted casters ON/OFF in real time without mission reload).
    const auto host_shadow_active =
        bridge && (bridge->shadow_backend_mode.load(std::memory_order_relaxed) == 1u ||
                   (bridge->shadow_backend_mode.load(std::memory_order_relaxed) == 2u &&
                    bridge->dxr_supported.load(std::memory_order_relaxed) != 0u));
    const bool want_promote_recv =
        ms.promote_shadow_receiver.load(std::memory_order_relaxed) != 0u || host_shadow_active;
    flags |= 0x0040u;
    if (want_promote_recv) {
      flags |= 0x0020u;
    }
    flags_dirty = true;

    if (is_map_piece) {
      ms.promoted_map_parts.fetch_add(1u, std::memory_order_relaxed);
    } else {
      ms.promoted_obj_parts.fetch_add(1u, std::memory_order_relaxed);
    }
    std::unique_lock<std::shared_mutex> lk(g_promoted_draw_infos_mtx);
    g_promoted_draw_infos.insert(draw_info);
  }

  if (flags_dirty) {
    rex::memory::store_and_swap<rex::u16>(base + draw_info + 6u, flags);
  }
}

// Real heap scene object registration for Unified Mesh Cache (DXR 1.1 / Phase 2 VSM).
// sub_8229DBB8(obj, model_inst) binds obj+260 = model_inst at spawn time (for ALL objects,
// including 10+ km off-screen MapPieces/Objects); sub_8229DC30(obj) destroys it on unload.
REX_DETOUR(AcfaSceneObjBindModel, void, (rex::u32 obj, rex::u32 model_inst)) {
  original(obj, model_inst);
  if (obj >= 0x10000u && obj <= 0xFFFFFE00u && model_inst >= 0x10000u) {
    acfa::RegisterSceneObjectByPtr(obj);
  }
}

REX_DETOUR(AcfaSceneObjDestroy, void, (rex::u32 obj)) {
  if (obj >= 0x10000u && obj <= 0xFFFFFE00u) {
    acfa::UnregisterSceneObjectForShadows(obj);
  }
  original(obj);
}

// Per-submesh visibility mutation hook (destructible parts / partial breaks):
// sub_8254E9E0 toggles visibility bits in model_inst+28 and updates model_inst+403..408 via
// sub_8254E328. When bits change on a live scene object during gameplay, notify AcfaMeshCache so
// partially-broken Objects hand off from the intact static CPU BLAS (Track A) to live GPU draws
// (Track B) without stale ghost RT shadows or RTAO.
REX_DETOUR(AcfaModelInstSetSubmeshVis, rex::u32,
           (rex::u32 model_inst, rex::u32 state, rex::u32 arg2, rex::u32 val0, rex::u32 val1)) {
  const rex::u32 changed = original(model_inst, state, arg2, val0, val1);
  if (changed > 0u && model_inst >= 0x10000u && model_inst <= 0xFFFFFE00u) {
    acfa::NotifyModelInstSubmeshVisibilityChanged(model_inst);
  }
  return changed;
}

// Live A/B toggle for Gate 1 promoted shadow casters (pass_type == 3) and promoted
// planar reflection MapPieces (pass_type == 2):
// When both are enabled (default), tail-calls original with ~1ns overhead.
REX_EXTERN(__imp__AcfaSceneObjCheckPassVis);
REX_HOOK_RAW(AcfaSceneObjCheckPassVis) {
  auto& ms = acfa::GetMapShadowState();
  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
  const bool allow_promoted_shadows =
      ms.enable_all_map_shadows.load(std::memory_order_relaxed) != 0u;
  const bool allow_promoted_planar =
      !bridge || (bridge->planar_reflect_all_mappieces.load(std::memory_order_relaxed) != 0u);
  if (allow_promoted_shadows && allow_promoted_planar) {
    __imp__AcfaSceneObjCheckPassVis(ctx, base);
    return;
  }

  const rex::u32 obj = ctx.r3.u32;
  const rex::u32 render_ctx = ctx.r4.u32;
  __imp__AcfaSceneObjCheckPassVis(ctx, base);
  if (ctx.r3.u32 == 0u || !acfa::IsGuestSpanReadable(base, obj, 328u, 4u) ||
      !acfa::IsGuestSpanReadable(base, render_ctx, 4u, 4u)) {
    return;
  }

  const rex::u32 draw_info = obj + 320u;
  bool suppress_shadow = false;
  bool suppress_planar = false;
  {
    std::shared_lock<std::shared_mutex> lk(g_promoted_draw_infos_mtx);
    if (!allow_promoted_shadows) {
      suppress_shadow = (g_promoted_draw_infos.find(draw_info) != g_promoted_draw_infos.end());
    }
    if (!allow_promoted_planar) {
      suppress_planar =
          (g_promoted_refl_draw_infos.find(draw_info) != g_promoted_refl_draw_infos.end());
    }
  }
  if (!suppress_shadow && !suppress_planar) {
    return;
  }

  const rex::u32 pass_info = rex::ppc::Call<rex::u32>(ctx, base, AcfaGetRenderPassInfo, render_ctx);
  if (acfa::IsGuestSpanReadable(base, pass_info, 16u, 4u)) {
    const rex::u32 pass_type = rex::memory::load_and_swap<rex::u32>(base + pass_info + 12u);
    if ((suppress_shadow && pass_type == 3u) || (suppress_planar && pass_type == 2u)) {
      ctx.r3.u64 = 0u;
    }
  }
}

// Planar Reflection Promotion — Gate 2 (slot 1 -> slot 0 FLVER0 visibility fallback):
// Retail sub_8254F5D0 (model_inst->vtable[1]) checks model_inst[state][lod][slot=1] directly
// via sub_8254E1E0 during pass_type == 2 and returns 0 (invisible) whenever no dedicated
// *_r.flv reflection mesh exists — culling ~99% of MapPieces, Buildings, and Objects before
// sub_8254F1F0/sub_8254F148 ever run. When pass_type == 2 fails solely because slot 1 is NULL,
// temporarily run AC:FA's own pass_type == 1 path (loc_8254F774) against the mirrored reflection
// camera frustum in render_ctx+1024 to select slot 0 and cache (+388 drawable, +392 lod, +396 slot=0).
REX_EXTERN(__imp__AcfaModelInstCheckVis);
REX_HOOK_RAW(AcfaModelInstCheckVis) {
  const rex::u32 model_inst = ctx.r3.u32;
  const rex::u32 render_ctx = ctx.r4.u32;
  const rex::u32 xform = ctx.r5.u32;

  __imp__AcfaModelInstCheckVis(ctx, base);
  if (ctx.r3.u32 != 0u || !acfa::IsGuestSpanReadable(base, model_inst, 292u, 4u) ||
      !acfa::IsGuestSpanReadable(base, render_ctx, 4u, 4u)) {
    return;
  }

  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
  if (bridge && bridge->planar_reflect_all_mappieces.load(std::memory_order_relaxed) == 0u) {
    return;
  }

  const rex::u32 pass_info = rex::ppc::Call<rex::u32>(ctx, base, AcfaGetRenderPassInfo, render_ctx);
  if (!acfa::IsGuestSpanReadable(base, pass_info, 16u, 4u)) {
    ctx.r3.u64 = 0u;
    return;
  }
  const rex::u32 pass_type = rex::memory::load_and_swap<rex::u32>(base + pass_info + 12u);
  if (pass_type != 2u) {
    ctx.r3.u64 = 0u;
    return;
  }

  // Only fall back to slot 0 if slot 1 is genuinely absent for the model's current state;
  // if slot 1 exists, retail sub_8254F5D0 already rejected it via mirrored frustum culling.
  const rex::u32 cur_state = rex::memory::load_and_swap<rex::u32>(base + model_inst + 288u);
  if (cur_state < 3u) {
    for (rex::u32 lod = 0u; lod < 4u; ++lod) {
      const rex::u32 off1 = ((cur_state * 5u + lod + 3u) * 4u + 1u) * 4u;
      if (rex::memory::load_and_swap<rex::u32>(base + model_inst + off1) != 0u) {
        ctx.r3.u64 = 0u;
        return;
      }
    }
  }

  rex::memory::store_and_swap<rex::u32>(base + pass_info + 12u, 1u);
  ctx.r3.u64 = model_inst;
  ctx.r4.u64 = render_ctx;
  ctx.r5.u64 = xform;
  __imp__AcfaModelInstCheckVis(ctx, base);
  rex::memory::store_and_swap<rex::u32>(base + pass_info + 12u, 2u);
}

// Gate 2A: Capture raw FLVER0 bytes inside sub_825327F8 before the BND/loose loader
// frees them via sub_821D0608, synthesize single-sided SMD4, and key by slot0_res.
namespace {
bool ShouldSynthesizeGuestSmd4() noexcept {
  auto& ms = acfa::GetMapShadowState();
  if (ms.enable_all_map_shadows.load(std::memory_order_relaxed) == 0u) {
    return false;
  }
  // When DXR 1.1 RT Shadows or VSM is active and bypassing the guest 4-cascade CSM pass,
  // slot-3 guest SMD4 meshes are never drawn (RT/VSM consumes the host FLVER0 mesh cache
  // directly). Skipping unused guest SMD4 synthesis saves hundreds of guest heap0/heap2
  // allocations per mission, speeds up loading, and prevents DLBiHeap churn / teardown
  // crashes on giant Arms Fort missions (m410, m360).
  if (const rex::gpu::AcfaFoundationBridge* bridge = GetBridge()) {
    const rex::u32 sbm = bridge->shadow_backend_mode.load(std::memory_order_relaxed);
    const bool host_shadow_active =
        (sbm == 1u) || (sbm == 2u && bridge->dxr_supported.load(std::memory_order_relaxed) != 0u);
    if (host_shadow_active &&
        bridge->rt_shadow_bypass_guest_csm.load(std::memory_order_relaxed) != 0u) {
      return false;
    }
  }
  return true;
}
}  // namespace

REX_DETOUR(AcfaLoadFlver0Resource, rex::u32, (rex::u32 raw_flv_ptr, rex::u32 arg1, rex::u32 arg2)) {
  PendingSynthSmd pending{};
  bool have_pending = false;
  acfa::HostMeshExtractResult host_mesh{};
  bool have_host_mesh = false;

  auto& ms = acfa::GetMapShadowState();
  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  if (frame && frame->base && acfa::IsGuestSpanReadable(frame->base, raw_flv_ptr, 0x80u, 4u)) {
    const rex::u8* flv = frame->base + raw_flv_ptr;
    if (std::memcmp(flv, "FLVER\0", 6) == 0 && flv[6] == 'B') {
      const rex::u32 data_off = rex::memory::load_and_swap<rex::u32>(flv + 0x0Cu);
      const rex::u32 data_sz = rex::memory::load_and_swap<rex::u32>(flv + 0x10u);
      const uint64_t total_sz = static_cast<uint64_t>(data_off) + static_cast<uint64_t>(data_sz);
      if (data_off >= 0x80u && data_sz > 0u && total_sz <= (64ull * 1024ull * 1024ull) &&
          acfa::IsGuestSpanReadable(frame->base, raw_flv_ptr, static_cast<uint32_t>(total_sz), 4u)) {
        // Always extract lightweight backend-agnostic geometry into the Unified Host Mesh Cache
        // so DXR 1.1 RT Shadows, RTAO, RTGI, RTR, and VSM work with zero guest heap overhead.
        have_host_mesh = acfa::ExtractHostMeshFromFlver0(flv, static_cast<size_t>(total_sz),
                                                         host_mesh);
        if (t_model_load_depth > 0 && ShouldSynthesizeGuestSmd4()) {
          acfa::Smd4SynthOptions opts{};
          opts.filter_translucent_mtd = true;
          opts.allow_multibone_rigid = true;
          if (acfa::SynthesizeSmd4FromFlver0(flv, static_cast<size_t>(total_sz), opts,
                                             pending.synth)) {
            have_pending = true;
          } else {
            ms.skipped_translucent_meshes.fetch_add(pending.synth.skipped_translucent,
                                                    std::memory_order_relaxed);
            ms.skipped_skinned_meshes.fetch_add(pending.synth.skipped_skinned,
                                                std::memory_order_relaxed);
          }
        }
      }
    }
  }

  const rex::u32 slot0_res = original(raw_flv_ptr, arg1, arg2);
  if (have_host_mesh && slot0_res != 0u) {
    acfa::SubmitHostMeshToRenderer(slot0_res, host_mesh);
  }
  if (have_pending && slot0_res != 0u) {
    t_pending_smds[slot0_res] = std::move(pending);
  }
  return slot0_res;
}

// Gate 2B: Populate missing (or optionally sparse retail) slot 3 SMD4 shadow drawables
// on every loaded model resource right after sub_825529B0 finishes loading its MLB files.
REX_DETOUR(AcfaLoadModelResource, rex::u32, (rex::u32 model_res, rex::u32 loader_ctx)) {
  ModelLoadScope scope{};
  const rex::u32 ret = original(model_res, loader_ctx);

  auto& ms = acfa::GetMapShadowState();
  if (ret == 0u || model_res < 0x10000u || model_res > 0xFFFFFE00u || t_pending_smds.empty() ||
      !ShouldSynthesizeGuestSmd4()) {
    return ret;
  }

  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  if (!frame || !frame->base || !acfa::IsGuestSpanReadable(frame->base, model_res, 0x100u, 4u)) {
    return ret;
  }
  rex::u8* base = frame->base;
  const bool replace_sparse = ms.replace_sparse_retail_smd.load(std::memory_order_relaxed) != 0u;

  // Pre-count references to each distinct slot3_res across all unique lod_ptrs so sparse
  // replacement NEVER frees a slot3_res shared by another lod_ptr (preventing DLBiHeap
  // double-free corruption during load or mission teardown).
  std::unordered_set<rex::u32> unique_lod_ptrs;
  std::unordered_map<rex::u32, uint32_t> slot3_refcount;
  for (rex::u32 state = 0u; state < 3u; ++state) {
    const rex::u32 state_table =
        rex::memory::load_and_swap<rex::u32>(base + model_res + (state + 8u) * 4u);
    if (!acfa::IsGuestSpanReadable(base, state_table, 20u, 4u)) {
      continue;
    }
    for (rex::u32 lod = 0u; lod < 5u; ++lod) {
      const rex::u32 lod_ptr = rex::memory::load_and_swap<rex::u32>(base + state_table + lod * 4u);
      if (!acfa::IsGuestSpanReadable(base, lod_ptr, 16u, 4u)) {
        continue;
      }
      if (unique_lod_ptrs.insert(lod_ptr).second) {
        const rex::u32 s3 = rex::memory::load_and_swap<rex::u32>(base + lod_ptr + 12u);
        if (s3 != 0u) {
          ++slot3_refcount[s3];
        }
      }
    }
  }

  std::unordered_set<rex::u32> visited_lod_ptrs;
  bool injected_this_model = false;
  bool injected_multibone = false;

  for (rex::u32 state = 0u; state < 3u; ++state) {
    const rex::u32 state_table =
        rex::memory::load_and_swap<rex::u32>(base + model_res + (state + 8u) * 4u);
    if (!acfa::IsGuestSpanReadable(base, state_table, 20u, 4u)) {
      continue;
    }
    for (rex::u32 lod = 0u; lod < 5u; ++lod) {
      const rex::u32 lod_ptr = rex::memory::load_and_swap<rex::u32>(base + state_table + lod * 4u);
      if (!acfa::IsGuestSpanReadable(base, lod_ptr, 16u, 4u) ||
          !visited_lod_ptrs.insert(lod_ptr).second) {
        continue;
      }
      const rex::u32 slot0_res = rex::memory::load_and_swap<rex::u32>(base + lod_ptr + 0u);
      const rex::u32 slot3_res = rex::memory::load_and_swap<rex::u32>(base + lod_ptr + 12u);
      if (slot0_res == 0u) {
        continue;
      }

      auto it = t_pending_smds.find(slot0_res);
      if (it == t_pending_smds.end()) {
        continue;
      }
      const auto& synth = it->second.synth;

      bool is_sparse_replacement = false;
      if (slot3_res != 0u) {
        if (!replace_sparse || slot3_refcount[slot3_res] > 1u) {
          continue;
        }
        uint32_t retail_tris = 0u;
        if (!TryReadRetailSmd4TriCount(base, slot3_res, retail_tris)) {
          continue;
        }
        // Only replace retail *_s.smd when it has < 85% of the FLVER0's opaque triangles.
        if (synth.opaque_tri_count < 32u ||
            static_cast<uint64_t>(retail_tris) * 100ull >=
                static_cast<uint64_t>(synth.opaque_tri_count) * 85ull) {
          continue;
        }
        is_sparse_replacement = true;
      }

      // Allocate 128-byte SMD4 resource wrapper + temporary guest buffer on heap 0.
      const rex::u32 heap0 = rex::ppc::HostToGuestCall<rex::u32>(&AcfaGetGuestHeap, 0u);
      if (heap0 == 0u) {
        REXSYS_WARN("AcfaMapShadows: heap0 null");
        ms.synth_failures.fetch_add(1u, std::memory_order_relaxed);
        continue;
      }
      const rex::u32 smd_raw =
          rex::ppc::HostToGuestCall<rex::u32>(&AcfaHeapAlloc, heap0, 128u, 0u, 0u);
      if (smd_raw == 0u) {
        REXSYS_WARN("AcfaMapShadows: heap0 OOM allocating 128B smd_obj");
        ms.synth_failures.fetch_add(1u, std::memory_order_relaxed);
        continue;
      }
      const rex::u32 smd_obj = rex::ppc::HostToGuestCall<rex::u32>(&AcfaSmd4WrapperCtor, smd_raw);
      if (smd_obj == 0u) {
        rex::ppc::HostToGuestCall<void>(&AcfaHeapFree, smd_raw);
        ms.synth_failures.fetch_add(1u, std::memory_order_relaxed);
        continue;
      }

      const rex::u32 smd_size = static_cast<rex::u32>(synth.smd_bytes.size());
      const rex::u32 smd_buf =
          rex::ppc::HostToGuestCall<rex::u32>(&AcfaHeapAllocAligned, heap0, smd_size, 16u, 0u, 0u);
      if (smd_buf == 0u || !acfa::IsGuestSpanReadable(base, smd_buf, smd_size, 1u)) {
        REXSYS_WARN("AcfaMapShadows: heap0 OOM/invalid smd_buf=0x{:08X} ({}B)", smd_buf, smd_size);
        if (smd_buf != 0u) {
          rex::ppc::HostToGuestCall<void>(&AcfaHeapFree, smd_buf);
        }
        rex::ppc::HostToGuestCall<void>(&AcfaSmd4WrapperDtor, smd_obj, 1u);
        ms.synth_failures.fetch_add(1u, std::memory_order_relaxed);
        continue;
      }

      std::memcpy(base + smd_buf, synth.smd_bytes.data(), smd_size);
      const rex::u32 parse_ok =
          rex::ppc::HostToGuestCall<rex::u32>(&AcfaSmd4Parse, smd_obj + 16u, smd_buf, 0u, 0u);
      rex::ppc::HostToGuestCall<void>(&AcfaHeapFree, smd_buf);

      if ((parse_ok & 0xFFu) == 0u) {
        REXSYS_WARN("AcfaMapShadows: AcfaSmd4Parse failed ({}B, {} meshes, {} bones)", smd_size,
                    synth.mesh_count, synth.bone_count);
        rex::ppc::HostToGuestCall<void>(&AcfaSmd4WrapperDtor, smd_obj, 1u);
        ms.synth_failures.fetch_add(1u, std::memory_order_relaxed);
        continue;
      }

      rex::ppc::HostToGuestCall<void>(&AcfaSmd4Finalize, smd_obj);
      // AcfaLodAttachSlotResource safely destroys any existing non-shared slot 3 before attaching
      // smd_obj and copying the 8-byte mlb_entry from slot0_res + 4 (44B wrapper).
      rex::ppc::HostToGuestCall<void>(&AcfaLodAttachSlotResource, lod_ptr, 3u, smd_obj,
                                      slot0_res + 4u);

      // Copy slot 0 LOD distance -> slot 3 LOD distance on state 0 (matches sub_825529B0).
      if (state == 0u && lod < 4u) {
        const rex::u32 slot0_dist_off = (lod * 4u + 11u) * 4u;
        const rex::u32 slot3_dist_off = (lod * 4u + 14u) * 4u;
        const rex::f32 slot0_dist =
            rex::memory::load_and_swap<rex::f32>(base + model_res + slot0_dist_off);
        rex::memory::store_and_swap<rex::f32>(base + model_res + slot3_dist_off, slot0_dist);
      }

      injected_this_model = true;
      if (synth.is_multibone) {
        injected_multibone = true;
      }
      ms.synth_lods.fetch_add(1u, std::memory_order_relaxed);
      ms.synth_meshes.fetch_add(synth.mesh_count, std::memory_order_relaxed);
      ms.skipped_translucent_meshes.fetch_add(synth.skipped_translucent, std::memory_order_relaxed);
      ms.skipped_skinned_meshes.fetch_add(synth.skipped_skinned, std::memory_order_relaxed);
      if (is_sparse_replacement) {
        ms.replaced_sparse_smds.fetch_add(1u, std::memory_order_relaxed);
      }
    }
  }

  if (injected_this_model) {
    const uint32_t total_m = ms.synth_models.fetch_add(1u, std::memory_order_relaxed) + 1u;
    if (injected_multibone) {
      ms.synth_multibone_models.fetch_add(1u, std::memory_order_relaxed);
    }
    if (total_m <= 5u || (total_m % 25u) == 0u) {
      REXSYS_INFO(
          "AcfaMapShadows: models={} lods={} meshes={} multibone={} sparse_rep={} fails={}",
          total_m, ms.synth_lods.load(std::memory_order_relaxed),
          ms.synth_meshes.load(std::memory_order_relaxed),
          ms.synth_multibone_models.load(std::memory_order_relaxed),
          ms.replaced_sparse_smds.load(std::memory_order_relaxed),
          ms.synth_failures.load(std::memory_order_relaxed));
    }
  }
  return ret;
}

// ============================================================================
// Option A: Guest 4-Cascade Shadow Pass Bypass (sub_82203CD8 -> sub_822033D8)
// ============================================================================
// When DXR 1.1 RT Shadows (or Phase 2 VSM) is active and ready, sub_82203CD8 still runs
// sub_8271A670 + sub_82717A98 (keeping CPU camera, CPU sun direction, and shadow manager
// state 100% fresh), while sub_822033D8 skips all 4 guest shadow-cascade draw loops!
namespace {
thread_local int t_in_guest_shadow_pass_depth = 0;
}

REX_DETOUR(AcfaRenderShadowPass, void, (rex::u32 r3, rex::u32 r4, rex::u32 r5)) {
  struct Guard {
    Guard() noexcept { ++t_in_guest_shadow_pass_depth; }
    ~Guard() noexcept { --t_in_guest_shadow_pass_depth; }
  } guard;
  original(r3, r4, r5);
}

REX_EXTERN(__imp__AcfaDrawShadowCascades);
REX_HOOK_RAW(AcfaDrawShadowCascades) {
  if (t_in_guest_shadow_pass_depth > 0) {
    if (rex::gpu::AcfaFoundationBridge* bridge = GetBridge()) {
      const rex::u32 sbm = bridge->shadow_backend_mode.load(std::memory_order_relaxed);
      const bool host_shadow_active =
          (sbm == 1u) || (sbm == 2u && bridge->dxr_supported.load(std::memory_order_relaxed) != 0u);
      const bool mode_wants_bypass =
          host_shadow_active &&
          bridge->rt_shadow_bypass_guest_csm.load(std::memory_order_relaxed) != 0u &&
          bridge->rt_shadows_active_this_frame.load(std::memory_order_relaxed) != 0u;
      if (mode_wants_bypass) {
        bridge->rt_guest_csm_bypassed.store(1u, std::memory_order_relaxed);
        return;
      }
      bridge->rt_guest_csm_bypassed.store(0u, std::memory_order_relaxed);
    }
  }
  __imp__AcfaDrawShadowCascades(ctx, base);
}

// ============================================================================
// Null-safe bone-name lookup (sub_82556868)
// ============================================================================
// Retail sub_82556868 is std::find_if over a skeleton's vector<const char*> bone-name table
// called from sub_82550F30 -> sub_82556500 -> sub_825563E8 -> sub_82556258.
// Some map models contain unnamed/null bone slots (entry == 0) in their skeleton table;
// when AcfaMapShadows attaches a multibone SMD4 to slot 3, retail sub_82556868 performs an
// unguarded lbz on entry == 0 and crashes during map load. Skipping null entries safely
// matches retail semantics for valid strings and returns end_ptr (-1 bone index) on misses.
namespace {
#ifdef _WIN32
bool IsHostByteReadable(const void* ptr) noexcept {
  return acfa::IsHostMemoryReadable(ptr, 1u);
}

bool SafeGuestStrEq(const char* a, const char* b) noexcept {
  // Never rely on SEH (__try/__except) to catch bad guest reads: ReXGlue installs a Vectored
  // Exception Handler (VEH) that runs BEFORE SEH and terminates the process on any uncommitted
  // guest address (e.g. a float 1.0f = 0x3F800000 in a non-pointer/garbage bone-name slot).
  // Pre-validate every touched 4 KB page via the hoisted VirtualQuery cache so no fault is raised.
  uintptr_t last_page_a = UINTPTR_MAX;
  uintptr_t last_page_b = UINTPTR_MAX;
  for (size_t i = 0; i < 256u; ++i) {
    const uintptr_t pa = reinterpret_cast<uintptr_t>(a + i) & ~uintptr_t(0xFFFu);
    if (pa != last_page_a) {
      if (!IsHostByteReadable(a + i)) {
        return false;
      }
      last_page_a = pa;
    }
    const uintptr_t pb = reinterpret_cast<uintptr_t>(b + i) & ~uintptr_t(0xFFFu);
    if (pb != last_page_b) {
      if (!IsHostByteReadable(b + i)) {
        return false;
      }
      last_page_b = pb;
    }
    const char ca = a[i];
    const char cb = b[i];
    if (ca != cb) {
      return false;
    }
    if (ca == '\0') {
      return true;
    }
  }
  return false;
}
#else
bool IsHostByteReadable(const void*) noexcept { return true; }
bool SafeGuestStrEq(const char* a, const char* b) noexcept {
  return std::strncmp(a, b, 256u) == 0;
}
#endif
}  // namespace

REX_HOOK_RAW(AcfaFindBoneName) {
  const rex::u64 begin_iter = ctx.r4.u64;
  const rex::u32 container = static_cast<rex::u32>(begin_iter >> 32);
  rex::u32 cur = static_cast<rex::u32>(begin_iter & 0xFFFFFFFFull);
  const rex::u32 end_ptr = static_cast<rex::u32>(ctx.r5.u64 & 0xFFFFFFFFull);
  const rex::u32 needle = ctx.r6.u32;

  // Xbox 360 heap/string pointers live in 0x20000000..0x7EFFFFFF (virtual heaps),
  // 0x82000000..0x9FFFFFFF (XEX image), or 0xA0000000..0xFFCFFFFF (physical).
  // Reject low sentinel/packed-integer values like 0x00010002 before dereferencing.
  auto is_valid_guest_ptr = [](rex::u32 p) -> bool {
    return (p >= 0x20000000u && p <= 0x7EFFFF00u) || (p >= 0x82000000u && p <= 0xFFCFFF00u);
  };

  static std::atomic<uint32_t> s_diag_logs{0u};
  const rex::u32 orig_cur = cur;
  bool skipped_null = false;

  if (cur < end_ptr && is_valid_guest_ptr(cur) && is_valid_guest_ptr(end_ptr)) {
    const rex::u32 max_steps = std::min<rex::u32>((end_ptr - cur) / 4u, 4096u);
    uintptr_t last_cur_page = UINTPTR_MAX;
    for (rex::u32 step = 0u; step < max_steps && cur < end_ptr; ++step) {
      const uintptr_t cur_page = reinterpret_cast<uintptr_t>(base + cur) & ~uintptr_t(0xFFFu);
      if (cur_page != last_cur_page) {
        if (!IsHostByteReadable(base + cur) || !IsHostByteReadable(base + cur + 3u)) {
          cur = end_ptr;
          break;
        }
        last_cur_page = cur_page;
      }
      const rex::u32 entry = rex::memory::load_and_swap<rex::u32>(base + cur);
      if (entry == needle) {
        break;
      }
      if (entry == 0u) {
        skipped_null = true;
      } else if (is_valid_guest_ptr(entry) && is_valid_guest_ptr(needle)) {
        if (SafeGuestStrEq(reinterpret_cast<const char*>(base + needle),
                           reinterpret_cast<const char*>(base + entry))) {
          break;
        }
      }
      cur += 4u;
    }
    if (cur > end_ptr) {
      cur = end_ptr;
    }
  } else {
    cur = end_ptr;
  }

  if (cur == end_ptr && orig_cur < end_ptr) {
    const uint32_t n = s_diag_logs.fetch_add(1u, std::memory_order_relaxed);
    if (n < 16u) {
      char safe_needle[65] = "<invalid>";
      if (is_valid_guest_ptr(needle)) {
        const char* src = reinterpret_cast<const char*>(base + needle);
        uintptr_t last_pg = UINTPTR_MAX;
        size_t len = 0;
        bool ok = true;
        for (; len < 64u; ++len) {
          const uintptr_t pg = reinterpret_cast<uintptr_t>(src + len) & ~uintptr_t(0xFFFu);
          if (pg != last_pg) {
            if (!IsHostByteReadable(src + len)) {
              ok = false;
              break;
            }
            last_pg = pg;
          }
          const char c = src[len];
          if (c == '\0') break;
          safe_needle[len] = (static_cast<unsigned char>(c) >= 32u &&
                              static_cast<unsigned char>(c) < 127u)
                                 ? c
                                 : '?';
        }
        if (ok) {
          safe_needle[len] = '\0';
        } else if (len > 0) {
          safe_needle[len] = '\0';
        } else {
          std::memcpy(safe_needle, "<invalid>", 10);
        }
      }
      REXSYS_WARN(
          "AcfaBoneLookup: sub_82556868 miss cur=0x{:08X} end=0x{:08X} needle=0x{:08X} ('{}') "
          "skipped_null={}",
          orig_cur, end_ptr, needle, safe_needle, skipped_null ? 1 : 0);
    }
  }

  const rex::u64 out_iter = (static_cast<rex::u64>(container) << 32) | static_cast<rex::u64>(cur);
  rex::memory::store_and_swap<rex::u64>(base + ctx.r3.u32, out_iter);
}

// ============================================================================
// Render-thread bone-pointer table OOB guard (sub_82551030)
// ============================================================================
// Unlike its CPU-side twin sub_82550F30 (which routes bone indices through sub_82555D60 so
// a -1 miss returns NULL -> 0x82BB85A0 identity), retail sub_82551030 calls sub_825563D0 and
// computes `r5 = *(skeleton_syncer + 12) + (idx << 6)` without checking `idx < 0`. Any miss
// (idx == -1) stores `bone_array - 64` (heap allocator / adjacent object pointers) as a 4x4
// bone matrix, stretching a building mesh into a multi-kilometer plane across the map.
REX_DETOUR(AcfaBuildRenderBoneTable, rex::u32, (rex::u32 helper, rex::u32 drawable)) {
  const rex::u32 table = original(helper, drawable);
  if (table < 0x10000u || table > 0xFFCFFF00u || helper < 0x10000u || helper > 0xFFCFFF00u) {
    return table;
  }
  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  if (!frame || !frame->base || !acfa::IsGuestSpanReadable(frame->base, helper, 16u, 4u) ||
      !acfa::IsGuestSpanReadable(frame->base, table, 12u, 4u)) {
    return table;
  }
  rex::u8* base = frame->base;

  const rex::u32 identity_mat_addr = rex::ppc::AddressOf(kIdentityMatAddr);
  const rex::u32 skel = rex::memory::load_and_swap<rex::u32>(base + helper + 4u);
  const rex::u32 syncer = rex::memory::load_and_swap<rex::u32>(base + helper + 12u);
  const rex::u32 bone_cnt = acfa::IsGuestSpanReadable(base, skel, 8u, 4u)
                                ? rex::memory::load_and_swap<rex::u32>(base + skel + 4u)
                                : 0u;
  const rex::u32 bone_array = acfa::IsGuestSpanReadable(base, syncer, 16u, 4u)
                                  ? rex::memory::load_and_swap<rex::u32>(base + syncer + 12u)
                                  : 0u;

  const rex::u32 tbl_cnt = rex::memory::load_and_swap<rex::u32>(base + table + 4u);
  const rex::u32 tbl_ptrs = rex::memory::load_and_swap<rex::u32>(base + table + 8u);
  if (tbl_cnt == 0u || tbl_cnt > 1024u ||
      !acfa::IsGuestSpanReadable(base, tbl_ptrs, tbl_cnt * 4u, 4u)) {
    return table;
  }

  const uint64_t valid_lo = static_cast<uint64_t>(bone_array);
  const uint64_t valid_hi = valid_lo + static_cast<uint64_t>(bone_cnt) * 64ull;
  static std::atomic<uint32_t> s_fix_logs{0u};

  for (rex::u32 i = 0u; i < tbl_cnt; ++i) {
    const rex::u32 ptr = rex::memory::load_and_swap<rex::u32>(base + tbl_ptrs + i * 4u);
    if (ptr == identity_mat_addr) {
      continue;
    }
    bool in_bounds = false;
    if (bone_cnt > 0u) {
      in_bounds = (acfa::IsGuestSpanReadable(base, bone_array, 64u, 4u) &&
                   static_cast<uint64_t>(ptr) >= valid_lo &&
                   static_cast<uint64_t>(ptr) + 64ull <= valid_hi &&
                   ((ptr - bone_array) & 63u) == 0u);
    } else {
      // Some skeleton subclasses have *(skel+4) == 0 even with a valid bone_array (e.g. m570).
      // Still reject the retail idx == -1 underflow (ptr == bone_array - 64 < bone_array) and
      // any unmapped/unaligned bone pointer without falsely zeroing valid bone_array + i*64!
      in_bounds = (acfa::IsGuestSpanReadable(base, ptr, 64u, 16u) &&
                   (bone_array == 0u ||
                    (ptr >= bone_array && ((ptr - bone_array) & 63u) == 0u)));
    }
    if (!in_bounds) {
      rex::memory::store_and_swap<rex::u32>(base + tbl_ptrs + i * 4u, identity_mat_addr);
      const uint32_t n = s_fix_logs.fetch_add(1u, std::memory_order_relaxed);
      if (n < 16u) {
        REXSYS_WARN(
            "AcfaBoneGuard: fixed OOB AcfaBuildRenderBoneTable bone[{}]=0x{:08X} "
            "(bone_array=0x{:08X}, bone_cnt={}, tbl_cnt={}) -> identity 0x{:08X}",
            i, ptr, bone_array, bone_cnt, tbl_cnt, identity_mat_addr);
      }
    }
  }
  return table;
}

// ============================================================================
// Skybox Sun & Lens Flare Azimuth Alignment (sub_82630E40 + sub_82202728)
// ============================================================================
// sub_82630E40 computes the 3D world position of the sun lens flare at flare_inst+104..112
// relative to camera+1344..1352. When flare_inst == flare_mgr + 32 (the global skybox sun
// flare, excluding localized missile/lamp flares), we compare its horizontal azimuth against
// the directional sun light (c64 from sub_82717A98) and rotate both the lens flare and the
// flags & 0x8000 skybox dome (drawn via sub_82202728 -> sub_8229D760) around +Y so that the
// painted skybox sun, lens flare, building shadows, VolFog, and GGX water specular all align.
REX_DETOUR(AcfaUpdateSunFlarePos, void, (rex::u32 flare_mgr, rex::u32 camera, rex::u32 flare_inst)) {
  original(flare_mgr, camera, flare_inst);

  // Only align the global skybox sun lens flare (r5 == r3 + 32 from sub_826316C0 / sub_826312B8).
  if (flare_mgr < 0x10000u || camera < 0x10000u || flare_inst != flare_mgr + 32u) {
    return;
  }

  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  if (!frame || !frame->base || !acfa::IsGuestSpanReadable(frame->base, camera, 1356u, 4u) ||
      !acfa::IsGuestSpanReadable(frame->base, flare_inst, 116u, 4u)) {
    return;
  }
  rex::u8* base = frame->base;

  const float cam_x = rex::memory::load_and_swap<rex::f32>(base + camera + 1344u);
  const float cam_y = rex::memory::load_and_swap<rex::f32>(base + camera + 1348u);
  const float cam_z = rex::memory::load_and_swap<rex::f32>(base + camera + 1352u);
  const float fl_x = rex::memory::load_and_swap<rex::f32>(base + flare_inst + 104u);
  const float fl_y = rex::memory::load_and_swap<rex::f32>(base + flare_inst + 108u);
  const float fl_z = rex::memory::load_and_swap<rex::f32>(base + flare_inst + 112u);

  const float dx = fl_x - cam_x;
  const float dy = fl_y - cam_y;
  const float dz = fl_z - cam_z;
  const float dlen2 = dx * dx + dy * dy + dz * dz;
  if (!std::isfinite(dlen2) || dlen2 < 1e-4f) {
    return;
  }
  const float inv_dlen = 1.0f / std::sqrt(dlen2);
  const float fx = dx * inv_dlen;
  const float fy = dy * inv_dlen;
  const float fz = dz * inv_dlen;

  auto& sky = acfa::GetSkySunAlignState();
  sky.flare_dir_x.store(fx, std::memory_order_relaxed);
  sky.flare_dir_y.store(fy, std::memory_order_relaxed);
  sky.flare_dir_z.store(fz, std::memory_order_relaxed);
  sky.flare_frame.store(sky.sun_frame.load(std::memory_order_relaxed), std::memory_order_relaxed);

  const float sx = sky.sun_dir_x.load(std::memory_order_relaxed);
  const float sy = sky.sun_dir_y.load(std::memory_order_relaxed);
  const float sz = sky.sun_dir_z.load(std::memory_order_relaxed);

  const float u_len = std::sqrt(fx * fx + fz * fz);
  const float v_len = std::sqrt(sx * sx + sz * sz);
  if (u_len < 0.05f || v_len < 0.05f) {
    sky.active.store(0u, std::memory_order_relaxed);
    sky.rot_cos.store(1.0f, std::memory_order_relaxed);
    sky.rot_sin.store(0.0f, std::memory_order_relaxed);
    sky.delta_yaw_deg.store(0.0f, std::memory_order_relaxed);
    return;
  }

  const float ux = fx / u_len;
  const float uz = fz / u_len;
  const float vx = sx / v_len;
  const float vz = sz / v_len;

  // Exact 2D proper rotation in XZ mapping (ux, uz) -> (vx, vz):
  //   x' = c * x - s * z
  //   z' = s * x + c * z
  const float c = std::clamp(ux * vx + uz * vz, -1.0f, 1.0f);
  const float s = std::clamp(ux * vz - uz * vx, -1.0f, 1.0f);
  const float delta_deg = std::atan2(s, c) * (180.0f / 3.14159265358979323846f);

  sky.rot_cos.store(c, std::memory_order_relaxed);
  sky.rot_sin.store(s, std::memory_order_relaxed);
  sky.delta_yaw_deg.store(delta_deg, std::memory_order_relaxed);

  static float s_last_logged_deg = 9999.0f;
  if (std::fabs(delta_deg - s_last_logged_deg) > 1.0f) {
    s_last_logged_deg = delta_deg;
    REXSYS_INFO(
        "AcfaSkySunAlign: sun=({:.3f},{:.3f},{:.3f}) flare=({:.3f},{:.3f},{:.3f}) "
        "delta_yaw={:+.2f} deg",
        sx, sy, sz, fx, fy, fz, delta_deg);
  }

  if (sky.align_skybox_to_sun.load(std::memory_order_relaxed) != 0u) {
    sky.active.store(1u, std::memory_order_relaxed);
    // Rotate horizontal offset around +Y while keeping original elevation (fl_y)
    // so the lens flare stays locked to the exact center of the painted skybox sun.
    const float rdx = c * dx - s * dz;
    const float rdz = s * dx + c * dz;
    rex::memory::store_and_swap<rex::f32>(base + flare_inst + 104u, cam_x + rdx);
    rex::memory::store_and_swap<rex::f32>(base + flare_inst + 112u, cam_z + rdz);
  } else {
    sky.active.store(0u, std::memory_order_relaxed);
  }
}

REX_DETOUR(AcfaDrawSceneObject, void, (rex::u32 scene_renderer, rex::u32 render_ctx, rex::u32 obj)) {
  // During 6-face cubemap capture, hide dynamic actors (player NEXT, enemy NEXTs, MTs,
  // ships, turrets, missiles: part_type != 0 && part_type != 1) while keeping all static
  // MapPieces (0), static Buildings/Objects (1), and the skybox dome (flags & 0x8000).
  if (rex::gpu::AcfaFoundationBridge* bridge = GetBridge()) {
    const bool cubemap_cap = bridge->cubemap_capture_active.load(std::memory_order_acquire) != 0u;
    const bool space_skip_sky =
        bridge->space_sky_enabled.load(std::memory_order_relaxed) != 0u &&
        bridge->space_sky_replace_vanilla.load(std::memory_order_relaxed) != 0u;
    if ((cubemap_cap || space_skip_sky) && obj >= 0x10000u && obj <= 0xFFFFFE00u) {
      rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
      if (frame && frame->base && acfa::IsGuestSpanReadable(frame->base, obj, 328u, 4u)) {
        const rex::u8 part_type = frame->base[obj + 320u];
        const rex::u16 obj_flags = rex::memory::load_and_swap<rex::u16>(frame->base + obj + 326u);
        const bool is_skybox = (obj_flags & 0x8000u) != 0u;
        // Skip vanilla skybox dome when Real-Space Observatory replace_vanilla is enabled.
        if (space_skip_sky && is_skybox) {
          return;
        }
        // Skip only confirmed dynamic actor types (2 = Enemy/MT/Ship/AF, 255 = NEXT/scripted);
        // keep all static MapPieces (0), Objects (1), props, and skybox (0x8000).
        if (cubemap_cap && !is_skybox && (part_type == 2u || part_type == 255u)) {
          return;
        }
      }
    }
  }

  auto& sky = acfa::GetSkySunAlignState();
  if (sky.align_skybox_to_sun.load(std::memory_order_relaxed) == 0u ||
      sky.active.load(std::memory_order_relaxed) == 0u || obj < 0x10000u || obj > 0xFFFFFE00u) {
    original(scene_renderer, render_ctx, obj);
    return;
  }

  const uint64_t cur_frame = sky.sun_frame.load(std::memory_order_relaxed);
  const uint64_t last_flare = sky.flare_frame.load(std::memory_order_relaxed);
  if (cur_frame > last_flare + 6u) {
    original(scene_renderer, render_ctx, obj);
    return;
  }

  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  if (!frame || !frame->base || !acfa::IsGuestSpanReadable(frame->base, obj, 328u, 4u)) {
    original(scene_renderer, render_ctx, obj);
    return;
  }
  rex::u8* base = frame->base;

  const rex::u16 flags = rex::memory::load_and_swap<rex::u16>(base + obj + 326u);
  if ((flags & 0x8000u) == 0u) {
    original(scene_renderer, render_ctx, obj);
    return;
  }

  const float c = sky.rot_cos.load(std::memory_order_relaxed);
  const float s = sky.rot_sin.load(std::memory_order_relaxed);
  if (std::fabs(s) < 1e-4f && c > 0.9999f) {
    original(scene_renderer, render_ctx, obj);
    return;
  }

  // Temporarily right-multiply the upper 3x3 of obj+144 (D3DX row-vector matrix)
  // by Ry(c, s) for the duration of sub_82202728 -> sub_8229D760 (which copies to stack
  // before submitting to sub_821B6FC0), then immediately restore pristine guest memory.
  float orig_xz[6];
  bool finite = true;
  for (int r = 0; r < 3; ++r) {
    const float x = rex::memory::load_and_swap<rex::f32>(base + obj + 144u + (r * 4u + 0u) * 4u);
    const float z = rex::memory::load_and_swap<rex::f32>(base + obj + 144u + (r * 4u + 2u) * 4u);
    if (!std::isfinite(x) || !std::isfinite(z)) {
      finite = false;
      break;
    }
    orig_xz[r * 2 + 0] = x;
    orig_xz[r * 2 + 1] = z;
  }

  if (!finite) {
    original(scene_renderer, render_ctx, obj);
    return;
  }

  for (int r = 0; r < 3; ++r) {
    const float x = orig_xz[r * 2 + 0];
    const float z = orig_xz[r * 2 + 1];
    rex::memory::store_and_swap<rex::f32>(base + obj + 144u + (r * 4u + 0u) * 4u, c * x - s * z);
    rex::memory::store_and_swap<rex::f32>(base + obj + 144u + (r * 4u + 2u) * 4u, s * x + c * z);
  }

  original(scene_renderer, render_ctx, obj);

  for (int r = 0; r < 3; ++r) {
    rex::memory::store_and_swap<rex::f32>(base + obj + 144u + (r * 4u + 0u) * 4u,
                                          orig_xz[r * 2 + 0]);
    rex::memory::store_and_swap<rex::f32>(base + obj + 144u + (r * 4u + 2u) * 4u,
                                          orig_xz[r * 2 + 1]);
  }
}

namespace {

void Transpose4x4Host(const float src[16], float dst[16]) {
  for (int r = 0; r < 4; ++r) {
    for (int c = 0; c < 4; ++c) {
      dst[r * 4 + c] = src[c * 4 + r];
    }
  }
}

}  // namespace

// ============================================================================
// 6-Face Authorable Cubemap Capture Camera Hijack (sub_822028E8)
// ============================================================================
// sub_822028E8(scene_renderer, render_ctx) runs right after sub_822073C0 copies the
// scene camera into the per-frame stack render_ctx (r1 + 4928), and BEFORE sub_822035A0.
// Inside sub_822028E8, AC:FA reads V@+0, vFOV@+64, near@+68, far@+72 from render_ctx+1024,
// calls sub_821DD3A8 to rebuild P, InvV, VP, InvVP, and all 6 frustum planes natively,
// and submits the camera to all scene shaders via sub_824020C0.
// Because render_ctx is a per-frame stack copy, mutating render_ctx+1024 here drives
// BOTH sub_824020C0 AND sub_822035A0 cleanly without ever touching the player's camera!
REX_DETOUR(AcfaSubmitSceneCamera, rex::u32, (rex::u32 scene_renderer, rex::u32 render_ctx)) {
  rex::gpu::AcfaFoundationBridge* bridge = GetBridge();
  if (!bridge || bridge->cubemap_capture_active.load(std::memory_order_acquire) == 0u ||
      render_ctx < 0x10000u || render_ctx > 0xFFFFF000u) {
    return original(scene_renderer, render_ctx);
  }

  rex::ppc::detail::DetourFrame* frame = rex::ppc::detail::GetInnermostDetourFrame();
  if (!frame || !frame->base || !acfa::IsGuestSpanReadable(frame->base, render_ctx, 2312u, 4u)) {
    return original(scene_renderer, render_ctx);
  }
  rex::u8* base = frame->base;
  const rex::u32 cam = render_ctx + 1024u;

  // Exact D3D12 LH cubemap face bases (matching CubemapPrefilter::CubeFaceDir).
  // All 6 bases satisfy cross(right, up) = +fwd (det = +1, preserves triangle winding).
  static constexpr float kFaceBasis[6][3][3] = {
      // Face 0 (+X): right=(0,0,-1), up=(0,1,0), fwd=(1,0,0)
      {{0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}, {1.0f, 0.0f, 0.0f}},
      // Face 1 (-X): right=(0,0,1), up=(0,1,0), fwd=(-1,0,0)
      {{0.0f, 0.0f, 1.0f}, {0.0f, 1.0f, 0.0f}, {-1.0f, 0.0f, 0.0f}},
      // Face 2 (+Y): right=(1,0,0), up=(0,0,-1), fwd=(0,1,0)
      {{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, -1.0f}, {0.0f, 1.0f, 0.0f}},
      // Face 3 (-Y): right=(1,0,0), up=(0,0,1), fwd=(0,-1,0)
      {{1.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 1.0f}, {0.0f, -1.0f, 0.0f}},
      // Face 4 (+Z): right=(1,0,0), up=(0,1,0), fwd=(0,0,1)
      {{1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, 1.0f}},
      // Face 5 (-Z): right=(-1,0,0), up=(0,1,0), fwd=(0,0,-1)
      {{-1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}, {0.0f, 0.0f, -1.0f}},
  };

  const uint32_t face = std::min(bridge->cubemap_capture_face.load(std::memory_order_acquire), 5u);
  const float px = bridge->cubemap_capture_pos_x.load(std::memory_order_relaxed);
  const float py = bridge->cubemap_capture_pos_y.load(std::memory_order_relaxed);
  const float pz = bridge->cubemap_capture_pos_z.load(std::memory_order_relaxed);

  const float* R = kFaceBasis[face][0];
  const float* U = kFaceBasis[face][1];
  const float* F = kFaceBasis[face][2];

  // Build D3DX row-vector View matrix V (col0=R, col1=U, col2=F, row3=(-R.P, -U.P, -F.P, 1)).
  float raw_v[16] = {
      R[0], U[0], F[0], 0.0f,
      R[1], U[1], F[1], 0.0f,
      R[2], U[2], F[2], 0.0f,
      -(R[0] * px + R[1] * py + R[2] * pz),
      -(U[0] * px + U[1] * py + U[2] * pz),
      -(F[0] * px + F[1] * py + F[2] * pz),
      1.0f,
  };

  // Capture original view matrix rows & render_ctx+2308 flag for diagnostics before mutating.
  float orig_v[16]{};
  for (int i = 0; i < 16; ++i) {
    orig_v[i] = rex::memory::load_and_swap<rex::f32>(base + cam + 0u + i * 4u);
  }
  const float orig_tx = orig_v[12];
  const float orig_ty = orig_v[13];
  const float orig_tz = orig_v[14];
  const rex::u32 ctx_2308 = rex::memory::load_and_swap<rex::u32>(base + render_ctx + 2308u);

  for (int i = 0; i < 16; ++i) {
    rex::memory::store_and_swap<rex::f32>(base + cam + 0u + i * 4u, raw_v[i]);
  }
  // Set exact 90-degree vertical FOV (auto-detecting degrees vs radians from original cam+64).
  // Note: Do NOT touch render_ctx+2224 (it is an internal pass handle, not a cull mode;
  // sub_821DD3A8 rebuilds all 6 frustum planes for our 90-deg cube face and sub_827119A8
  // already bypasses frustum culling during cubemap_capture_active).
  const float orig_fov = rex::memory::load_and_swap<rex::f32>(base + cam + 64u);
  const float fov_90 = (orig_fov > 3.2f) ? 90.0f : 1.5707963268f;
  rex::memory::store_and_swap<rex::f32>(base + cam + 64u, fov_90);

  // Let AC:FA natively build P, InvV, VP, InvVP, frustum planes, and upload camera to GPU!
  const rex::u32 ret = original(scene_renderer, render_ctx);

  // Publish exact column-vector cube-face V/VP to AcfaRenderFoundation for Forward+/DXR lighting.
  float built_v[16]{};
  float built_vp[16]{};
  for (int i = 0; i < 16; ++i) {
    built_v[i] = rex::memory::load_and_swap<rex::f32>(base + cam + 0u + i * 4u);
    built_vp[i] = rex::memory::load_and_swap<rex::f32>(base + cam + 336u + i * 4u);
  }
  static uint32_t s_last_logged_face = 99u;
  if (face != s_last_logged_face) {
    s_last_logged_face = face;
    if (face == 0u) {
      REXSYS_INFO(
          "AcfaCubemapHijack(sub_822028E8): face=0 orig_v_r0=({:.2f},{:.2f},{:.2f},{:.2f}) "
          "r1=({:.2f},{:.2f},{:.2f},{:.2f}) r2=({:.2f},{:.2f},{:.2f},{:.2f}) t=({:.1f},{:.1f},{:.1f})",
          orig_v[0], orig_v[1], orig_v[2], orig_v[3], orig_v[4], orig_v[5], orig_v[6], orig_v[7],
          orig_v[8], orig_v[9], orig_v[10], orig_v[11], orig_tx, orig_ty, orig_tz);
    }
    REXSYS_INFO(
        "AcfaCubemapHijack(sub_822028E8): face={} pos=({:.1f},{:.1f},{:.1f}) orig_fov={:.3f}->{:.3f} "
        "ctx2308={} vp_diag=({:.3f},{:.3f},{:.3f},{:.3f})",
        face, px, py, pz, orig_fov, fov_90, ctx_2308,
        built_vp[0], built_vp[5], built_vp[10], built_vp[15]);
  }
  float v_t[16]{};
  float vp_t[16]{};
  Transpose4x4Host(built_v, v_t);
  Transpose4x4Host(built_vp, vp_t);
  bridge->cpu_cam_seq.fetch_add(1u, std::memory_order_acq_rel);
  std::memcpy(bridge->cpu_cam_vp, vp_t, sizeof(float) * 16u);
  std::memcpy(bridge->cpu_cam_v, v_t, sizeof(float) * 16u);
  bridge->cpu_cam_valid.store(1u, std::memory_order_release);
  bridge->cpu_cam_seq.fetch_add(1u, std::memory_order_release);
  return ret;
}

// ============================================================================
// AppSoundSystem BGM Hooks (Custom Mission OST Strict Yield & Volume Sync)
// ============================================================================
namespace {

std::string ReadGuestAsciiZ(const rex::u8* base, rex::u32 guest_addr, size_t max_len) {
  if (!base || guest_addr == 0u || max_len == 0u ||
      !acfa::IsGuestSpanReadable(base, guest_addr, static_cast<rex::u32>(max_len), 1u)) {
    return {};
  }
  const char* p = reinterpret_cast<const char*>(base + guest_addr);
  size_t len = 0u;
  while (len < max_len && p[len] != '\0') {
    ++len;
  }
  return std::string(p, len);
}

}  // namespace

REX_EXTERN(__imp__AcfaAppSoundPlayBgmImmediate);
REX_HOOK_RAW(AcfaAppSoundPlayBgmImmediate) {
  const rex::u32 self = ctx.r3.u32;
  const rex::u32 desc_ptr = ctx.r4.u32;
  const std::string attempted_cue = ReadGuestAsciiZ(base, desc_ptr + 4u, 32u);

  __imp__AcfaAppSoundPlayBgmImmediate(ctx, base);

  if (!base || !acfa::IsGuestSpanReadable(base, self, 400u, 4u)) {
    return;
  }
  const auto saved_r3 = ctx.r3;
  const rex::u32 is_playing =
      rex::ppc::Call<rex::u32>(ctx, base, AcfaAppSoundIsCuePlaying, self + 184u);
  ctx.r3 = saved_r3;

  const std::string cur_cue = ReadGuestAsciiZ(base, self + 260u, 32u);
  const rex::u32 bgm_vol = rex::memory::load_and_swap<rex::u32>(base + self + 392u);
  acfa::music::OnGameBgmPlayAttempt(
      is_playing != 0u, (is_playing != 0u && !cur_cue.empty()) ? cur_cue : attempted_cue, bgm_vol);
}

REX_EXTERN(__imp__AcfaAppSoundPlayPreparedBgm);
REX_HOOK_RAW(AcfaAppSoundPlayPreparedBgm) {
  const rex::u32 self = ctx.r3.u32;

  __imp__AcfaAppSoundPlayPreparedBgm(ctx, base);

  if (!base || !acfa::IsGuestSpanReadable(base, self, 400u, 4u)) {
    return;
  }
  const auto saved_r3 = ctx.r3;
  const rex::u32 is_playing =
      rex::ppc::Call<rex::u32>(ctx, base, AcfaAppSoundIsCuePlaying, self + 184u);
  ctx.r3 = saved_r3;

  if (is_playing != 0u) {
    const std::string cur_cue = ReadGuestAsciiZ(base, self + 260u, 32u);
    const rex::u32 bgm_vol = rex::memory::load_and_swap<rex::u32>(base + self + 392u);
    acfa::music::OnGameBgmPlayAttempt(true, cur_cue, bgm_vol);
  }
}

REX_EXTERN(__imp__AcfaAppSoundStopBgm);
REX_HOOK_RAW(AcfaAppSoundStopBgm) {
  const rex::u32 self = ctx.r3.u32;

  __imp__AcfaAppSoundStopBgm(ctx, base);

  rex::u32 bgm_vol = 100u;
  if (base && acfa::IsGuestSpanReadable(base, self, 400u, 4u)) {
    bgm_vol = rex::memory::load_and_swap<rex::u32>(base + self + 392u);
  }
  acfa::music::OnGameBgmStopped(bgm_vol);
}

REX_EXTERN(__imp__AcfaAppSoundSetBgmVolume);
REX_HOOK_RAW(AcfaAppSoundSetBgmVolume) {
  const rex::u32 vol = ctx.r4.u32;

  __imp__AcfaAppSoundSetBgmVolume(ctx, base);

  acfa::music::OnGameBgmVolumeChanged(vol);
}

REX_EXTERN(__imp__AcfaAppSoundUpdate);
REX_HOOK_RAW(AcfaAppSoundUpdate) {
  const rex::u32 self = ctx.r3.u32;

  __imp__AcfaAppSoundUpdate(ctx, base);

  if (!base || !acfa::IsGuestSpanReadable(base, self, 400u, 4u)) {
    return;
  }
  const auto saved_r3 = ctx.r3;
  const rex::u32 is_playing =
      rex::ppc::Call<rex::u32>(ctx, base, AcfaAppSoundIsCuePlaying, self + 184u);
  ctx.r3 = saved_r3;

  const std::string cur_cue =
      (is_playing != 0u) ? ReadGuestAsciiZ(base, self + 260u, 32u) : std::string{};
  const rex::u32 bgm_state = rex::memory::load_and_swap<rex::u32>(base + self + 388u);
  const rex::u32 bgm_vol = rex::memory::load_and_swap<rex::u32>(base + self + 392u);
  acfa::music::OnGameSoundTick(is_playing != 0u, cur_cue, bgm_state, bgm_vol);
}
