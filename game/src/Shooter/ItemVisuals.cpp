#include <array>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <string_view>
#include <utility>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/Arsenal.hpp"
#include "Shooter/Character.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/ItemAnimationSystem.hpp"
#include "Shooter/ItemVisuals.hpp"
#include "Shooter/Weapon.hpp"

namespace ox::shooter {
constexpr auto PART_TILE = 0.25f;

constexpr auto BOB_AMPLITUDE = 0.1f;
constexpr auto BOB_HERTZ = 0.5f;
constexpr auto HEALTH_SPIN_DEGREES = 25.0f;
constexpr auto ARMOR_SPIN_DEGREES = 18.0f;
constexpr auto HEAVY_ARMOR_SPIN_DEGREES = 10.0f;
constexpr auto WEAPON_SPIN_DEGREES = 30.0f;

constexpr auto SHAFT_RADIUS = 0.012f;
constexpr auto SHAFT_HEIGHT = 3.4f;
constexpr auto SHAFT_CENTER_Y = 0.6f;
constexpr auto MEGA_LIGHT_INTENSITY = 9.0f;
constexpr auto MEGA_LIGHT_RADIUS = 6.0f;

constexpr auto WEAPON_PICKUP_SCALE = 1.8f;
constexpr auto RELIC_MODEL_DIAMETER = 0.30f;
constexpr auto ARMOR_SHARD_MODEL_SCALE = 0.75f;
constexpr auto HEAVY_ARMOR_MODEL_SCALE = 1.35f;

struct ModelContext {
  Scene* scene = nullptr;
  AssetLibrary* assets = nullptr;
  flecs::entity root = {};
};

struct RelicSpec {
  f32 diameter = 0.35f;
  i32 rib_count = 4;
  usize mote_count = 6;
  ItemPulse pulse = ItemPulse::Heartbeat;
  bool is_mega = false;
};

struct MoteStyle {
  usize count = 8;
  ShapeKind shape = ShapeKind::Crystal;
  glm::vec3 size = {0.02f, 0.04f, 0.02f};
  MaterialKind primary = MaterialKind::GlowRed;
  MaterialKind secondary = MaterialKind::GlowRed;
  f32 radius = 0.5f;
  f32 drift = 0.1f;
};

static auto identity_rotation() -> glm::quat { return glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f); }

static auto rot_x(f32 angle) -> glm::quat { return glm::angleAxis(angle, glm::vec3(1.0f, 0.0f, 0.0f)); }

static auto rot_y(f32 angle) -> glm::quat { return glm::angleAxis(angle, glm::vec3(0.0f, 1.0f, 0.0f)); }

static auto rot_z(f32 angle) -> glm::quat { return glm::angleAxis(angle, glm::vec3(0.0f, 0.0f, 1.0f)); }

static auto fract(f32 value) -> f32 { return value - std::floor(value); }

static auto weapon_of(ItemKind kind) -> WeaponKind {
  switch (kind) {
    case ItemKind::RocketLauncher : return WeaponKind::RocketLauncher;
    case ItemKind::Railgun        : return WeaponKind::Railgun;
    case ItemKind::LightningGun   : return WeaponKind::LightningGun;
    case ItemKind::GrenadeLauncher: return WeaponKind::GrenadeLauncher;
    case ItemKind::PlasmaGun      : return WeaponKind::PlasmaGun;
    default                      : return WeaponKind::Shotgun;
  }
}

static auto weapon_center(WeaponKind kind) -> glm::vec3 {
  switch (kind) {
    case WeaponKind::RocketLauncher : return {0.0f, 0.03f, 0.265f};
    case WeaponKind::Railgun        : return {0.0f, 0.03f, 0.29f};
    case WeaponKind::LightningGun   : return {0.0f, 0.03f, 0.195f};
    case WeaponKind::GrenadeLauncher: return {0.0f, 0.03f, 0.135f};
    case WeaponKind::PlasmaGun      : return {0.0f, 0.03f, 0.16f};
    default                        : return {0.0f, 0.03f, 0.085f};
  }
}

