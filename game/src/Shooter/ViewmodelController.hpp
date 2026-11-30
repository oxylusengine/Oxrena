#pragma once

#include <array>
#include <flecs.h>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "Core/Types.hpp"
#include "Core/UUID.hpp"
#include "Shooter/Arsenal.hpp"
#include "Shooter/WeaponSystem.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
struct AssetLibrary;

struct ViewmodelPose {
  glm::vec3 camera_position = {};
  glm::quat camera_rotation = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  glm::vec2 bob = {};
  f32 kick_back = 0.0f;
  f32 reload_progress = 0.0f;
  f32 time = 0.0f;
  WeaponKind kind = WeaponKind::Rifle;
  // 1.0 right after a weapon switch, 0.0 once the new weapon is up
  f32 switch_blend = 0.0f;
  bool is_reloading = false;
  bool is_flash_visible = false;
  bool is_visible = true;

  f32 dt = 0.0f;
  glm::vec3 velocity = {};
  // grows by one per shot of any weapon
  u32 shot_count = 0;
  f32 reload_duration = 1.0f;
  bool is_grounded = true;
  // the heat sink vent of the weapon in hand, 0 to 1
  f32 vent_progress = 0.0f;
  VentStyle vent_style = VentStyle::None;
  bool is_venting = false;
};

enum class ViewmodelState : u8 { Idle, Fire, Reload };

struct ViewmodelSpring {
  glm::vec3 position = {};
  glm::vec3 velocity = {};

  auto step(this ViewmodelSpring& self, glm::vec3 target, f32 stiffness, f32 damping_ratio, f32 dt) -> void;
};

struct ViewmodelRig {
  flecs::entity root = {};
  flecs::entity animator = {};
  UUID idle = {};
  UUID fire = {};
  UUID reload = {};
  f32 idle_duration = 0.0f;
  f32 fire_duration = 0.0f;
  f32 reload_duration = 0.0f;
};

struct ViewmodelController {
  Scene* scene = nullptr;
  std::array<ViewmodelRig, WEAPON_COUNT> rigs = {};

  WeaponKind active = WeaponKind::Count;
  ViewmodelState state = ViewmodelState::Idle;
  f32 state_time = 0.0f;
  f32 state_duration = 0.0f;
  bool is_reload_tracked = false;
  u32 last_shot_count = 0;
  f32 time = 0.0f;

  ViewmodelSpring recoil = {};
  ViewmodelSpring lag = {};
  ViewmodelSpring look = {};
  glm::vec3 previous_velocity = {};
  glm::vec3 acceleration = {};
  glm::quat previous_rotation = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  bool has_previous = false;

  auto build(this ViewmodelController& self, Scene& scene, AssetLibrary& assets) -> void;
  auto owns(this const ViewmodelController& self, WeaponKind kind) -> bool;
  auto root(this const ViewmodelController& self, WeaponKind kind) -> flecs::entity;
  // forgets the motion state, call while the viewmodel is hidden
  auto reset(this ViewmodelController& self) -> void;
  auto update(this ViewmodelController& self, const ViewmodelPose& pose) -> void;
  auto play(
    this ViewmodelController& self,
    ViewmodelRig& rig,
    ViewmodelState next,
    f32 blend_time,
    f32 speed,
    f32 start_time
  ) -> void;
};
} // namespace ox::shooter
