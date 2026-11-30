#include "Shooter/WeaponSystem.hpp"

#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <glm/gtc/constants.hpp>

namespace ox::shooter {
// a manual vent on a nearly cold sink would only lock the weapon for nothing
constexpr auto MIN_VENT_HEAT = 0.05f;
// a short manual vent still has to read as an action
constexpr auto MIN_MANUAL_VENT_TIME = 0.35f;

auto vent_pose(VentStyle style, f32 progress, f32 time) -> VentPose {
  // eases in, holds through the middle and eases back, so the weapon never snaps
  const auto weight = std::pow(std::sin(glm::clamp(progress, 0.0f, 1.0f) * glm::pi<f32>()), 0.6f);
  switch (style) {
    case VentStyle::JawPurge:
      return {.offset = glm::vec3(0.0f, -0.03f, 0.02f) * weight, .pitch = 0.28f * weight, .roll = -0.12f * weight};
    case VentStyle::CorePurge:
      return {.offset = glm::vec3(0.02f, -0.05f, -0.01f) * weight, .pitch = 0.18f * weight, .roll = 0.1f * weight};
    case VentStyle::CoilSpinDown: {
      // the collapsing field shivers the barrel, fading as the rings settle
      const auto tremor = std::sin(time * 46.0f) * 0.004f * weight * (1.0f - progress);
      return {
        .offset = glm::vec3(tremor, -0.05f * weight, 0.02f * weight),
        .pitch = -0.2f * weight,
        .roll = 0.45f * weight,
      };
    }
    case VentStyle::ThermalVent:
      return {.offset = glm::vec3(0.02f, -0.04f, 0.01f) * weight, .pitch = 0.1f * weight, .roll = -0.62f * weight};
    case VentStyle::PlasmaBleed: {
      // a quick shiver rides on the lift while the plasma bleeds out
      const auto shimmer = std::sin(time * 38.0f) * 0.003f * weight;
      return {
        .offset = glm::vec3(shimmer, 0.015f * weight, 0.03f * weight),
        .pitch = 0.22f * weight,
        .roll = 0.3f * weight,
      };
    }
    case VentStyle::None: break;
  }

  return {};
}

auto weapon_class(WeaponKind kind) -> WeaponClass {
  return kind == WeaponKind::Rifle || kind == WeaponKind::GrenadeLauncher ? WeaponClass::Magazine
                                                                          : WeaponClass::HeatSink;
}

// tuned so the weapon's own fire rate never overheats it on its own, except the tendril held down for ~5 s:
// heat added per second at full cadence vs cooling per second
//   maw       0.30 / 0.9 s = 0.33/s  vs 0.36/s
//   launcher  0.26 / 0.8 s = 0.33/s  vs 0.30/s  (overheats after ~30 rockets in a row)
//   needle    0.42 / 1.5 s = 0.28/s  vs 0.26/s  (same, after a long streak)
//   tendril   0.02 / 0.05s = 0.40/s  vs 0.20/s  (5 s of continuous beam)
//   nova      0.052 / 0.1 s = 0.52/s  vs 0.32/s  (5 s of continuous fire)
auto heat_profile(WeaponKind kind) -> const HeatProfile& {
  static const auto table = std::array<HeatProfile, WEAPON_COUNT>{
    HeatProfile{},
    HeatProfile{
      .heat_per_shot = 0.30f,
      .cooling_rate = 0.36f,
      .manual_vent_time = 0.75f,
      .overheat_vent_time = 1.6f,
      .style = VentStyle::JawPurge,
      .vent_label = "PURGING",
    },
    HeatProfile{
      .heat_per_shot = 0.26f,
      .cooling_rate = 0.30f,
      .manual_vent_time = 0.8f,
      .overheat_vent_time = 1.8f,
      .style = VentStyle::CorePurge,
      .vent_label = "CORE PURGE",
    },
    HeatProfile{
      .heat_per_shot = 0.42f,
      .cooling_rate = 0.26f,
      .manual_vent_time = 0.9f,
      .overheat_vent_time = 2.0f,
      .style = VentStyle::CoilSpinDown,
      .vent_label = "COILS SPINNING DOWN",
    },
    HeatProfile{
      .heat_per_shot = 0.02f,
      .cooling_rate = 0.20f,
      .manual_vent_time = 0.7f,
      .overheat_vent_time = 1.5f,
      .style = VentStyle::ThermalVent,
      .vent_label = "VENTING",
    },
    HeatProfile{},
    HeatProfile{
      .heat_per_shot = 0.052f,
      .cooling_rate = 0.32f,
      .manual_vent_time = 0.7f,
      .overheat_vent_time = 1.6f,
      .style = VentStyle::PlasmaBleed,
      .vent_label = "PLASMA BLEED",
    },
  };

  return table[static_cast<usize>(kind)];
}

static auto begin_vent(HeatSink& sink, HeatState state, f32 duration) -> void {
  sink.state = state;
  sink.vent_duration = duration;
  sink.vent_remaining = duration;
  sink.vent_start_heat = sink.heat;
}

auto Drum::reload_progress(this const Drum& self) -> f32 {
  if (!self.is_reloading()) {
    return 0.0f;
  }

  return glm::clamp(1.0f - self.reload_remaining / DRUM_RELOAD_TIME, 0.0f, 1.0f);
}

auto HeatSink::vent_progress(this const HeatSink& self) -> f32 {
  if (!self.is_venting() || self.vent_duration <= 0.0f) {
    return 0.0f;
  }

  return glm::clamp(1.0f - self.vent_remaining / self.vent_duration, 0.0f, 1.0f);
}

auto WeaponSystem::reset(this WeaponSystem& self) -> void {
  self.sinks = {};
  self.drum = {};
}

auto WeaponSystem::request_reload(this WeaponSystem& self, WeaponKind kind, i32 pool_ammo) -> ReloadResult {
  if (kind == WeaponKind::GrenadeLauncher) {
    if (self.drum.is_reloading() || self.drum.rounds >= DRUM_SIZE || pool_ammo <= 0) {
      return ReloadResult::Ignored;
    }

    self.drum.reload_remaining = DRUM_RELOAD_TIME;
    return ReloadResult::Reload;
  }

  if (weapon_class(kind) == WeaponClass::Magazine) {
    return ReloadResult::Reload;
  }

  auto& sink = self.sinks[static_cast<usize>(kind)];
  if (sink.is_venting() || sink.heat < MIN_VENT_HEAT) {
    return ReloadResult::Ignored;
  }

  // a hotter sink takes longer to vent, still always faster than an overheat
  const auto& profile = heat_profile(kind);
  const auto duration = std::max(profile.manual_vent_time * sink.heat, MIN_MANUAL_VENT_TIME);
  begin_vent(sink, HeatState::Venting, duration);
  return ReloadResult::Vent;
}

auto WeaponSystem::can_fire(this const WeaponSystem& self, WeaponKind kind) -> bool {
  if (kind == WeaponKind::GrenadeLauncher) {
    return self.drum.rounds > 0 && !self.drum.is_reloading();
  }

  return weapon_class(kind) == WeaponClass::Magazine || !self.sinks[static_cast<usize>(kind)].is_venting();
}

auto WeaponSystem::on_fired(this WeaponSystem& self, WeaponKind kind) -> bool {
  if (kind == WeaponKind::GrenadeLauncher) {
    self.drum.rounds = std::max(self.drum.rounds - 1, 0);
    return false;
  }

  if (weapon_class(kind) == WeaponClass::Magazine) {
    return false;
  }

  auto& sink = self.sinks[static_cast<usize>(kind)];
  const auto& profile = heat_profile(kind);
  sink.heat = std::min(sink.heat + profile.heat_per_shot, 1.0f);
  if (sink.heat < 1.0f) {
    return false;
  }

  begin_vent(sink, HeatState::Overheated, profile.overheat_vent_time);
  return true;
}

auto WeaponSystem::update(this WeaponSystem& self, f32 dt, WeaponKind current) -> bool {
  auto is_current_done = false;
  for (usize i = 0; i < self.sinks.size(); i++) {
    const auto kind = static_cast<WeaponKind>(i);
    if (weapon_class(kind) == WeaponClass::Magazine) {
      continue;
    }

    auto& sink = self.sinks[i];
    if (!sink.is_venting()) {
      sink.heat = std::max(sink.heat - heat_profile(kind).cooling_rate * dt, 0.0f);
      continue;
    }

    sink.vent_remaining = std::max(sink.vent_remaining - dt, 0.0f);
    sink.heat = sink.vent_start_heat * (sink.vent_duration > 0.0f ? sink.vent_remaining / sink.vent_duration : 0.0f);
    if (sink.vent_remaining <= 0.0f) {
      sink.heat = 0.0f;
      sink.state = HeatState::Ready;
      is_current_done = is_current_done || kind == current;
    }
  }

  return is_current_done;
}

auto WeaponSystem::sink(this const WeaponSystem& self, WeaponKind kind) -> const HeatSink& {
  return self.sinks[static_cast<usize>(kind)];
}

auto WeaponSystem::update_drum(this WeaponSystem& self, f32 dt, Arsenal& arsenal) -> void {
  const auto index = static_cast<usize>(WeaponKind::GrenadeLauncher);
  if (!arsenal.is_owned[index]) {
    return;
  }

  const auto fill = [&self, &arsenal, index]() -> void {
    const auto taken = std::min(DRUM_SIZE - self.drum.rounds, arsenal.ammo[index]);
    self.drum.rounds += taken;
    arsenal.ammo[index] -= taken;
  };

  if (!self.drum.is_primed) {
    self.drum.is_primed = true;
    fill();
    return;
  }

  if (!self.drum.is_reloading()) {
    return;
  }

  self.drum.reload_remaining = std::max(self.drum.reload_remaining - dt, 0.0f);
  if (self.drum.reload_remaining <= 0.0f) {
    fill();
  }
}

auto WeaponSystem::cancel_drum_reload(this WeaponSystem& self) -> void { self.drum.reload_remaining = 0.0f; }
} // namespace ox::shooter
