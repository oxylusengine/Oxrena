// clang-format off
#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ObjectLayer.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/PhysicsSystem.h>
// clang-format on

#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <glm/exponential.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Combat.hpp"

namespace ox::shooter {
constexpr auto OVERHEAL_DECAY_RATE = 2.0f;
constexpr auto ARMOR_ABSORB = 0.66f;
constexpr auto PROTECTION_TIME = 2.0;
constexpr auto HEADSHOT_HEIGHT = 1.45f;
constexpr auto HEADSHOT_MULTIPLIER = 1.6f;

class IgnoreBodyFilter final : public JPH::BodyFilter {
public:
  explicit IgnoreBodyFilter(JPH::BodyID ignored) : ignored_(ignored) {}

  auto ShouldCollide(const JPH::BodyID& body) const -> bool override { return body != ignored_; }

private:
  JPH::BodyID ignored_ = {};
};

class StaticLayerFilter final : public JPH::ObjectLayerFilter {
public:
  auto ShouldCollide(JPH::ObjectLayer layer) const -> bool override { return layer == PhysicsLayers::NON_MOVING; }
};

static auto cast_ray(
  const Scene& scene,
  glm::vec3 origin,
  glm::vec3 direction,
  f32 max_distance,
  const JPH::ObjectLayerFilter& layer_filter,
  const JPH::BodyFilter& body_filter
) -> option<RayHit> {
  ZoneScoped;

  auto* physics = scene.get_physics_system();
  if (physics == nullptr || max_distance <= 0.0f || glm::dot(direction, direction) < 1.0e-8f) {
    return nullopt;
  }

  const auto unit = glm::normalize(direction);
  const auto cast = JPH::RRayCast(
    JPH::Vec3(origin.x, origin.y, origin.z),
    JPH::Vec3(unit.x * max_distance, unit.y * max_distance, unit.z * max_distance)
  );
  auto result = JPH::RayCastResult();
  if (!physics->GetNarrowPhaseQuery().CastRay(cast, result, {}, layer_filter, body_filter)) {
    return nullopt;
  }

  const auto point = cast.GetPointOnRay(result.mFraction);
  const auto lock = JPH::BodyLockRead(physics->GetBodyLockInterface(), result.mBodyID);
  if (!lock.Succeeded()) {
    return nullopt;
  }

  const auto& body = lock.GetBody();
  const auto normal = body.GetWorldSpaceSurfaceNormal(result.mSubShapeID2, point);
  return RayHit{
    .entity = scene.world.entity(static_cast<flecs::entity_t>(body.GetUserData())),
    .point = glm::vec3(point.GetX(), point.GetY(), point.GetZ()),
    .normal = glm::vec3(normal.GetX(), normal.GetY(), normal.GetZ()),
    .distance = result.mFraction * max_distance,
  };
}

auto raycast(const Scene& scene, glm::vec3 origin, glm::vec3 direction, f32 max_distance, JPH::BodyID ignore)
  -> option<RayHit> {
  return cast_ray(scene, origin, direction, max_distance, JPH::ObjectLayerFilter(), IgnoreBodyFilter(ignore));
}

auto raycast_static(const Scene& scene, glm::vec3 origin, glm::vec3 direction, f32 max_distance) -> option<RayHit> {
  return cast_ray(scene, origin, direction, max_distance, StaticLayerFilter(), JPH::BodyFilter());
}

auto apply_damage(Health& health, f32 amount, f64 now) -> bool {
  if (health.is_dead || is_protected(health, now)) {
    return false;
  }

  const auto absorbed = std::min(health.armor, amount * ARMOR_ABSORB);
  health.armor -= absorbed;
  health.current = std::max(health.current - (amount - absorbed), 0.0f);
  health.last_damage_time = now;
  if (health.current <= 0.0f) {
    health.is_dead = true;
    return true;
  }

  return false;
}

auto update_regen(Health& health, f32 dt, f64) -> void {
  if (!health.is_dead && health.current > health.max) {
    health.current = std::max(health.current - OVERHEAL_DECAY_RATE * dt, health.max);
  }
}

auto reset_health(Health& health) -> void {
  health.current = health.max;
  health.armor = 0.0f;
  health.last_damage_time = -100.0;
  health.protected_until = -1.0;
  health.is_dead = false;
}

auto grant_protection(Health& health, f64 now) -> void { health.protected_until = now + PROTECTION_TIME; }

auto end_protection(Health& health) -> void { health.protected_until = -1.0; }

auto is_protected(const Health& health, f64 now) -> bool { return now < health.protected_until; }

auto protection_fraction(const Health& health, f64 now) -> f32 {
  return glm::clamp(static_cast<f32>((health.protected_until - now) / PROTECTION_TIME), 0.0f, 1.0f);
}

auto is_headshot(f32 height_above_foot) -> bool { return height_above_foot > HEADSHOT_HEIGHT; }

auto hit_damage(f32 base_damage, f32 height_above_foot) -> f32 {
  return is_headshot(height_above_foot) ? base_damage * HEADSHOT_MULTIPLIER : base_damage;
}

auto yaw_forward(f32 yaw) -> glm::vec3 { return glm::vec3(-std::sin(yaw), 0.0f, -std::cos(yaw)); }

auto yaw_right(f32 yaw) -> glm::vec3 { return glm::vec3(std::cos(yaw), 0.0f, -std::sin(yaw)); }

auto yaw_rotation(f32 yaw) -> glm::quat { return glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f)); }

