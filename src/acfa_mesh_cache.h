#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace acfa {

struct HostMeshExtractResult {
  uint64_t content_hash = 0;
  uint32_t flags = 0;  // bit0=has_alpha_test, bit1=multibone_rigid
  std::vector<float> positions_xyz;  // 3 floats per vertex (model-local bind-pose space)
  std::vector<uint32_t> indices;     // 3 uint32s per triangle (triangle list)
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

// Syncs all alive registered MapPiece/Object world matrices (obj+144) & LOD0 slot0_res (obj+260)
// plus the exact CPU sun direction (light_dir+0..8) once per frame from sub_82717A98.
void SyncSceneInstancesAndSun(const uint8_t* guest_base, uint32_t light_dir_addr);

}  // namespace acfa
