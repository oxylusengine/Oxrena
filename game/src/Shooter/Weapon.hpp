#pragma once

#include <ankerl/svector.h>
#include <array>
#include <flecs.h>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <string_view>
#include <vector>

#include "Core/Types.hpp"
#include "Shooter/Arsenal.hpp"
#include "Shooter/Character.hpp"
#include "Shooter/ViewmodelController.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
struct AssetLibrary;
struct Rng;

constexpr auto RIFLE_RELOAD_TIME = 1.1f;

enum class WeaponState : u8 { Ready, Firing, Reloading, Empty };

// rifle space: x right, y up, -z toward the muzzle, origin in the middle of the receiver
inline const auto RIFLE_OPTIC_HEIGHT = 0.096f;
inline const auto RIFLE_FLASH_POSITION = glm::vec3(0.0f, 0.015f, -0.70f);
inline const auto RIFLE_PISTOL_GRIP = glm::vec3(0.0f, -0.12f, 0.10f);
inline const auto RIFLE_HANDGUARD_GRIP = glm::vec3(0.0f, -0.02f, -0.28f);

struct Rifle {
  flecs::entity root = {};
  flecs::entity flash = {};
  flecs::entity emitter = {};
};

// a valid `parent` makes the rifle's root its child
auto build_rifle(Scene& scene, AssetLibrary& assets, flecs::entity parent, std::string_view name, bool is_shadow_caster)
  -> Rifle;
auto rifle_muzzle_world(flecs::entity rifle_root) -> glm::vec3;

struct MuzzleLight {
  flecs::entity entity = {};
  f32 remaining = 0.0f;
  bool is_lit = false;

  auto build(this MuzzleLight& self, Scene& scene, std::string_view name) -> void;
  auto trigger(this MuzzleLight& self) -> void;
  auto update(this MuzzleLight& self, f32 dt, glm::vec3 position) -> void;
};

struct WeaponInput {
  bool is_trigger_held = false;
  bool is_reload_pressed = false;
  bool is_airborne = false;
};

struct Weapon {
  WeaponState state = WeaponState::Ready;
  i32 magazine_size = 30;
  i32 ammo = 30;
  i32 reserve = 120;
  f32 damage = 28.0f;
  f32 range = 150.0f;

  f32 cooldown = 0.0f;
  f32 reload_remaining = 0.0f;
  f32 bloom_degrees = 0.0f;
  f32 spread_degrees = 0.0f;
  f32 shot_spread_degrees = 0.0f;
  f32 flash_remaining = 0.0f;
  f32 kick_back = 0.0f;
  // pitch up and yaw in radians, springs back to zero
  glm::vec2 recoil_offset = {};
  glm::vec2 recoil_velocity = {};

  auto reset(this Weapon& self) -> void;
  // true when a round left the barrel this update
  auto update(this Weapon& self, f32 dt, const WeaponInput& input) -> bool;
  // returns the part of the kick that stays in the aim as pitch up and yaw in radians
  auto apply_recoil(this Weapon& self, Rng& rng) -> glm::vec2;
  auto reload_progress(this const Weapon& self) -> f32;
  // returns how much of `amount` fit under the reserve cap
  auto add_reserve(this Weapon& self, i32 amount) -> i32;
};

struct Spinner {
  flecs::entity entity = {};
  glm::vec3 axis = {0.0f, 0.0f, 1.0f};
  f32 speed = 0.0f;
  glm::quat base_rotation = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  bool is_pulsing = false;
};

// held pose along -z with the grip at the origin; a valid `parent` makes the root its child, `spinners` is optional
auto build_weapon_model(
  Scene& scene,
  AssetLibrary& assets,
  WeaponKind kind,
  flecs::entity parent,
  bool is_shadow_caster,
  ankerl::svector<Spinner, 8>* spinners = nullptr
) -> flecs::entity;

struct Viewmodel {
  // the rifle's root is `roots[0]`, the arena weapons follow in `WeaponKind` order
  flecs::entity root = {};
  flecs::entity flash = {};
  std::array<flecs::entity, WEAPON_COUNT> roots = {};
  // sleeves and gloves of each root, replaced when the champion changes
  std::array<ankerl::svector<flecs::entity, 6>, WEAPON_COUNT> arm_parts = {};
  std::array<ankerl::svector<Spinner, 8>, WEAPON_COUNT> spinners = {};
  ViewmodelController controller = {};
  ChampionKind champion = ChampionKind::Count;
  WeaponKind shown_kind = WeaponKind::Count;
  bool is_flash_shown = false;
  bool is_hidden = false;

  auto build(this Viewmodel& self, Scene& scene, AssetLibrary& assets) -> void;
  auto set_champion(this Viewmodel& self, Scene& scene, AssetLibrary& assets, ChampionKind kind) -> void;
  auto place(this Viewmodel& self, const ViewmodelPose& pose) -> void;
};

struct ImpactPool {
  std::vector<flecs::entity> entities = {};
  usize next = 0;

  auto build(this ImpactPool& self, Scene& scene, AssetLibrary& assets) -> void;
  auto place(this ImpactPool& self, glm::vec3 point, glm::vec3 normal) -> void;
};
} // namespace ox::shooter