auto view_rotation(f32 yaw, f32 pitch) -> glm::quat {
  return yaw_rotation(yaw) * glm::angleAxis(pitch, glm::vec3(1.0f, 0.0f, 0.0f));
}

auto rotation_between(glm::vec3 from, glm::vec3 to) -> glm::quat {
  const auto cosine = glm::clamp(glm::dot(from, to), -1.0f, 1.0f);
  if (cosine > 0.9999f) {
    return glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  }

  if (cosine < -0.9999f) {
    return glm::angleAxis(glm::pi<f32>(), glm::vec3(1.0f, 0.0f, 0.0f));
  }

  return glm::angleAxis(std::acos(cosine), glm::normalize(glm::cross(from, to)));
}

auto spread_direction(glm::vec3 direction, f32 half_angle_degrees, Rng& rng) -> glm::vec3 {
  const auto forward = glm::normalize(direction);
  if (half_angle_degrees <= 0.0f) {
    return forward;
  }

  const auto reference = std::abs(forward.y) < 0.99f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
  const auto right = glm::normalize(glm::cross(forward, reference));
  const auto up = glm::cross(right, forward);

  const auto radius = std::tan(glm::radians(half_angle_degrees)) * std::sqrt(rng.range(0.0f, 1.0f));
  const auto theta = rng.range(0.0f, glm::two_pi<f32>());
  return glm::normalize(forward + right * (radius * std::cos(theta)) + up * (radius * std::sin(theta)));
}

auto wrap_angle(f32 angle) -> f32 {
  return angle - glm::two_pi<f32>() * std::floor((angle + glm::pi<f32>()) / glm::two_pi<f32>());
}

auto move_toward(f32 value, f32 target, f32 max_delta) -> f32 {
  if (std::abs(target - value) <= max_delta) {
    return target;
  }

  return value + (target > value ? max_delta : -max_delta);
}

auto set_transform(flecs::entity entity, glm::vec3 position, const glm::quat& rotation) -> void {
  auto* transform = entity.try_get_mut<TransformComponent>();
  if (transform == nullptr) {
    return;
  }

  transform->position = position;
  transform->rotation = rotation;
  entity.modified<TransformComponent>();
}

auto character_of(flecs::entity entity) -> JPH::Character* {
  const auto* controller = entity.try_get<CharacterControllerComponent>();
  return controller != nullptr ? static_cast<JPH::Character*>(controller->character) : nullptr;
}

