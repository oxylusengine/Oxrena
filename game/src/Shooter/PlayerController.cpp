#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec2.hpp>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/PlayerController.hpp"

namespace ox::shooter {
constexpr auto SENSITIVITY = 0.0022f;
constexpr auto PITCH_LIMIT_DEGREES = 89.0f;
// Quake III Arena movement (bg_pmove.c) at 40 units per meter: g_speed 320, pm_accelerate 10, pm_airaccelerate 1,
// pm_friction 6, pm_stopspeed 100, JUMP_VELOCITY 270, g_gravity 800 (ARENA_GRAVITY)
constexpr auto RUN_SPEED = 8.0f;
constexpr auto GROUND_ACCELERATION = 10.0f;
constexpr auto GROUND_FRICTION = 6.0f;
constexpr auto STOP_SPEED = 2.5f;
constexpr auto AIR_ACCELERATION = 1.0f;
constexpr auto JUMP_SPEED = 6.75f;
constexpr auto JUMP_COOLDOWN = 0.05f;
// a wheel tick is a single frame, so it counts as holding jump this long
constexpr auto JUMP_BUFFER_TIME = 0.1f;
constexpr auto LAUNCH_GRACE_TIME = 0.25f;
constexpr auto MAX_SPEED = 50.0f;
constexpr auto EYE_HEIGHT = 1.62f;
constexpr auto CAPSULE_CYLINDER_HEIGHT = 1.12f;
constexpr auto CAPSULE_RADIUS = 0.3f;
constexpr auto BOB_FREQUENCY = 1.7f;
constexpr auto BOB_BLEND_RATE = 8.0f;
constexpr auto BOB_SIDE_AMPLITUDE = 0.012f;
constexpr auto BOB_UP_AMPLITUDE = 0.016f;
constexpr auto LANDING_MIN_SPEED = 2.5f;
constexpr auto LANDING_DIP_PER_SPEED = 0.012f;
constexpr auto LANDING_DIP_MAX = 0.14f;
constexpr auto LANDING_RECOVERY = 8.0f;

static auto apply_friction(glm::vec2 velocity, f32 dt) -> glm::vec2 {
  const auto speed = glm::length(velocity);
  if (speed < 1.0e-4f) {
    return glm::vec2(0.0f);
  }

  const auto drop = std::max(speed, STOP_SPEED) * GROUND_FRICTION * dt;
  return velocity * (std::max(speed - drop, 0.0f) / speed);
}

// PM_Accelerate, the q2 style branch Quake 3 ships with: only the velocity projected on the wish direction is
// capped at `wish_speed`. Velocity off that direction is never clamped, which is what strafe jumping exploits
static auto accelerate(glm::vec2 velocity, glm::vec2 wish_direction, f32 wish_speed, f32 acceleration, f32 dt)
  -> glm::vec2 {
  const auto add_speed = wish_speed - glm::dot(velocity, wish_direction);
  if (add_speed <= 0.0f) {
    return velocity;
  }

  const auto accel_speed = std::min(acceleration * dt * wish_speed, add_speed);
  return velocity + wish_direction * accel_speed;
}

// PM_AirMove: no ground friction, the full 320 wish speed and pm_airaccelerate. With W held plus a strafe key and
// the view turning toward it, the wish direction leads the velocity by a large angle, the projection stays well
// under 320 and every frame adds speed
static auto air_accelerate(glm::vec2 velocity, glm::vec2 wish_direction, f32 wish_speed, f32 dt) -> glm::vec2 {
  return accelerate(velocity, wish_direction, wish_speed, AIR_ACCELERATION, dt);
}

struct MovementStep {
  glm::vec2 horizontal = {};
  f32 vertical = 0.0f;
  bool is_jumping = false;
};

// PmoveSingle's walk/air dispatch. PM_CheckJump runs first: jump needs the button down and PMF_JUMP_HELD clear, so
// every hop needs a fresh press, but a press made in the air and held through the landing jumps on the landing frame.
// A jump turns the frame into PM_AirMove, which applies no ground friction, so the hop keeps all its speed
static auto player_physics_update(
  PlayerController& player,
  glm::vec2 horizontal,
  f32 vertical,
  glm::vec2 wish_direction,
  f32 wish_speed,
  bool is_jump_down,
  f32 dt
) -> MovementStep {
  if (!is_jump_down) {
    player.is_jump_latched = false;
  }

  const auto is_jumping = is_jump_down && !player.is_jump_latched && player.is_grounded &&
                          player.jump_cooldown <= 0.0f;
  if (is_jumping) {
    vertical = JUMP_SPEED;
    player.is_jump_latched = true;
    player.jump_cooldown = JUMP_COOLDOWN;
    player.jump_buffer = 0.0f;
  }

  const auto is_moving = wish_speed > 0.0f;
  if (player.is_grounded && !is_jumping) {
    horizontal = apply_friction(horizontal, dt);
    if (is_moving) {
      horizontal = accelerate(horizontal, wish_direction, wish_speed, GROUND_ACCELERATION, dt);
    }
  } else if (is_moving) {
    horizontal = air_accelerate(horizontal, wish_direction, wish_speed, dt);
  }

  // a safety net far above any reachable bhop speed, not a gameplay limit
  const auto horizontal_speed = glm::length(horizontal);
  if (horizontal_speed > MAX_SPEED) {
    horizontal *= MAX_SPEED / horizontal_speed;
  }

  return MovementStep{.horizontal = horizontal, .vertical = vertical, .is_jumping = is_jumping};
}

static auto track_landing(PlayerController& player, f32 dt) -> void {
  player.landing_impact = 0.0f;
  if (player.is_grounded && !player.was_grounded && player.last_vertical_speed < -LANDING_MIN_SPEED) {
    player.landing_dip = std::min(-player.last_vertical_speed * LANDING_DIP_PER_SPEED, LANDING_DIP_MAX);
    player.landing_impact = player.landing_dip / LANDING_DIP_MAX;
  }

  player.landing_dip *= std::exp(-LANDING_RECOVERY * dt);
  player.was_grounded = player.is_grounded;
  player.last_vertical_speed = character_velocity(player.entity).y;
}

auto PlayerController::spawn(this PlayerController& self, Scene& scene, glm::vec3 position, f32 spawn_yaw) -> void {
  self.entity = scene.create_entity("player", true);
  self.entity.set<TransformComponent>({.position = position, .rotation = yaw_rotation(spawn_yaw)});

  auto controller = CharacterControllerComponent{};
  controller.character_height_standing = CAPSULE_CYLINDER_HEIGHT;
  controller.character_radius_standing = CAPSULE_RADIUS;
  controller.interpolation = true;
  self.entity.set<CharacterControllerComponent>(controller);

  self.yaw = spawn_yaw;
  self.pitch = 0.0f;
}

auto PlayerController::respawn(this PlayerController& self, const Scene& scene, glm::vec3 position, f32 spawn_yaw)
  -> void {
  teleport_character(scene, self.entity, position, spawn_yaw);
  self.yaw = spawn_yaw;
  self.pitch = 0.0f;
  self.speed = 0.0f;
  self.jump_cooldown = 0.0f;
  self.jump_buffer = 0.0f;
  self.launch_grace = 0.0f;
  self.bob_amount = 0.0f;
  self.landing_dip = 0.0f;
  self.last_vertical_speed = 0.0f;
}

auto PlayerController::set_sensitivity(this PlayerController& self, f32 multiplier) -> void {
  self.sensitivity_multiplier = multiplier;
}

auto PlayerController::turn(this PlayerController& self, glm::vec2 mouse_delta) -> void {
  const auto limit = glm::radians(PITCH_LIMIT_DEGREES);
  const auto sensitivity = SENSITIVITY * self.sensitivity_multiplier;
  self.yaw = wrap_angle(self.yaw - mouse_delta.x * sensitivity);
  self.pitch = glm::clamp(self.pitch - mouse_delta.y * sensitivity, -limit, limit);
}

auto PlayerController::move(this PlayerController& self, const Scene& scene, const PlayerInput& input, f32 dt)
  -> void {
  self.jump_cooldown = std::max(self.jump_cooldown - dt, 0.0f);
  self.launch_grace = std::max(self.launch_grace - dt, 0.0f);
  self.is_grounded = character_is_grounded(self.entity) && self.launch_grace <= 0.0f;
  track_landing(self, dt);

  auto wish = yaw_forward(self.yaw) * input.move.y + yaw_right(self.yaw) * input.move.x;
  const auto is_moving = glm::dot(wish, wish) > 1.0e-4f;
  if (is_moving) {
    wish = glm::normalize(wish);
  }

  const auto wish_direction = glm::vec2(wish.x, wish.z);
  const auto wish_speed = is_moving ? RUN_SPEED : 0.0f;

  if (input.is_jump_tapped) {
    self.jump_buffer = JUMP_BUFFER_TIME;
  } else {
    self.jump_buffer = std::max(self.jump_buffer - dt, 0.0f);
  }

  const auto velocity = character_velocity(self.entity);
  const auto step = player_physics_update(
    self,
    glm::vec2(velocity.x, velocity.z),
    velocity.y,
    wish_direction,
    wish_speed,
    input.is_jump_held || self.jump_buffer > 0.0f,
    dt
  );
  self.has_jumped = step.is_jumping;

  set_character_velocity(self.entity, glm::vec3(step.horizontal.x, step.vertical, step.horizontal.y));
  self.speed = glm::length(step.horizontal);
  set_character_yaw(scene, self.entity, self.yaw);

  const auto bob_target = self.is_grounded && is_moving ? self.speed / RUN_SPEED : 0.0f;
  self.bob_amount = move_toward(self.bob_amount, bob_target, BOB_BLEND_RATE * dt);
  self.bob_phase += dt * self.speed * BOB_FREQUENCY;
}

auto PlayerController::notify_launched(this PlayerController& self) -> void { self.launch_grace = LAUNCH_GRACE_TIME; }

auto PlayerController::hold_still(this PlayerController& self, const Scene& scene, f32 dt) -> void {
  self.launch_grace = std::max(self.launch_grace - dt, 0.0f);
  self.is_grounded = character_is_grounded(self.entity) && self.launch_grace <= 0.0f;
  track_landing(self, dt);
  self.has_jumped = false;
  self.speed = 0.0f;
  self.bob_amount = move_toward(self.bob_amount, 0.0f, BOB_BLEND_RATE * dt);
  if (self.is_grounded) {
    const auto velocity = character_velocity(self.entity);
    const auto horizontal = apply_friction(glm::vec2(velocity.x, velocity.z), dt);
    set_character_velocity(self.entity, glm::vec3(horizontal.x, velocity.y, horizontal.y));
  }

  set_character_yaw(scene, self.entity, self.yaw);
}

auto PlayerController::foot_position(this const PlayerController& self) -> glm::vec3 {
  const auto* transform = self.entity.try_get<TransformComponent>();
  return transform != nullptr ? transform->position : glm::vec3(0.0f);
}

auto PlayerController::eye_position(this const PlayerController& self) -> glm::vec3 {
  return self.foot_position() + glm::vec3(0.0f, EYE_HEIGHT, 0.0f);
}

auto PlayerController::bob_offset(this const PlayerController& self) -> glm::vec2 {
  return glm::vec2(
    std::cos(self.bob_phase) * BOB_SIDE_AMPLITUDE * self.bob_amount,
    std::sin(self.bob_phase * 2.0f) * BOB_UP_AMPLITUDE * self.bob_amount
  );
}
} // namespace ox::shooter
