#pragma once

#include <expected>
#include <filesystem>
#include <glm/vec3.hpp>
#include <string>
#include <vector>

#include "Core/Types.hpp"
#include "Shooter/Arena.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/MapEntities.hpp"

namespace ox::shooter {
// Quake 3 units per meter, the same scale the movement code uses (g_speed 320 = 8 m/s)
constexpr auto Q3_UNITS_PER_METER = 40.0f;

// render geometry for one material inside one spatial cell, already in game space (y up, meters)
struct ImportedMesh {
  MaterialKind material = MaterialKind::Wall;
  ProceduralMesh request = {};
  glm::vec3 bounds_min = {};
  glm::vec3 bounds_max = {};
};

// one solid or player-clip brush as the corner points of its convex hull, game space
struct ImportedHull {
  std::vector<glm::vec3> points = {};
};

// an axis-aligned box in game space: trigger_hurt volumes (lava pits), fog volumes
struct ImportedVolume {
  glm::vec3 min = {};
  glm::vec3 max = {};
};

struct ImportedLight {
  glm::vec3 position = {};
  // linear rgb, already scaled for LightComponent
  glm::vec3 color = {1.0f, 1.0f, 1.0f};
  f32 intensity = 1.0f;
  f32 radius = 6.0f;
};

struct ImportedMap {
  std::string title = {};
  std::vector<ImportedMesh> meshes = {};
  std::vector<ImportedHull> hulls = {};
  // tessellated bezier patches collide as triangles (q3 has no brushes for them), 3 points per triangle
  std::vector<glm::vec3> patch_collision = {};
  // info_player_deathmatch, yaw already converted to the game's yaw_forward convention
  std::vector<SpawnPoint> spawns = {};
  std::vector<ItemSpawnerInfo> items = {};
  std::vector<JumpPadInfo> jump_pads = {};
  // trigger_hurt: anything entering dies
  std::vector<ImportedVolume> hurt_volumes = {};
  // fog_red volumes, for the game to light and tint
  std::vector<ImportedVolume> fog_volumes = {};
  // clustered from emissive surfaces: lava, demon lights, skull lights, pentagram lights, torches
  std::vector<ImportedLight> lights = {};
  // spawns, items, target_location and jump pad ends, for the bot's nav graph
  std::vector<glm::vec3> nav_points = {};
  glm::vec3 bounds_min = {};
  glm::vec3 bounds_max = {};
};

// parses a Quake 3 IBSP v46 file and converts it to game space. Every lump offset, count and index is validated,
// a malformed file returns an error instead of reading out of bounds
auto load_q3_map(const std::filesystem::path& path) -> std::expected<ImportedMap, std::string>;
} // namespace ox::shooter
