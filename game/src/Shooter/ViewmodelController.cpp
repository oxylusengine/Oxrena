#include "Shooter/ViewmodelController.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "Animation/AnimationClip.hpp"
#include "Asset/AssetManager.hpp"
#include "Asset/Model.hpp"
#include "Core/App.hpp"
#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/Combat.hpp"
#include "Utils/Log.hpp"

namespace ox::shooter {
constexpr auto HIDDEN_Y = -500.0f;

// each weapon's hip pose, matched to the eye camera its viewmodel was framed for in Tools/blender (VIEWMODEL_EYES:
// offset = (-eye.x, -eye.z, eye.y))
static auto hip_offset(WeaponKind kind) -> glm::vec3 {
  switch (kind) {
    case WeaponKind::RocketLauncher : return {0.16f, -0.23f, -0.40f};
    case WeaponKind::Railgun        : return {0.14f, -0.19f, -0.36f};
    case WeaponKind::Shotgun        : return {0.15f, -0.23f, -0.38f};
    case WeaponKind::LightningGun   : return {0.15f, -0.21f, -0.38f};
    case WeaponKind::GrenadeLauncher: return {0.16f, -0.23f, -0.38f};
    case WeaponKind::PlasmaGun      : return {0.15f, -0.21f, -0.36f};
    default                         : return {0.14f, -0.17f, -0.30f};
  }
}

constexpr auto HIP_YAW = 0.05f;
constexpr auto BOB_SCALE = 0.6f;
constexpr auto SWITCH_DROP = 0.25f;

constexpr auto IDLE_BLEND = 0.12f;
constexpr auto FIRE_BLEND = 0.03f;
constexpr auto RELOAD_BLEND = 0.08f;

constexpr auto BREATH_SWAY_X = 0.0015f;
constexpr auto BREATH_SWAY_X_HZ = 0.25f;
constexpr auto BREATH_SWAY_Y = 0.002f;
constexpr auto BREATH_SWAY_Y_HZ = 0.5f;
constexpr auto BREATH_ROLL = 0.004f;
constexpr auto BREATH_ROLL_HZ = 0.2f;
constexpr auto BREATH_MOVING_SCALE = 0.3f;
constexpr auto BREATH_REFERENCE_SPEED = 6.0f;

constexpr auto LAG_STIFFNESS = 90.0f;
constexpr auto LAG_DAMPING_RATIO = 0.75f;
constexpr auto LAG_SCALE = 0.0035f;
constexpr auto LAG_MAX = 0.05f;
constexpr auto ACCELERATION_SMOOTHING_TIME = 0.04f;

constexpr auto LOOK_STIFFNESS = 90.0f;
constexpr auto LOOK_DAMPING_RATIO = 0.75f;
constexpr auto LOOK_SCALE = 0.012f;
constexpr auto LOOK_MAX = 0.06f;

constexpr auto RECOIL_STIFFNESS = 420.0f;
constexpr auto RECOIL_DAMPING_RATIO = 0.6f;
constexpr auto RECOIL_IMPULSE_BACK = 0.8f;
constexpr auto RECOIL_IMPULSE_PITCH = 1.2f;
constexpr auto RECOIL_MAX_BACK = 0.08f;
constexpr auto RECOIL_MAX_PITCH = 0.12f;
constexpr auto RECOIL_RIFLE_SCALE = 1.0f;
constexpr auto RECOIL_LAUNCHER_SCALE = 1.8f;
constexpr auto RECOIL_NEEDLE_SCALE = 1.4f;
constexpr auto RECOIL_MAW_SCALE = 2.0f;
constexpr auto RECOIL_TENDRIL_SCALE = 0.25f;
constexpr auto RECOIL_MORTAR_SCALE = 1.7f;
constexpr auto RECOIL_NOVA_SCALE = 0.35f;

constexpr auto SPRING_MAX_STEP = 1.0f / 240.0f;
constexpr auto MAX_FRAME_TIME = 0.1f;
constexpr auto MIN_FRAME_TIME = 1.0e-4f;

static auto imported_for(WeaponKind kind) -> ImportedModel {
  switch (kind) {
    case WeaponKind::Rifle          : return ImportedModel::VmVoidRepeater;
    case WeaponKind::RocketLauncher : return ImportedModel::VmAbyssalLauncher;
    case WeaponKind::Railgun        : return ImportedModel::VmSingularityNeedle;
    case WeaponKind::Shotgun        : return ImportedModel::VmTheMaw;
    case WeaponKind::LightningGun   : return ImportedModel::VmStormTendril;
    case WeaponKind::GrenadeLauncher: return ImportedModel::VmGraveMortar;
    case WeaponKind::PlasmaGun      : return ImportedModel::VmNovaCaster;
    default                        : return ImportedModel::Count;
  }
}

static auto recoil_scale(WeaponKind kind) -> f32 {
  switch (kind) {
    case WeaponKind::RocketLauncher : return RECOIL_LAUNCHER_SCALE;
    case WeaponKind::Railgun        : return RECOIL_NEEDLE_SCALE;
    case WeaponKind::Shotgun        : return RECOIL_MAW_SCALE;
    case WeaponKind::LightningGun   : return RECOIL_TENDRIL_SCALE;
    case WeaponKind::GrenadeLauncher: return RECOIL_MORTAR_SCALE;
    case WeaponKind::PlasmaGun      : return RECOIL_NOVA_SCALE;
    default                        : return RECOIL_RIFLE_SCALE;
  }
}

static auto to_lower(std::string_view text) -> std::string {
  auto result = std::string(text);
  std::ranges::transform(result, result.begin(), [](unsigned char c) -> char {
    return static_cast<char>(std::tolower(c));
  });
  return result;
}

static auto find_animator(flecs::entity node) -> flecs::entity {
  if (node.has<AnimatorComponent>()) {
    return node;
  }

  auto found = flecs::entity{};
  node.children([&found](flecs::entity child) -> void {
    if (!found.is_valid()) {
      found = find_animator(child);
    }
  });

  return found;
}

static auto clamp_length(glm::vec3 value, f32 max_length) -> glm::vec3 {
  const auto length = glm::length(value);
  return length > max_length ? value * (max_length / length) : value;
}

static auto bind_clips(ViewmodelRig& rig, const UUID& model_uuid, std::string_view label) -> void {
  auto& asset_man = App::mod<AssetManager>();

  auto clips = std::vector<UUID>();
  if (const auto model = asset_man.get_model(model_uuid)) {
    clips = model->animations;
  }

  auto names = std::string();
  for (const auto& clip_uuid : clips) {
    const auto clip = asset_man.get_animation(clip_uuid);
    if (!clip) {
      continue;
    }

    names += (names.empty() ? "" : ", ") + clip->name + " (" + std::to_string(clip->duration) + " s)";

    const auto name = to_lower(clip->name);
    if (name.contains("idle")) {
      rig.idle = clip_uuid;
      rig.idle_duration = clip->duration;
    } else if (name.contains("fire")) {
      rig.fire = clip_uuid;
      rig.fire_duration = clip->duration;
    } else if (name.contains("reload")) {
      rig.reload = clip_uuid;
      rig.reload_duration = clip->duration;
    }
  }

  OX_LOG_INFO(
    "Viewmodel '{}': clips [{}], idle {}, fire {}, reload {}",
    label,
    names,
    static_cast<bool>(rig.idle),
    static_cast<bool>(rig.fire),
    static_cast<bool>(rig.reload)
  );
}

auto ViewmodelSpring::step(this ViewmodelSpring& self, glm::vec3 target, f32 stiffness, f32 damping_ratio, f32 dt)
  -> void {
  const auto damping = 2.0f * damping_ratio * std::sqrt(stiffness);
  const auto steps = std::max(1, static_cast<i32>(std::ceil(dt / SPRING_MAX_STEP)));
  const auto step_time = dt / static_cast<f32>(steps);
  for (i32 i = 0; i < steps; i++) {
    self.velocity += (stiffness * (target - self.position) - damping * self.velocity) * step_time;
    self.position += self.velocity * step_time;
  }
}

auto ViewmodelController::build(this ViewmodelController& self, Scene& scene, AssetLibrary& assets) -> void {
  self.scene = &scene;

  const auto identity = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  for (usize i = 0; i < WEAPON_COUNT; i++) {
    const auto kind = static_cast<WeaponKind>(i);
    const auto model = imported_for(kind);
    if (model == ImportedModel::Count || !assets.has_imported(model)) {
      continue;
    }

    auto rig = ViewmodelRig{};
    rig.root = assets.spawn_imported(
      scene, model, flecs::entity{}, glm::vec3(0.0f, HIDDEN_Y, 0.0f), identity, glm::vec3(1.0f), false
    );
    if (!rig.root.is_valid()) {
      continue;
    }

    rig.animator = find_animator(rig.root);
    if (!rig.animator.is_valid()) {
      OX_LOG_WARN("Viewmodel '{}' has no animator, it stays in its bind pose", weapon_stats(kind).name);
    } else {
      bind_clips(rig, assets.imported[static_cast<usize>(model)], weapon_stats(kind).name);
    }

    self.rigs[i] = rig;
  }
}

auto ViewmodelController::owns(this const ViewmodelController& self, WeaponKind kind) -> bool {
  return kind < WeaponKind::Count && self.rigs[static_cast<usize>(kind)].root.is_valid();
}

auto ViewmodelController::root(this const ViewmodelController& self, WeaponKind kind) -> flecs::entity {
  return self.owns(kind) ? self.rigs[static_cast<usize>(kind)].root : flecs::entity{};
}

auto ViewmodelController::reset(this ViewmodelController& self) -> void {
  self.active = WeaponKind::Count;
  self.is_reload_tracked = false;
  self.recoil = {};
  self.lag = {};
  self.look = {};
  self.acceleration = glm::vec3(0.0f);
  self.has_previous = false;
}

auto ViewmodelController::play(
  this ViewmodelController& self,
  ViewmodelRig& rig,
  ViewmodelState next,
  f32 blend_time,
  f32 speed,
  f32 start_time
) -> void {
  const auto& clip = next == ViewmodelState::Fire ? rig.fire : (next == ViewmodelState::Reload ? rig.reload : rig.idle);
  const auto clip_duration = next == ViewmodelState::Fire ? rig.fire_duration
                             : next == ViewmodelState::Reload ? rig.reload_duration
                                                              : rig.idle_duration;

  self.state = next;
  self.state_time = start_time;
  self.state_duration = next == ViewmodelState::Idle ? 0.0f : clip_duration / std::max(speed, 1.0e-3f);

  auto* animator = rig.animator.is_valid() ? rig.animator.try_get_mut<AnimatorComponent>() : nullptr;
  if (animator == nullptr || !clip) {
    return;
  }

  if (animator->clip_uuid.uuid() != clip) {
    auto handle = AssetHandle<AnimationClip>::acquire(clip);
    if (!handle.is_loaded()) {
      return;
    }

    animator->clip_uuid = std::move(handle);
  }

  animator->loop = next == ViewmodelState::Idle;
  animator->speed = speed;
  animator->blend_time = blend_time;
  animator->playing = true;
  rig.animator.modified<AnimatorComponent>();

  const auto it = self.scene->entity_to_animation_instance_map.find(rig.animator);
  if (it == self.scene->entity_to_animation_instance_map.end()) {
    return;
  }

  if (auto* instance = self.scene->animation_instances.slot(it->second)) {
    instance->current_time = start_time * speed;
    instance->pose_dirty = true;
  }
}

auto ViewmodelController::update(this ViewmodelController& self, const ViewmodelPose& pose) -> void {
  if (!self.owns(pose.kind)) {
    return;
  }

  auto& rig = self.rigs[static_cast<usize>(pose.kind)];
  const auto dt = glm::clamp(pose.dt, 0.0f, MAX_FRAME_TIME);
  self.time += dt;

  const auto is_switched = pose.kind != self.active;
  if (is_switched) {
    self.active = pose.kind;
    self.last_shot_count = pose.shot_count;
    self.is_reload_tracked = false;
    self.recoil = {};
    self.play(rig, ViewmodelState::Idle, 0.0f, 1.0f, 0.0f);
  }

  const auto is_shot = pose.shot_count != self.last_shot_count;
  self.last_shot_count = pose.shot_count;

  const auto is_reload_started = pose.is_reloading && !self.is_reload_tracked;
  self.is_reload_tracked = pose.is_reloading;

  if (is_reload_started && rig.reload) {
    const auto speed = rig.reload_duration / std::max(pose.reload_duration, 1.0e-3f);
    const auto start_time = glm::clamp(pose.reload_progress, 0.0f, 1.0f) * pose.reload_duration;
    self.play(rig, ViewmodelState::Reload, RELOAD_BLEND, speed, start_time);
  }

  if (is_shot) {
    if (rig.fire && self.state != ViewmodelState::Reload) {
      self.play(rig, ViewmodelState::Fire, FIRE_BLEND, 1.0f, 0.0f);
    }

    self.recoil.velocity += glm::vec3(RECOIL_IMPULSE_BACK, RECOIL_IMPULSE_PITCH, 0.0f) * recoil_scale(pose.kind);
  }

  self.state_time += dt;
  const auto is_clip_done = self.state != ViewmodelState::Idle && self.state_time >= self.state_duration;
  const auto is_reload_cut = self.state == ViewmodelState::Reload && !pose.is_reloading;
  if (is_clip_done || is_reload_cut) {
    self.play(rig, ViewmodelState::Idle, IDLE_BLEND, 1.0f, 0.0f);
  }

  if (self.has_previous && dt > MIN_FRAME_TIME) {
    const auto raw = (pose.velocity - self.previous_velocity) / dt;
    self.acceleration += (raw - self.acceleration) * (1.0f - std::exp(-dt / ACCELERATION_SMOOTHING_TIME));
  }

  auto angular_rate = glm::vec3(0.0f);
  if (self.has_previous && dt > MIN_FRAME_TIME) {
    auto delta = glm::inverse(self.previous_rotation) * pose.camera_rotation;
    if (delta.w < 0.0f) {
      delta = -delta;
    }

    angular_rate = 2.0f * glm::vec3(delta.x, delta.y, delta.z) / dt;
  }

  self.previous_velocity = pose.velocity;
  self.previous_rotation = pose.camera_rotation;
  self.has_previous = true;

  if (dt > 0.0f) {
    const auto local_acceleration = glm::inverse(pose.camera_rotation) * self.acceleration;
    const auto lag_target = clamp_length(-local_acceleration * LAG_SCALE, LAG_MAX);
    self.lag.step(lag_target, LAG_STIFFNESS, LAG_DAMPING_RATIO, dt);

    const auto look_target = glm::clamp(
      glm::vec3(-angular_rate.x, -angular_rate.y, 0.0f) * LOOK_SCALE, glm::vec3(-LOOK_MAX), glm::vec3(LOOK_MAX)
    );
    self.look.step(look_target, LOOK_STIFFNESS, LOOK_DAMPING_RATIO, dt);

    self.recoil.step(glm::vec3(0.0f), RECOIL_STIFFNESS, RECOIL_DAMPING_RATIO, dt);
    self.recoil.position.x = glm::clamp(self.recoil.position.x, -RECOIL_MAX_BACK, RECOIL_MAX_BACK);
    self.recoil.position.y = glm::clamp(self.recoil.position.y, -RECOIL_MAX_PITCH, RECOIL_MAX_PITCH);
  }

  const auto horizontal_speed = glm::length(glm::vec2(pose.velocity.x, pose.velocity.z));
  const auto is_walking = pose.is_grounded && horizontal_speed > 0.1f;
  const auto walk_blend = glm::clamp(horizontal_speed / BREATH_REFERENCE_SPEED, 0.0f, 1.0f);
  const auto breath_scale = is_walking ? glm::mix(1.0f, BREATH_MOVING_SCALE, walk_blend) : 1.0f;
  const auto tau = glm::two_pi<f32>();
  const auto breath_x = std::sin(tau * BREATH_SWAY_X_HZ * self.time) * BREATH_SWAY_X * breath_scale;
  const auto breath_y = std::sin(tau * BREATH_SWAY_Y_HZ * self.time + 1.1f) * BREATH_SWAY_Y * breath_scale;
  const auto breath_roll = std::sin(tau * BREATH_ROLL_HZ * self.time + 0.4f) * BREATH_ROLL * breath_scale;

  auto offset = hip_offset(pose.kind) + self.lag.position;
  offset.x += pose.bob.x * BOB_SCALE + breath_x;
  offset.y += pose.bob.y * BOB_SCALE + breath_y - SWITCH_DROP * glm::clamp(pose.switch_blend, 0.0f, 1.0f);
  offset.z += self.recoil.position.x;

  const auto vent = pose.is_venting ? vent_pose(pose.vent_style, pose.vent_progress, self.time) : VentPose{};
  offset += vent.offset;

  const auto x_axis = glm::vec3(1.0f, 0.0f, 0.0f);
  const auto y_axis = glm::vec3(0.0f, 1.0f, 0.0f);
  const auto z_axis = glm::vec3(0.0f, 0.0f, 1.0f);
  const auto rotation = glm::angleAxis(HIP_YAW, y_axis) * glm::angleAxis(self.look.position.y, y_axis) *
                        glm::angleAxis(self.look.position.x + self.recoil.position.y + vent.pitch, x_axis) *
                        glm::angleAxis(breath_roll + vent.roll, z_axis);

  set_transform(rig.root, pose.camera_position + pose.camera_rotation * offset, pose.camera_rotation * rotation);
}
} // namespace ox::shooter
