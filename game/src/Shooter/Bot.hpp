#pragma once

#include <ankerl/svector.h>
#include <array>
#include <flecs.h>
#include <glm/vec3.hpp>

#include "Core/Option.hpp"
#include "Core/Types.hpp"
#include "Shooter/Arsenal.hpp"
#include "Shooter/Character.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/NetProtocol.hpp"
#include "Shooter/Weapon.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
struct Arena;
struct AssetLibrary;
struct SpawnPoint;

enum class BotState : u8 { Patrol, Engage, Search, Retreat, Dead };

struct BotTarget {
  flecs::entity entity = {};
  glm::vec3 position = {};
  glm::vec3 velocity = {};
  bool is_alive = true;
  bool is_noisy = false;
};

struct BotShot {
  glm::vec3 origin = {};
  glm::vec3 direction = {};
  WeaponKind kind = WeaponKind::Rifle;
};

constexpr auto REMOTE_SAMPLE_CAPACITY = 24_sz;

// one received StateMsg, `time` is the sender's clock
struct RemoteSample {
  f64 time = 0.0;
  glm::vec3 position = {};
  glm::vec3 velocity = {};
  f32 yaw = 0.0f;
  f32 pitch = 0.0f;
};

struct Bot {
  flecs::entity entity = {};
  std::array<flecs::entity, CHAMPION_COUNT> bodies = {};
  std::array<CharacterRig, CHAMPION_COUNT> rigs = {};
  ChampionKind champion = ChampionKind::Acolyte;
  f32 accent_drive = 0.0f;
  f32 last_armor = 0.0f;
  MuzzleLight light = {};
  f32 aim_pitch = 0.0f;
  Health health = {};
  Arsenal arsenal = {};
  BotState state = BotState::Patrol;
  f32 damage = 18.0f;
  f32 range = 120.0f;

  f32 yaw = 0.0f;
  ankerl::svector<u32, 32> path = {};
  usize path_index = 0;
  glm::vec3 last_known_position = {};
  glm::vec3 stuck_reference = {};

  i32 ammo = 30;
  i32 burst_remaining = 0;
  f32 fire_cooldown = 0.0f;
  f32 burst_pause = 0.0f;
  f32 reload_remaining = 0.0f;
  f32 reaction_remaining = 0.0f;
  f32 lost_sight_time = 0.0f;
  f32 search_remaining = 0.0f;
  f32 idle_remaining = 0.0f;
  f32 retreat_hold = 0.0f;
  f32 retreat_cooldown = 0.0f;
  f32 dead_time = 0.0f;
  f32 strafe_sign = 1.0f;
  f32 strafe_remaining = 0.0f;
  f32 blocked_time = 0.0f;
  f32 stuck_time = 0.0f;
  f32 flash_remaining = 0.0f;
  f32 applied_tilt = 0.0f;
  bool is_flash_shown = false;

  // remote mode: the bot is the puppet of a LAN opponent and `update_remote` replaces the AI
  // the LAN player this puppet stands for
  PlayerSlot slot = PlayerSlot::Invalid;
  bool is_remote = false;
  bool is_visible = true;
  bool is_remote_protected = false;
  bool is_remote_grounded = true;
  bool is_remote_firing = false;
  glm::vec3 remote_velocity = {};
  f32 step_distance = 0.0f;
  std::array<RemoteSample, REMOTE_SAMPLE_CAPACITY> samples = {};
  usize sample_count = 0;
  u32 last_sequence = 0;
  bool has_sequence = false;
  // local clock minus the sender's clock, smoothed
  f64 clock_offset = 0.0;
  bool has_clock_offset = false;

  auto set_hidden(this Bot& self, const Scene& scene, bool is_hidden) -> void;
  // removes the bot's entities from the world, the struct is unusable afterwards
  auto destroy(this Bot& self) -> void;
  auto push_sample(this Bot& self, const StateMsg& message, f64 now) -> void;
  auto clear_samples(this Bot& self) -> void;
  auto remote_respawn(this Bot& self, const Scene& scene, glm::vec3 position, f32 facing, f64 now) -> void;
  // renders the puppet ~100 ms behind the newest sample and drives its physics capsule and rig from it
  auto update_remote(this Bot& self, const Scene& scene, f64 now, f32 dt) -> void;
  // muzzle flash and light for a shot the opponent announced
  auto show_fire(this Bot& self) -> void;
  auto velocity(this const Bot& self) -> glm::vec3;
  auto is_grounded(this const Bot& self) -> bool;

  auto spawn(this Bot& self, Scene& scene, AssetLibrary& assets, glm::vec3 position, f32 facing) -> void;
  auto respawn(this Bot& self, const Scene& scene, const SpawnPoint& spawn_point, Rng& rng, f64 now) -> void;
  auto set_champion(this Bot& self, ChampionKind kind) -> void;
  auto active_rig(this Bot& self) -> CharacterRig&;
  auto kill(this Bot& self) -> void;
  auto update(
    this Bot& self, Scene& scene, const Arena& arena, const BotTarget& target, Rng& rng, f64 now, f32 dt
  ) -> option<BotShot>;
  auto foot_position(this const Bot& self) -> glm::vec3;
  auto eye_position(this const Bot& self) -> glm::vec3;
};
} // namespace ox::shooter
