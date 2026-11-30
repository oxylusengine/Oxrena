#pragma once

#include <ankerl/svector.h>
#include <array>
#include <flecs.h>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <string_view>

#include "Core/Types.hpp"
#include "Shooter/AssetLibrary.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
enum class ChampionKind : u8 { Acolyte, Monolith, Herald, Count };

constexpr auto CHAMPION_COUNT = static_cast<usize>(ChampionKind::Count);

auto champion_name(ChampionKind kind) -> std::string_view;

auto spawn_pivot(Scene& scene, flecs::entity parent, std::string_view name, glm::vec3 position) -> flecs::entity;
auto spawn_part(
  Scene& scene,
  AssetLibrary& assets,
  flecs::entity parent,
  std::string_view name,
  const ShapeKey& key,
  MaterialKind material,
  glm::vec3 position,
  const glm::quat& rotation,
  bool is_shadow_caster
) -> flecs::entity;

struct CharacterPose {
  f32 planar_speed = 0.0f;
  // x to the character's right, y forward
  glm::vec2 move_direction = {0.0f, 1.0f};
  // radians, positive looks up
  f32 aim_pitch = 0.0f;
  bool is_firing = false;
  bool is_dead = false;
  f32 accent = 0.0f;
};

struct ArmRig {
  flecs::entity shoulder = {};
  flecs::entity upper = {};
  flecs::entity fore = {};
  flecs::entity hand = {};
};

struct LegRig {
  flecs::entity thigh = {};
  flecs::entity shin = {};
  flecs::entity foot = {};
};

struct CharacterRig {
  flecs::entity hips = {};
  flecs::entity spine = {};
  flecs::entity chest = {};
  flecs::entity neck = {};
  flecs::entity head = {};
  // left first, then right
  std::array<ArmRig, 2> arms = {};
  std::array<LegRig, 2> legs = {};
  flecs::entity rifle = {};
  flecs::entity flash = {};
  ankerl::svector<flecs::entity, 12> sway = {};
  flecs::entity accent = {};
  flecs::entity accent_light = {};
  ChampionKind champion = ChampionKind::Acolyte;

  f32 accent_level = 0.0f;
  f32 phase = 0.0f;
  f32 time = 0.0f;
  f32 kick = 0.0f;
  f32 speed_blend = 0.0f;
  f32 alive_blend = 1.0f;
  glm::vec2 move = {0.0f, 1.0f};
};

// the feet sit at the root's origin and the character faces -z
auto build_character(Scene& scene, AssetLibrary& assets, flecs::entity root, ChampionKind kind) -> CharacterRig;
auto animate_character(CharacterRig& rig, const CharacterPose& pose, f32 dt) -> void;
} // namespace ox::shooter