static auto part(
  const ModelContext& context,
  std::string_view name,
  ShapeKind kind,
  glm::vec3 size,
  f32 detail,
  MaterialKind material,
  glm::vec3 position,
  const glm::quat& rotation,
  bool is_shadow_caster = false
) -> flecs::entity {
  return spawn_part(
    *context.scene,
    *context.assets,
    context.root,
    name,
    ShapeKey{.kind = kind, .size = size, .tile_size = PART_TILE, .detail = detail},
    material,
    position,
    rotation,
    is_shadow_caster
  );
}

static auto segment(
  const ModelContext& context, std::string_view name, glm::vec3 from, glm::vec3 to, f32 radius, MaterialKind material
) -> flecs::entity {
  const auto delta = to - from;
  const auto length = glm::length(delta);
  return part(
    context,
    name,
    ShapeKind::Capsule,
    {radius, length + 2.0f * radius, radius},
    0.0f,
    material,
    (from + to) * 0.5f,
    rotation_between(glm::vec3(0.0f, 1.0f, 0.0f), delta / length)
  );
}

static auto add_motes(const ModelContext& context, ItemAnimationComponent& animation, const MoteStyle& style) -> void {
  for (usize i = 0; i < style.count; i++) {
    const auto step = static_cast<f32>(i);
    const auto direction = i % 2 == 0 ? 1.0f : -1.0f;
    const auto material = i % 2 == 0 ? style.primary : style.secondary;
    animation.motes.push_back(
      ItemMote{
        .entity = part(context, "mote", style.shape, style.size, 0.0f, material, glm::vec3(0.0f), identity_rotation()),
        .tilt = rot_y(step * 2.4f) * rot_x(0.3f + 0.9f * fract(step * 0.382f)),
        .radius = style.radius * (0.8f + 0.4f * fract(step * 0.618f)),
        .orbit_speed = direction * (0.7f + 0.6f * fract(step * 0.731f)),
        .phase = step * 2.4f,
        .drift_amplitude = style.drift * (0.6f + 0.4f * fract(step * 0.457f)),
        .drift_rate = 0.9f + 0.5f * fract(step * 0.413f),
      }
    );
  }
}

static auto build_relic_body(const ModelContext& context, ItemAnimationComponent& animation, const RelicSpec& spec)
  -> void {
  const auto d = spec.diameter;
  const auto h = d * 0.5f;
  const auto obsidian = MaterialKind::Obsidian;
  const auto fluid = MaterialKind::VitalFluid;
  const auto bone = MaterialKind::Bone;
  const auto identity = identity_rotation();

  for (const auto side : {-1.0f, 1.0f}) {
    part(
      context,
      "heart_lobe",
      ShapeKind::Capsule,
      {0.28f * h, 0.8f * h, 0.28f * h},
      0.0f,
      obsidian,
      {side * 0.14f * h, 0.12f * h, 0.0f},
      rot_z(-side * 0.45f),
      true
    );
  }

  part(
    context, "heart_tip", ShapeKind::Crystal, {0.7f * h, 0.8f * h, 0.7f * h}, 0.0f, obsidian, {0.0f, -0.28f * h, 0.0f},
    identity, true
  );

  const auto core = part(
    context, "vital_core", ShapeKind::Crystal, {0.5f * h, 1.0f * h, 0.5f * h}, 0.0f, fluid, {0.0f, 0.1f * h, 0.0f},
    identity
  );
  animation.pulse_parts.push_back(core);
  for (const auto side : {-1.0f, 1.0f}) {
    const auto from = glm::vec3(0.0f, 0.35f * h, side * 0.27f * h);
    const auto to = glm::vec3(0.0f, -0.4f * h, side * 0.16f * h);
    segment(context, "vital_seam", from, to, 0.04f * h, fluid);
  }

  const auto cage_radius = 0.5f * d;
  const auto cage_half_height = 0.5f * d;
  const auto rib_radius = 0.03f * d;
  const auto profile = std::array<glm::vec2, 4>{
    glm::vec2(0.35f, -1.0f), glm::vec2(0.92f, -0.45f), glm::vec2(0.92f, 0.45f), glm::vec2(0.35f, 1.0f)
  };
  for (i32 rib = 0; rib < spec.rib_count; rib++) {
    const auto angle = static_cast<f32>(rib) * glm::two_pi<f32>() / static_cast<f32>(spec.rib_count);
    const auto around = rot_y(angle);
    for (usize s = 0; s + 1 < profile.size(); s++) {
      const auto from = around * glm::vec3(profile[s].x * cage_radius, profile[s].y * cage_half_height, 0.0f);
      const auto to = around * glm::vec3(profile[s + 1].x * cage_radius, profile[s + 1].y * cage_half_height, 0.0f);
      segment(context, "relic_rib", from, to, rib_radius, bone);
    }
  }

  const auto spike = glm::vec3(0.06f * d, 0.18f * d, 0.06f * d);
  const auto top_spike = glm::vec3(0.0f, cage_half_height + 0.06f * d, 0.0f);
  part(context, "relic_spike", ShapeKind::Obelisk, spike, 0.2f, bone, top_spike, identity);
  part(
    context, "relic_spike", ShapeKind::Obelisk, spike, 0.2f, bone, {0.0f, -cage_half_height - 0.06f * d, 0.0f},
    rot_z(glm::pi<f32>())
  );
}

