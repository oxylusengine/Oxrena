#pragma once

#include <array>
#include <glm/vec3.hpp>
#include <string_view>

#include "Core/Types.hpp"
#include "Shooter/Arsenal.hpp"

namespace ox::shooter {
// Magazine: a firearm with a clip, the reload key swaps it. HeatSink: an arena weapon fed from a shared ammo pool,
// it has nothing to reload, firing builds heat and the reload key vents it instead
enum class WeaponClass : u8 { Magazine, HeatSink };

// how a heat sink weapon looks while it sheds heat, each matches what the weapon is made of
enum class VentStyle : u8 {
  None,
  // the maw's jaws gape and purge bile-hot vapour
  JawPurge,
  // the launcher tips its muzzle up and blows the amber core's heat out of the barrel
  CorePurge,
  // the needle's magnetic rings spin down, the barrel dips while the field collapses
  CoilSpinDown,
  // the tendril rolls aside and vents the storm through its prongs
  ThermalVent,
  // the nova caster bleeds ionised plasma off its emitter, the barrel rises and the fins flare
  PlasmaBleed,
};

enum class HeatState : u8 {
  Ready,
  // a vent the player asked for, cut short of a full cool down but quick
  Venting,
  // the sink filled up, a longer forced vent the player can't skip
  Overheated,
};

struct HeatProfile {
  // fraction of the sink one shot fills, 1.0 is full
  f32 heat_per_shot = 0.0f;
  // passive cooling while ready, sink fractions per second
  f32 cooling_rate = 0.0f;
  f32 manual_vent_time = 0.6f;
  f32 overheat_vent_time = 1.6f;
  VentStyle style = VentStyle::None;
  std::string_view vent_label = {};
};

// camera space offset and angles the viewmodel takes on top of its hip pose while venting
struct VentPose {
  glm::vec3 offset = {};
  f32 pitch = 0.0f;
  f32 roll = 0.0f;
};

constexpr auto DRUM_SIZE = 6;
constexpr auto DRUM_RELOAD_TIME = 1.2f;

auto vent_pose(VentStyle style, f32 progress, f32 time) -> VentPose;
auto weapon_class(WeaponKind kind) -> WeaponClass;
auto heat_profile(WeaponKind kind) -> const HeatProfile&;

struct HeatSink {
  f32 heat = 0.0f;
  HeatState state = HeatState::Ready;
  f32 vent_remaining = 0.0f;
  f32 vent_duration = 0.0f;
  // the heat the vent started from, it drains linearly to zero over the vent
  f32 vent_start_heat = 0.0f;

  auto is_venting(this const HeatSink& self) -> bool { return self.state != HeatState::Ready; }
  // 0 when the vent starts, 1 when it ends
  auto vent_progress(this const HeatSink& self) -> f32;
};

enum class ReloadResult : u8 {
  Ignored,
  // a magazine weapon: the caller runs its reload
  Reload,
  // a heat sink weapon started venting
  Vent,
};

// the grave mortar's revolving drum, it is fed from the arsenal's pool for the whole reload
struct Drum {
  i32 rounds = 0;
  f32 reload_remaining = 0.0f;
  // the first fill happens for free when the weapon is picked up
  bool is_primed = false;

  auto is_reloading(this const Drum& self) -> bool { return self.reload_remaining > 0.0f; }
  // 0 when the reload starts, 1 when it ends
  auto reload_progress(this const Drum& self) -> f32;
};

// the local player's weapon rules on top of `Weapon` (the repeater's clip) and `Arsenal` (the arena pool)
struct WeaponSystem {
  std::array<HeatSink, WEAPON_COUNT> sinks = {};
  Drum drum = {};

  auto reset(this WeaponSystem& self) -> void;
  // what the reload key does for `kind`: a magazine reloads, a heat sink vents when it holds any heat. `pool_ammo` is
  // what the arsenal holds for the drum weapon, which only reloads when that has something to give
  auto request_reload(this WeaponSystem& self, WeaponKind kind, i32 pool_ammo = 0) -> ReloadResult;
  // false while the weapon's sink is venting
  auto can_fire(this const WeaponSystem& self, WeaponKind kind) -> bool;
  // true when this shot overheated the weapon
  auto on_fired(this WeaponSystem& self, WeaponKind kind) -> bool;
  // cools every sink, including the ones not in hand, and finishes vents; true when the current weapon finished one
  auto update(this WeaponSystem& self, f32 dt, WeaponKind current) -> bool;
  auto sink(this const WeaponSystem& self, WeaponKind kind) -> const HeatSink&;
  // fills the drum from the pool once the weapon is owned, and finishes a running reload
  auto update_drum(this WeaponSystem& self, f32 dt, Arsenal& arsenal) -> void;
  auto cancel_drum_reload(this WeaponSystem& self) -> void;
};
} // namespace ox::shooter
