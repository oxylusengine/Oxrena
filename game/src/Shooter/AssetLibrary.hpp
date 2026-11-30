#pragma once

#include <array>
#include <expected>
#include <flecs.h>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Types.hpp"
#include "Core/UUID.hpp"
#include "Shooter/ProceduralMesh.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
enum class MaterialKind : u8 {
  Floor,
  // weathered concrete
  Wall,
  // rusted steel plate
  Metal,
  Crate,
  Hazard,
  GunMetal,
  MuzzleFlash,
  Impact,
  SpawnBlue,
  SpawnRed,
  ContainerRed,
  ContainerTeal,
  Sandbag,
  // rifle furniture, gloves, boots
  Polymer,
  // black volcanic glass
  Obsidian,
  Basalt,
  AshTile,
  ArenaFloor,
  ArenaWall,
  GlowRed,
  GlowAmber,
  GlowCyan,
  GlowGreen,
  GlowViolet,
  // emissive strength is animated by the item system
  VitalFluid,
  ArmorVein,
  VoidWeave,
  RunePlate,
  VoidBlack,
  ChitinBasalt,
  DarkBronze,
  AbyssChitin,
  Bone,
  SkyDome,
  // Hell's Gate palette: procedural patterns tinted so their average colour matches the original textures
  HellStone,
  HellBrick,
  HellRust,
  HellMetal,
  HellWood,
  HellGold,
  HellLava,
  HellLamp,
  Count,
};

enum class ImportedModel : u8 {
  VoidRepeater,
  AbyssalLauncher,
  SingularityNeedle,
  TheMaw,
  StormTendril,
  GraveMortar,
  NovaCaster,
  VmVoidRepeater,
  VmAbyssalLauncher,
  VmSingularityNeedle,
  VmTheMaw,
  VmStormTendril,
  VmGraveMortar,
  VmNovaCaster,
  HealthRelic,
  ArmorPlate,
  FloorTile,
  WallModule,
  Count,
};

enum class ShapeKind : u8 {
  Box,
  Cylinder,
  Ramp,
  BeveledBox,
  Capsule,
  ShippingContainer,
  JerseyBarrier,
  Sandbag,
  WindowFrame,
  HexColumn,
  Obelisk,
  Crystal,
  Ring,
  Chevron,
  SkyDome,
};

// `size` is the full bounding size of the shape unless noted, `detail` is per kind:
// - HexColumn: size {radius, height, radius}, flat shaded six sided prism
// - Obelisk: four sided monolith tapering toward +y, detail = top width / base width, pyramid cap
// - Crystal: elongated octahedron
// - Ring: flat annulus around +y, size {outer diameter, thickness, outer diameter}, detail = inner / outer radius
// - Chevron: flat V in the xz plane pointing toward -z, detail = arm width along z
// - SkyDome: sphere seen from inside, size.x = radius, equirectangular uvs with v = 0 at the zenith
// - Cylinder: size {radius, height, radius}
// - BeveledBox: detail = bevel width
// - Capsule: size {radius, total length along y, radius}
// - ShippingContainer: detail = rib depth
// - JerseyBarrier: length along x, detail = top width
// - Sandbag: detail = shape seed (whole number), so bags in a wall differ
// - WindowFrame: size is the outer frame, detail = frame border width
struct ShapeKey {
  ShapeKind kind = ShapeKind::Box;
  glm::vec3 size = {1.0f, 1.0f, 1.0f};
  f32 tile_size = 1.0f;
  f32 detail = 0.0f;
};

struct MeshSpawnInfo {
  std::string_view name = {};
  UUID model_uuid = {};
  MaterialKind material = MaterialKind::Wall;
  glm::vec3 position = {};
  glm::quat rotation = {1.0f, 0.0f, 0.0f, 0.0f};
  // local half extents of the shape, for `MeshComponent::baked_aabb`
  glm::vec3 half_extents = {0.5f, 0.5f, 0.5f};
  bool cast_shadows = true;
  // a valid entity makes the new one its child, `position` and `rotation` are then local
  flecs::entity parent = {};
};

// owns every procedurally generated texture, material and model of the game, and the one ref each
// holds for the library itself. Entities take their own refs through `spawn_mesh`
struct AssetLibrary {
  struct CachedModel {
    ShapeKey key = {};
    UUID uuid = {};
  };

  std::array<UUID, static_cast<usize>(MaterialKind::Count)> materials = {};
  std::vector<UUID> textures = {};
  std::vector<CachedModel> models = {};
  std::vector<UUID> custom_models = {};
  std::array<UUID, static_cast<usize>(ImportedModel::Count)> imported = {};

  auto init(this AssetLibrary& self) -> std::expected<void, std::string>;
  // releases the library's refs, call after every scene that spawned from it is gone
  auto shutdown(this AssetLibrary& self) -> void;

  auto material(this const AssetLibrary& self, MaterialKind kind) -> UUID;
  // builds the model on first use and caches it by shape, kind, size and tile size
  auto model(this AssetLibrary& self, const ShapeKey& key) -> UUID;
  // cooks arbitrary geometry (an imported map chunk), not cached; the library keeps a ref until shutdown
  auto custom_model(this AssetLibrary& self, const ProceduralMesh& request) -> UUID;

  auto has_imported(this const AssetLibrary& self, ImportedModel model) -> bool;
  // an invalid entity when the cooked model is missing, callers fall back to procedural parts
  auto spawn_imported(
    this AssetLibrary& self,
    Scene& scene,
    ImportedModel model,
    flecs::entity parent,
    glm::vec3 position,
    glm::quat rotation,
    glm::vec3 scale,
    bool cast_shadows
  ) -> flecs::entity;

  // creates a mesh entity with TransformComponent + MeshComponent, acquiring the model and material
  // refs that MeshComponent's OnRemove observer gives back
  auto spawn_mesh(this AssetLibrary& self, Scene& scene, const MeshSpawnInfo& info) -> flecs::entity;
};
} // namespace ox::shooter
