#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include <rex/gpu/acfa_foundation_bridge.h>

namespace acfa {

struct HostMeshExtractResult {
  uint64_t content_hash = 0;
  uint32_t flags = 0;  // bit0=has_alpha_test, bit1=multibone_rigid
  std::vector<float> positions_xyz;  // 3 floats per vertex (model-local bind-pose space)
  std::vector<uint32_t> indices;     // 3 uint32s per triangle (triangle list)
  std::vector<rex::gpu::AcfaRtSurfVertex> surf_verts;       // 12 B/vert: oct16x2 N, RGBA8 col, half2 UV
  std::vector<rex::gpu::AcfaRtSubmeshRange> submesh_ranges; // per-submesh tri ranges + diffuse tex hash
  float aabb_min[3]{};
  float aabb_max[3]{};
};

// Extracts backend-agnostic opaque triangle-list geometry from a raw AC:FA FLVER0 buffer.
// Shared by both DXR 1.1 BLAS (Phase 1) and Raster World-Locked Clipmap VSM (Phase 2).
bool ExtractHostMeshFromFlver0(const uint8_t* flv, size_t max_bytes, HostMeshExtractResult& out);

// Submits an extracted FLVER0 mesh keyed by guest slot0_res to rexgpu-xenos-d3d12.dll.
void SubmitHostMeshToRenderer(uint32_t guest_slot0_res, const HostMeshExtractResult& mesh);

// Registers or removes a real heap scene object (from sub_8229DBB8 / sub_8229DC30).
void RegisterSceneObjectByPtr(uint32_t obj_addr);
void RegisterSceneObjectForShadows(uint32_t obj_addr, uint8_t part_type, uint16_t flags);
void UnregisterSceneObjectForShadows(uint32_t obj_addr);

// Notifies the scene cache that sub_8254E9E0 mutated per-submesh visibility on a live model_inst
// during gameplay (partial/breakable destruction).
void NotifyModelInstSubmeshVisibilityChanged(uint32_t model_inst);

// Xbox 360 VA bounds check (user virtual [0x10000..0x7EFFFF00] or physical/mapped
// [0x80000000..0xFFCFFF00]) with full read-span verification and uint32 wrap guard.
bool IsValidGuestHeapSpan32(uint32_t ptr, uint32_t size, uint32_t align = 4u) noexcept;

// Thread-local VirtualQuery page-region cache: verifies every page of [ptr, ptr + size)
// is MEM_COMMIT and readable without triggering ReXGlue's VEH 0xC0000005.
bool IsHostMemoryReadable(const void* ptr, size_t size) noexcept;

// Combines strict Xbox 360 heap VA bounds + full-span wrap guard + IsHostMemoryReadable.
bool IsGuestHeapReadable(const uint8_t* guest_base, uint32_t ptr, uint32_t size,
                         uint32_t align = 4u) noexcept;

// Broader readable check for guest pointers that may live on stack (0x70xxxxxx) or physical
// memory (up to 0xFFCFFF00), still verifying full span, no wrap, and committed host pages.
bool IsGuestSpanReadable(const uint8_t* guest_base, uint32_t ptr, uint32_t size,
                         uint32_t align = 1u) noexcept;

// Syncs all alive registered MapPiece/Object world matrices (obj+144) & LOD0 slot0_res (obj+260)
// plus the exact CPU sun direction (light_dir+0..8) once per frame from sub_82717A98.
void SyncSceneInstancesAndSun(const uint8_t* guest_base, uint32_t light_dir_addr);

}  // namespace acfa
