#pragma once

#include <glm/vec3.hpp>
#include <string>
#include <vector>

#include "Asset/AssetFile.hpp"
#include "Core/Option.hpp"
#include "Core/Types.hpp"

namespace ox::shooter {
struct MeshVertex {
  f32 position[3] = {};
  f32 normal[3] = {};
  f32 uv[2] = {};
};

struct ProceduralMesh {
  std::string name = {};
  std::vector<MeshVertex> vertices = {};
  std::vector<u32> indices = {};
};

// meshlets and a LOD chain like an imported model gets, nullopt when nothing renderable is left
auto build_model(const ProceduralMesh& mesh) -> option<ModelData>;

// every builder centers the shape on its bounding box, uvs are world meters divided by `tile_size`
// so the same texture keeps one density on every piece of the map

auto make_box_mesh(glm::vec3 size, f32 tile_size) -> ProceduralMesh;

// axis along +y
auto make_cylinder_mesh(f32 radius, f32 height, u32 segments, f32 tile_size) -> ProceduralMesh;

// rises along +z: the low edge sits at -z on the floor, the high edge at +z is `size.y` tall
auto make_ramp_mesh(glm::vec3 size, f32 tile_size) -> ProceduralMesh;

// box with every edge chamfered by `bevel`
auto make_beveled_box_mesh(glm::vec3 size, f32 bevel, f32 tile_size) -> ProceduralMesh;

// axis along +y, `length` includes both hemispherical caps
auto make_capsule_mesh(f32 radius, f32 length, u32 segments, f32 tile_size) -> ProceduralMesh;

// 20/40 ft style box, long axis x: trapezoid-corrugated side and roof panels, corner posts, a door end at +x
// with locking bars, and a base frame
auto make_shipping_container_mesh(glm::vec3 size, f32 rib_depth, f32 tile_size) -> ProceduralMesh;

// tiered concrete barrier extruded along x: wide footing, sloped lower face, narrow top `top_width`, chamfered
// ends, and seeded chips knocked out of the edges
auto make_jersey_barrier_mesh(glm::vec3 size, f32 top_width, f32 tile_size) -> ProceduralMesh;

// soft pillow with a flattened bottom, cinched seam ends and cloth folds from noise
auto make_sandbag_mesh(glm::vec3 size, u32 seed, f32 tile_size) -> ProceduralMesh;

// rectangular frame in the xy plane, depth along z: border `border`, an angled sill below, a recessed mullion cross
auto make_window_frame_mesh(glm::vec3 size, f32 border, f32 tile_size) -> ProceduralMesh;

// flat shaded six sided prism, axis along +y
auto make_hex_column_mesh(f32 radius, f32 height, f32 tile_size) -> ProceduralMesh;

// four sided monolith tapering to `top_scale` times the base at 88% of the height, then a pyramid cap
auto make_obelisk_mesh(glm::vec3 size, f32 top_scale, f32 tile_size) -> ProceduralMesh;

// octahedron with apexes at +-y and a square equator
auto make_crystal_mesh(glm::vec3 size, f32 tile_size) -> ProceduralMesh;

// flat annulus around +y, `inner_ratio` is inner / outer radius
auto make_ring_mesh(f32 outer_radius, f32 thickness, f32 inner_ratio, u32 segments, f32 tile_size)
  -> ProceduralMesh;

// flat V in the xz plane with the tip toward -z, `arm_width` is measured along z
auto make_chevron_mesh(glm::vec3 size, f32 arm_width, f32 tile_size) -> ProceduralMesh;

// sphere centered on the origin with triangles facing inward, uv.x = azimuth / 2pi, uv.y = 0 at +y
auto make_sky_dome_mesh(f32 radius, u32 segments, u32 rings) -> ProceduralMesh;
} // namespace ox::shooter
