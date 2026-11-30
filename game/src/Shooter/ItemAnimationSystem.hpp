#pragma once

#include <ankerl/svector.h>
#include <flecs.h>
#include <glm/gtc/quaternion.hpp>

#include "Core/Types.hpp"
#include "Core/UUID.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
enum class ItemPulse : u8 { None, Heartbeat, StrongHeartbeat, SlowGlow };

struct ItemMote {
  flecs::entity entity = {};
  // orbit plane, the circle lies in the tilted xz plane
  glm::quat tilt = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  f32 radius = 0.5f;
  // radians per second
  f32 orbit_speed = 1.0f;
  f32 phase = 0.0f;
  f32 drift_amplitude = 0.1f;
  f32 drift_rate = 1.0f;
};

struct ItemAnimationComponent {
  f32 base_height = 0.9f;
  f32 bob_amplitude = 0.1f;
  // hertz
  f32 bob_rate = 0.5f;
  // radians per second
  f32 spin_rate = 0.4f;
  f32 phase = 0.0f;
  ItemPulse pulse = ItemPulse::None;
  // the emissive material this item breathes, invalid for items that do not pulse
  UUID pulse_material = {};
  // scaled by the heartbeat
  ankerl::svector<flecs::entity, 4> pulse_parts = {};
  ankerl::svector<ItemMote, 10> motes = {};
  flecs::entity light = {};
  f32 light_intensity = 0.0f;
  bool is_visible = true;
};

// poses a visible item at the current animation time: bob, spin, pulse, light and motes
auto animate_item(flecs::entity visual) -> void;
// parks the item and its light, nothing of it animates until `animate_item` runs again
auto hide_item(flecs::entity visual) -> void;
// writes the shared emissive strength of the materials that visible items use, call once per frame
auto update_item_materials(Scene& scene) -> void;
} // namespace ox::shooter
