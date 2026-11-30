#include <chrono>
#include <cmath>
#include <glm/common.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include "Asset/AssetManager.hpp"
#include "Asset/Material.hpp"
#include "Core/App.hpp"
#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/ItemAnimationSystem.hpp"

namespace ox::shooter {
constexpr auto HIDDEN_Y = -500.0f;

constexpr auto HEARTBEAT_BPM = 70.0f;
constexpr auto LUB_CENTER = 0.05f;
constexpr auto LUB_WIDTH = 0.04f;
constexpr auto LUB_STRENGTH = 1.0f;
constexpr auto DUB_CENTER = 0.28f;
constexpr auto DUB_WIDTH = 0.05f;
constexpr auto DUB_STRENGTH = 0.7f;

constexpr auto HEART_SCALE_AMPLITUDE = 0.12f;
constexpr auto STRONG_HEARTBEAT_GAIN = 1.5f;
constexpr auto LIGHT_REST_FRACTION = 0.5f;

constexpr auto VITAL_COLOR = glm::vec3(1.0f, 0.08f, 0.06f);
constexpr auto VITAL_EMISSIVE_MIN = 2.5f;
constexpr auto VITAL_EMISSIVE_MAX = 8.0f;

constexpr auto VEIN_COLOR = glm::vec3(1.0f, 0.35f, 0.08f);
constexpr auto VEIN_EMISSIVE_MIN = 4.0f;
constexpr auto VEIN_EMISSIVE_MAX = 9.0f;
constexpr auto VEIN_BREATH_HZ = 0.4f;

static auto item_time() -> f32 {
  static const auto start = std::chrono::steady_clock::now();
  return std::chrono::duration<f32>(std::chrono::steady_clock::now() - start).count();
}

static auto gaussian_beat(f32 phase, f32 center, f32 width) -> f32 {
  auto delta = phase - center;
  delta -= std::round(delta);
  const auto x = delta / width;
  return std::exp(-x * x);
}

static auto heartbeat(f32 time) -> f32 {
  const auto cycle = time * HEARTBEAT_BPM / 60.0f;
  const auto phase = cycle - std::floor(cycle);
  const auto lub = gaussian_beat(phase, LUB_CENTER, LUB_WIDTH) * LUB_STRENGTH;
  const auto dub = gaussian_beat(phase, DUB_CENTER, DUB_WIDTH) * DUB_STRENGTH;
  return glm::clamp(lub + dub, 0.0f, 1.0f);
}

static auto breath(f32 time) -> f32 { return 0.5f + 0.5f * std::sin(glm::two_pi<f32>() * VEIN_BREATH_HZ * time); }

static auto is_heartbeat(ItemPulse pulse) -> bool {
  return pulse == ItemPulse::Heartbeat || pulse == ItemPulse::StrongHeartbeat;
}

static auto set_emissive(const UUID& uuid, glm::vec3 emissive) -> void {
  auto& asset_man = App::mod<AssetManager>();

  auto material = Material{};
  {
    const auto guard = asset_man.get_material(uuid);
    if (!guard) {
      return;
    }

    material = guard.copy();
  }

  material.emissive_color = emissive;
  asset_man.set_material(uuid, material);
}

static auto set_uniform_scale(flecs::entity entity, f32 scale) -> void {
  auto* transform = entity.try_get_mut<TransformComponent>();
  if (transform == nullptr) {
    return;
  }

  transform->scale = glm::vec3(scale);
  entity.modified<TransformComponent>();
}

static auto set_light_intensity(flecs::entity light, f32 intensity) -> void {
  if (!light.is_valid()) {
    return;
  }

  if (auto* component = light.try_get_mut<LightComponent>()) {
    component->intensity = intensity;
  }
}

auto animate_item(flecs::entity visual) -> void {
  auto* item = visual.try_get_mut<ItemAnimationComponent>();
  if (item == nullptr) {
    return;
  }

  const auto time = item_time();
  item->is_visible = true;

  const auto bob = std::sin(glm::two_pi<f32>() * item->bob_rate * time + item->phase) * item->bob_amplitude;
  set_transform(
    visual,
    glm::vec3(0.0f, item->base_height + bob, 0.0f),
    yaw_rotation(item->spin_rate * time + item->phase)
  );

  const auto beat = heartbeat(time);
  if (is_heartbeat(item->pulse)) {
    const auto gain = item->pulse == ItemPulse::StrongHeartbeat ? STRONG_HEARTBEAT_GAIN : 1.0f;
    const auto scale = 1.0f + HEART_SCALE_AMPLITUDE * gain * beat;
    for (const auto part : item->pulse_parts) {
      set_uniform_scale(part, scale);
    }

    set_light_intensity(item->light, item->light_intensity * glm::mix(LIGHT_REST_FRACTION, 1.0f, beat));
  }

  for (const auto& mote : item->motes) {
    const auto angle = mote.orbit_speed * time + mote.phase;
    const auto drift = std::sin(mote.drift_rate * time + mote.phase * 2.0f) * mote.drift_amplitude;
    const auto orbit = glm::vec3(std::cos(angle) * mote.radius, 0.0f, std::sin(angle) * mote.radius);
    set_transform(mote.entity, mote.tilt * orbit + glm::vec3(0.0f, drift, 0.0f), mote.tilt);
  }
}

auto hide_item(flecs::entity visual) -> void {
  auto* item = visual.try_get_mut<ItemAnimationComponent>();
  if (item != nullptr) {
    item->is_visible = false;
    set_light_intensity(item->light, 0.0f);
  }

  set_transform(visual, glm::vec3(0.0f, HIDDEN_Y, 0.0f), glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f));
}

auto update_item_materials(Scene& scene) -> void {
  ZoneScoped;

  auto vital = UUID{};
  auto vein = UUID{};
  scene.world.each([&vital, &vein](ItemAnimationComponent& item) -> void {
    if (!item.is_visible || !item.pulse_material) {
      return;
    }

    if (is_heartbeat(item.pulse)) {
      vital = item.pulse_material;
    } else if (item.pulse == ItemPulse::SlowGlow) {
      vein = item.pulse_material;
    }
  });

  const auto time = item_time();
  if (vital) {
    set_emissive(vital, VITAL_COLOR * glm::mix(VITAL_EMISSIVE_MIN, VITAL_EMISSIVE_MAX, heartbeat(time)));
  }

  if (vein) {
    set_emissive(vein, VEIN_COLOR * glm::mix(VEIN_EMISSIVE_MIN, VEIN_EMISSIVE_MAX, breath(time)));
  }
}
} // namespace ox::shooter
