#pragma once

#include <ankerl/svector.h>
#include <array>
#include <flecs.h>
#include <glm/vec3.hpp>
#include <span>
#include <vector>

#include "Core/Types.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
struct AssetLibrary;
struct Rng;

struct SpawnPoint {
  glm::vec3 position = {};
  f32 yaw = 0.0f;
};

struct Arena {
  // the room centre comes first, it is where the match starts
  std::vector<SpawnPoint> player_spawns = {};
  std::vector<SpawnPoint> bot_spawns = {};
  std::vector<glm::vec3> nav_points = {};
  std::vector<std::vector<u32>> nav_links = {};
  // one way, from a jump pad to where it lands
  std::vector<std::array<u32, 2>> jump_links = {};
  std::vector<glm::vec3> cover_points = {};
  std::vector<flecs::entity> pieces = {};
};

auto build_arena(Scene& scene, AssetLibrary& assets) -> Arena;
// needs the arena's physics bodies to exist, so it runs after the scene started
auto link_nav_points(Arena& arena, Scene& scene) -> void;
auto choose_spawn(
  const Scene& scene, std::span<const SpawnPoint> candidates, glm::vec3 enemy_eye, bool is_enemy_alive, Rng& rng
) -> SpawnPoint;
// free for all: prefers spawns no enemy sees, then the one farthest from its nearest enemy. No enemies picks at random
auto choose_spawn(
  const Scene& scene, std::span<const SpawnPoint> candidates, std::span<const glm::vec3> enemy_eyes, Rng& rng
) -> SpawnPoint;
auto nearest_nav_point(const Arena& arena, glm::vec3 position) -> u32;
auto find_path(const Arena& arena, u32 from, u32 to) -> ankerl::svector<u32, 32>;
} // namespace ox::shooter