static auto build_relic(const ModelContext& context, ItemAnimationComponent& animation, const RelicSpec& spec) -> void {
  const auto d = spec.diameter;
  const auto fluid = MaterialKind::VitalFluid;
  const auto identity = identity_rotation();

  if (context.assets->has_imported(ImportedModel::HealthRelic)) {
    const auto pulse_pivot = spawn_pivot(*context.scene, context.root, "relic_pulse", glm::vec3(0.0f));
    context.assets->spawn_imported(
      *context.scene,
      ImportedModel::HealthRelic,
      pulse_pivot,
      glm::vec3(0.0f),
      identity,
      glm::vec3(d / RELIC_MODEL_DIAMETER),
      true
    );
    animation.pulse_parts.push_back(pulse_pivot);
  } else {
    build_relic_body(context, animation, spec);
  }

  if (spec.is_mega) {
    const auto outer = d * 1.4f;
    part(
      context, "outer_cage", ShapeKind::Ring, {outer, 0.03f, outer}, 0.94f, MaterialKind::DarkBronze, glm::vec3(0.0f),
      rot_x(0.5f)
    );
    part(
      context, "outer_cage", ShapeKind::Ring, {outer, 0.03f, outer}, 0.94f, MaterialKind::DarkBronze, glm::vec3(0.0f),
      rot_z(0.5f) * rot_y(0.8f)
    );
    part(
      context,
      "light_shaft",
      ShapeKind::Cylinder,
      {SHAFT_RADIUS, SHAFT_HEIGHT, SHAFT_RADIUS},
      0.0f,
      fluid,
      {0.0f, SHAFT_CENTER_Y, 0.0f},
      identity
    );

    animation.light = spawn_pivot(*context.scene, context.root, "relic_light", glm::vec3(0.0f, 0.1f, 0.0f));
    animation.light.set<LightComponent>(
      {.type = LightComponent::LightType::Point,
       .color = glm::vec3(1.0f, 0.1f, 0.07f),
       .intensity = MEGA_LIGHT_INTENSITY,
       .radius = MEGA_LIGHT_RADIUS,
       .cast_shadows = false}
    );
    animation.light_intensity = MEGA_LIGHT_INTENSITY;
  }

  add_motes(
    context,
    animation,
    MoteStyle{
      .count = spec.mote_count,
      .shape = ShapeKind::Crystal,
      .size = {0.02f, 0.04f, 0.02f},
      .primary = fluid,
      .secondary = fluid,
      .radius = 0.9f * d,
      .drift = 0.3f * d,
    }
  );

  animation.pulse = spec.pulse;
  animation.pulse_material = context.assets->material(fluid);
  animation.spin_rate = glm::radians(HEALTH_SPIN_DEGREES);
}

static auto build_armor_shard_body(const ModelContext& context) -> void {
  const auto vein = MaterialKind::ArmorVein;
  for (i32 i = 0; i < 4; i++) {
    const auto is_odd = i % 2 == 1;
    const auto yaw = static_cast<f32>(i) * glm::half_pi<f32>() + 0.3f;
    part(
      context,
      "shard_plate",
      ShapeKind::BeveledBox,
      {0.22f, 0.045f, 0.3f},
      0.012f,
      is_odd ? MaterialKind::Basalt : MaterialKind::Obsidian,
      rot_y(yaw) * glm::vec3(0.0f, is_odd ? 0.03f : 0.0f, 0.07f),
      rot_y(yaw) * rot_x(is_odd ? -0.67f : -0.55f),
      true
    );

    const auto between = yaw + glm::quarter_pi<f32>();
    part(
      context,
      "shard_vein",
      ShapeKind::Box,
      {0.016f, 0.012f, 0.26f},
      0.0f,
      vein,
      rot_y(between) * glm::vec3(0.0f, 0.0f, 0.1f),
      rot_y(between) * rot_x(-0.3f)
    );
  }

  const auto hub_size = glm::vec3(0.1f, 0.22f, 0.1f);
  part(context, "shard_core", ShapeKind::Crystal, hub_size, 0.0f, vein, {0.0f, 0.02f, 0.0f}, identity_rotation());
}

