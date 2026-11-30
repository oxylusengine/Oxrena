#pragma once

// clang-format off
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyID.h>
#include <Jolt/Physics/Character/Character.h>
// clang-format on

#include <flecs.h>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <random>

#include "Core/Option.hpp"
#include "Core/Types.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
struct RayHit {
  flecs::entity entity = {};
  glm::vec3 point = {};
  glm::vec3 normal = {};
  f32 distance = 0.0f;
};

struct Health {
  f32 current = 100.0f;
  f32 max = 100.0f;
  f32 armor = 0.0f;
  f32 armor_max = 200.0f;
  f64 last_damage_time = -100.0;
  f64 protected_until = -1.0;
  bool is_dead = false;
};

struct Rng {
  std::mt19937 engine = std::mt19937(std::random_device{}());

  auto range(this Rng& self, f32 low, f32 high) -> f32 {
    return std::uniform_real_distribution<f32>(low, high)(self.engine);
  }

  auto range_int(this Rng& self, i32 low, i32 high) -> i32 {
    return std::uniform_int_distribution<i32>(low, high)(self.engine);
  }
};

auto raycast(const Scene& scene, glm::vec3 origin, glm::vec3 direction, f32 max_distance, JPH::BodyID ignore)
  -> option<RayHit>;
auto raycast_static(const Scene& scene, glm::vec3 origin, glm::vec3 direction, f32 max_distance) -> option<RayHit>;

auto apply_damage(Health& health, f32 amount, f64 now) -> bool;
auto update_regen(Health& health, f32 dt, f64 now) -> void;
auto reset_health(Health& health) -> void;
auto grant_protection(Health& health, f64 now) -> void;
auto end_protection(Health& health) -> void;
auto is_protected(const Health& health, f64 now) -> bool;
// 1.0 right after the grant, 0.0 once it ran out
auto protection_fraction(const Health& health, f64 now) -> f32;
auto is_headshot(f32 height_above_foot) -> bool;
auto hit_damage(f32 base_damage, f32 height_above_foot) -> f32;

auto yaw_forward(f32 yaw) -> glm::vec3;
auto yaw_right(f32 yaw) -> glm::vec3;
auto yaw_rotation(f32 yaw) -> glm::quat;
auto view_rotation(f32 yaw, f32 pitch) -> glm::quat;
auto rotation_between(glm::vec3 from, glm::vec3 to) -> glm::quat;
auto spread_direction(glm::vec3 direction, f32 half_angle_degrees, Rng& rng) -> glm::vec3;
auto wrap_angle(f32 angle) -> f32;
auto move_toward(f32 value, f32 target, f32 max_delta) -> f32;

auto set_transform(flecs::entity entity, glm::vec3 position, const glm::quat& rotation) -> void;

auto character_of(flecs::entity entity) -> JPH::Character*;
auto character_body(flecs::entity entity) -> JPH::BodyID;
auto character_position(flecs::entity entity) -> glm::vec3;
auto character_velocity(flecs::entity entity) -> glm::vec3;
auto character_is_grounded(flecs::entity entity) -> bool;
auto set_character_velocity(flecs::entity entity, glm::vec3 velocity) -> void;
auto push_character(flecs::entity entity, glm::vec3 direction, f32 speed) -> void;
// moves the horizontal velocity toward `target_velocity`, a positive `jump_speed` also launches the character
auto drive_character(flecs::entity entity, glm::vec2 target_velocity, f32 acceleration, f32 dt, f32 jump_speed = 0.0f)
  -> glm::vec2;
auto set_character_yaw(const Scene& scene, flecs::entity entity, f32 yaw) -> void;
auto teleport_character(const Scene& scene, flecs::entity entity, glm::vec3 position, f32 yaw) -> void;
} // namespace ox::shooter
