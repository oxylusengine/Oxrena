#pragma once

#include <flecs.h>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>

#include "Core/Types.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
struct PlayerInput {
  // x strafes right, y moves forward
  glm::vec2 move = {};
  bool is_jump_held = false;
  // mouse wheel down this frame
  bool is_jump_tapped = false;
};

struct PlayerController {
  flecs::entity entity = {};
  f32 sensitivity_multiplier = 1.0f;
  f32 yaw = 0.0f;
  f32 pitch = 0.0f;
  f32 speed = 0.0f;
  f32 jump_cooldown = 0.0f;
  f32 jump_buffer = 0.0f;
  // quake 3's PMF_JUMP_HELD: set by a jump, cleared once the jump button is up
  bool is_jump_latched = false;
  f32 launch_grace = 0.0f;
  f32 bob_phase = 0.0f;
  f32 bob_amount = 0.0f;
  f32 landing_dip = 0.0f;
  // set for one update when a fall ends, the game turns it into camera shake
  f32 landing_impact = 0.0f;
  f32 last_vertical_speed = 0.0f;
  bool was_grounded = true;
  bool is_grounded = true;
  bool has_jumped = false;

  auto spawn(this PlayerController& self, Scene& scene, glm::vec3 position, f32 spawn_yaw) -> void;
  auto respawn(this PlayerController& self, const Scene& scene, glm::vec3 position, f32 spawn_yaw) -> void;
  auto set_sensitivity(this PlayerController& self, f32 multiplier) -> void;
  auto turn(this PlayerController& self, glm::vec2 mouse_delta) -> void;
  auto move(this PlayerController& self, const Scene& scene, const PlayerInput& input, f32 dt) -> void;
  auto notify_launched(this PlayerController& self) -> void;
  auto hold_still(this PlayerController& self, const Scene& scene, f32 dt) -> void;
  auto foot_position(this const PlayerController& self) -> glm::vec3;
  auto eye_position(this const PlayerController& self) -> glm::vec3;
  // x is the shift along the camera's right, y along its up
  auto bob_offset(this const PlayerController& self) -> glm::vec2;
};
} // namespace ox::shooter