static auto build_armor_shard(const ModelContext& context, ItemAnimationComponent& animation) -> void {
  const auto vein = MaterialKind::ArmorVein;
  if (context.assets->has_imported(ImportedModel::ArmorPlate)) {
    context.assets->spawn_imported(
      *context.scene,
      ImportedModel::ArmorPlate,
      context.root,
      glm::vec3(0.0f),
      identity_rotation(),
      glm::vec3(ARMOR_SHARD_MODEL_SCALE),
      true
    );
  } else {
    build_armor_shard_body(context);
  }

  add_motes(
    context,
    animation,
    MoteStyle{
      .count = 7,
      .shape = ShapeKind::Box,
      .size = {0.02f, 0.02f, 0.02f},
      .primary = vein,
      .secondary = MaterialKind::GlowAmber,
      .radius = 0.35f,
      .drift = 0.1f,
    }
  );

  animation.pulse = ItemPulse::SlowGlow;
  animation.pulse_material = context.assets->material(vein);
  animation.spin_rate = glm::radians(ARMOR_SPIN_DEGREES);
}

static auto build_heavy_armor_body(const ModelContext& context) -> void {
  const auto vein = MaterialKind::ArmorVein;
  constexpr auto plate_count = 6;
  for (i32 i = 0; i < plate_count; i++) {
    const auto step = static_cast<f32>(i);
    const auto width = 0.56f - 0.03f * step;
    const auto depth = 0.36f - 0.015f * step;
    const auto y = -0.25f + 0.1f * step;
    const auto yaw = (i % 2 == 0 ? 0.12f : -0.12f) + step * 0.05f;
    part(
      context,
      "heavy_plate",
      ShapeKind::BeveledBox,
      {width, 0.07f, depth},
      0.015f,
      i % 2 == 0 ? MaterialKind::Obsidian : MaterialKind::Basalt,
      {0.0f, y, 0.0f},
      rot_y(yaw),
      true
    );

    if (i + 1 < plate_count) {
      part(
        context,
        "heavy_vein",
        ShapeKind::Box,
        {width * 0.9f, 0.022f, depth * 0.85f},
        0.0f,
        vein,
        {0.0f, y + 0.05f, 0.0f},
        rot_y(yaw + 0.03f)
      );
    }
  }

  part(
    context,
    "heavy_crown",
    ShapeKind::Obelisk,
    {0.2f, 0.22f, 0.2f},
    0.25f,
    MaterialKind::Obsidian,
    {0.0f, 0.395f, 0.0f},
    rot_y(0.4f),
    true
  );

  const auto tilt = rot_x(0.2f);
  const auto ring_size = glm::vec3(0.78f, 0.03f, 0.78f);
  part(context, "heavy_ring", ShapeKind::Ring, ring_size, 0.93f, MaterialKind::DarkBronze, glm::vec3(0.0f), tilt);
  part(context, "heavy_ring_vein", ShapeKind::Ring, {0.7f, 0.012f, 0.7f}, 0.96f, vein, glm::vec3(0.0f), tilt);
}

static auto build_heavy_armor(const ModelContext& context, ItemAnimationComponent& animation) -> void {
  const auto vein = MaterialKind::ArmorVein;
  if (context.assets->has_imported(ImportedModel::ArmorPlate)) {
    context.assets->spawn_imported(
      *context.scene,
      ImportedModel::ArmorPlate,
      context.root,
      glm::vec3(0.0f),
      identity_rotation(),
      glm::vec3(HEAVY_ARMOR_MODEL_SCALE),
      true
    );
  } else {
    build_heavy_armor_body(context);
  }

  add_motes(
    context,
    animation,
    MoteStyle{
      .count = 10,
      .shape = ShapeKind::Box,
      .size = {0.022f, 0.022f, 0.022f},
      .primary = vein,
      .secondary = MaterialKind::GlowAmber,
      .radius = 0.55f,
      .drift = 0.18f,
    }
  );

  animation.pulse = ItemPulse::SlowGlow;
  animation.pulse_material = context.assets->material(vein);
  animation.spin_rate = glm::radians(HEAVY_ARMOR_SPIN_DEGREES);
}

