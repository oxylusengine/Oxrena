#pragma once

#include <glm/vec3.hpp>
#include <memory>

#include "Core/Types.hpp"

namespace ox::shooter {
enum class HitSound : u8 { Body, Headshot, Kill, Count };

enum class GameSound : u8 {
  FireRepeater,
  FireMaw,
  FireLauncher,
  FireNeedle,
  FireTendril,
  Explosion,
  RocketFlight,
  Footstep,
  Jump,
  Land,
  JumpPad,
  SpeedPad,
  PickupHealth,
  PickupArmor,
  PickupWeapon,
  PickupMega,
  PowerupSpawn,
  Hurt,
  Death,
  Respawn,
  WeaponSwitch,
  EmptyClick,
  FireMortar,
  GrenadeBounce,
  FireNova,
  Count,
};

struct HitAudio {
  struct Impl;

  std::unique_ptr<Impl> impl;
  i32 combo = 0;
  f64 last_hit_time = -100.0;
  f64 last_played_time = -100.0;
  f32 sfx_volume = 1.0f;
  f32 master_volume = 1.0f;
  bool is_hit_sounds_enabled = true;

  HitAudio();
  HitAudio(HitAudio&&) noexcept;
  auto operator=(HitAudio&&) noexcept -> HitAudio&;
  ~HitAudio();

  auto init(this HitAudio& self) -> void;
  auto shutdown(this HitAudio& self) -> void;
  auto on_damage_dealt(this HitAudio& self, f32 damage, bool is_headshot, f64 now) -> void;
  auto on_player_kill(this HitAudio& self, f64 now) -> void;
  auto play(this HitAudio& self, GameSound sound, f32 volume = 1.0f, f32 pitch = 1.0f) -> void;
  auto play_at(this HitAudio& self, GameSound sound, glm::vec3 position, f32 volume = 1.0f, f32 pitch = 1.0f) -> void;
  auto set_master_volume(this HitAudio& self, f32 volume) -> void;
  auto set_sfx_volume(this HitAudio& self, f32 volume) -> void;
  auto set_hit_sounds_enabled(this HitAudio& self, bool is_enabled) -> void;
  auto set_listener(this HitAudio& self, glm::vec3 position, glm::vec3 forward) -> void;
};
} // namespace ox::shooter