auto character_body(flecs::entity entity) -> JPH::BodyID {
  const auto* character = character_of(entity);
  return character != nullptr ? character->GetBodyID() : JPH::BodyID();
}

auto character_position(flecs::entity entity) -> glm::vec3 {
  const auto* controller = entity.try_get<CharacterControllerComponent>();
  return controller != nullptr ? controller->translation : glm::vec3(0.0f);
}

auto character_velocity(flecs::entity entity) -> glm::vec3 {
  const auto* character = character_of(entity);
  if (character == nullptr) {
    return glm::vec3(0.0f);
  }

  const auto velocity = character->GetLinearVelocity();
  return glm::vec3(velocity.GetX(), velocity.GetY(), velocity.GetZ());
}

auto character_is_grounded(flecs::entity entity) -> bool {
  const auto* character = character_of(entity);
  return character != nullptr && character->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
}

auto set_character_velocity(flecs::entity entity, glm::vec3 velocity) -> void {
  auto* character = character_of(entity);
  if (character != nullptr) {
    character->SetLinearVelocity(JPH::Vec3(velocity.x, velocity.y, velocity.z));
  }
}

auto push_character(flecs::entity entity, glm::vec3 direction, f32 speed) -> void {
  if (glm::dot(direction, direction) < 1.0e-8f) {
    return;
  }

  set_character_velocity(entity, character_velocity(entity) + glm::normalize(direction) * speed);
}

auto drive_character(flecs::entity entity, glm::vec2 target_velocity, f32 acceleration, f32 dt, f32 jump_speed)
  -> glm::vec2 {
  auto* character = character_of(entity);
  if (character == nullptr) {
    return glm::vec2(0.0f);
  }

  const auto velocity = character->GetLinearVelocity();
  auto horizontal = glm::vec2(velocity.GetX(), velocity.GetZ());
  if (jump_speed <= 0.0f && character->GetGroundState() != JPH::CharacterBase::EGroundState::OnGround) {
    return horizontal;
  }

  const auto delta = target_velocity - horizontal;
  const auto length = glm::length(delta);
  const auto step = acceleration * dt;
  horizontal = length <= step ? target_velocity : horizontal + delta / length * step;

  const auto vertical = jump_speed > 0.0f ? jump_speed : velocity.GetY();
  character->SetLinearVelocity(JPH::Vec3(horizontal.x, vertical, horizontal.y));
  return horizontal;
}

auto set_character_yaw(const Scene& scene, flecs::entity entity, f32 yaw) -> void {
  const auto* character = character_of(entity);
  auto* physics = scene.get_physics_system();
  if (character == nullptr || physics == nullptr) {
    return;
  }

  const auto rotation = yaw_rotation(yaw);
  physics->GetBodyInterface().SetRotation(
    character->GetBodyID(),
    JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w),
    JPH::EActivation::DontActivate
  );
}

auto teleport_character(const Scene& scene, flecs::entity entity, glm::vec3 position, f32 yaw) -> void {
  auto* character = character_of(entity);
  auto* physics = scene.get_physics_system();
  if (character == nullptr || physics == nullptr) {
    return;
  }

  const auto rotation = yaw_rotation(yaw);
  character->SetPosition(JPH::Vec3(position.x, position.y, position.z));
  character->SetLinearVelocity(JPH::Vec3::sZero());
  physics->GetBodyInterface().SetRotation(
    character->GetBodyID(),
    JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w),
    JPH::EActivation::Activate
  );

  // snaps the interpolated pose instead of sliding from the old position
  if (auto* controller = entity.try_get_mut<CharacterControllerComponent>()) {
    controller->previous_translation = controller->translation = position;
    controller->previous_rotation = controller->rotation = rotation;
  }

  set_transform(entity, position, rotation);
}
} // namespace ox::shooter