static auto build_weapon_pickup(const ModelContext& context, ItemAnimationComponent& animation, ItemKind kind) -> void {
  const auto weapon = weapon_of(kind);
  const auto glow = item_glow(kind);
  const auto model = build_weapon_model(*context.scene, *context.assets, weapon, context.root, true);
  set_transform(model, -weapon_center(weapon) * WEAPON_PICKUP_SCALE, identity_rotation());
  // the viewmodel parts are sized for a camera a few centimetres away, in the world they need to read at range
  if (auto* transform = model.try_get_mut<TransformComponent>()) {
    transform->scale = glm::vec3(WEAPON_PICKUP_SCALE);
    model.modified<TransformComponent>();
  }

  add_motes(
    context,
    animation,
    MoteStyle{
      .count = 8,
      .shape = ShapeKind::Crystal,
      .size = {0.02f, 0.04f, 0.02f},
      .primary = glow,
      .secondary = glow,
      .radius = 0.55f,
      .drift = 0.15f,
    }
  );

  animation.pulse = ItemPulse::None;
  animation.spin_rate = glm::radians(WEAPON_SPIN_DEGREES);
}

auto item_glow(ItemKind kind) -> MaterialKind {
  switch (kind) {
    case ItemKind::HealthSmall    :
    case ItemKind::HealthMedium   :
    case ItemKind::MegaHealth     : return MaterialKind::VitalFluid;
    case ItemKind::ArmorShard     :
    case ItemKind::HeavyArmor     : return MaterialKind::ArmorVein;
    case ItemKind::RocketLauncher : return MaterialKind::GlowRed;
    case ItemKind::Railgun        : return MaterialKind::GlowViolet;
    case ItemKind::Shotgun        : return MaterialKind::GlowAmber;
    case ItemKind::LightningGun   : return MaterialKind::GlowCyan;
    case ItemKind::GrenadeLauncher: return MaterialKind::GlowAmber;
    case ItemKind::PlasmaGun      : return MaterialKind::GlowViolet;
  }

  return MaterialKind::GlowCyan;
}

auto build_item_visual(Scene& scene, AssetLibrary& assets, flecs::entity parent, ItemKind kind) -> flecs::entity {
  const auto root = spawn_pivot(scene, parent, "item_visual", glm::vec3(0.0f, ITEM_FLOAT_HEIGHT, 0.0f));
  const auto context = ModelContext{&scene, &assets, root};

  auto animation = ItemAnimationComponent{
    .base_height = ITEM_FLOAT_HEIGHT,
    .bob_amplitude = BOB_AMPLITUDE,
    .bob_rate = BOB_HERTZ,
  };

  switch (kind) {
    case ItemKind::HealthSmall:
      build_relic(context, animation, RelicSpec{.diameter = 0.35f, .rib_count = 4, .mote_count = 6});
      break;
    case ItemKind::HealthMedium:
      build_relic(context, animation, RelicSpec{.diameter = 0.5f, .rib_count = 5, .mote_count = 8});
      break;
    case ItemKind::MegaHealth:
      build_relic(
        context,
        animation,
        RelicSpec{
          .diameter = 0.8f,
          .rib_count = 6,
          .mote_count = 10,
          .pulse = ItemPulse::StrongHeartbeat,
          .is_mega = true,
        }
      );
      break;
    case ItemKind::ArmorShard     : build_armor_shard(context, animation); break;
    case ItemKind::HeavyArmor     : build_heavy_armor(context, animation); break;
    case ItemKind::RocketLauncher :
    case ItemKind::Railgun        :
    case ItemKind::Shotgun        :
    case ItemKind::LightningGun   :
    case ItemKind::GrenadeLauncher:
    case ItemKind::PlasmaGun      : build_weapon_pickup(context, animation, kind); break;
  }

  root.set<ItemAnimationComponent>(std::move(animation));
  return root;
}
} // namespace ox::shooter
