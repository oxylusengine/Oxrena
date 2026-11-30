#include <ankerl/svector.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec2.hpp>
#include <span>
#include <string>
#include <string_view>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/Character.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/Weapon.hpp"

namespace ox::shooter {
constexpr auto FIRE_INTERVAL = 60.0f / 600.0f;
constexpr auto HIP_SPREAD_DEGREES = 0.9f;
constexpr auto BLOOM_PER_SHOT_DEGREES = 0.45f;
constexpr auto BLOOM_MAX_DEGREES = 2.5f;
constexpr auto BLOOM_RECOVERY_DEGREES = 6.0f;
constexpr auto AIRBORNE_SPREAD_SCALE = 2.0f;
constexpr auto FLASH_TIME = 0.045f;
constexpr auto KICK_BACK_DECAY = 14.0f;
constexpr auto PITCH_KICK_MIN_DEGREES = 0.9f;
constexpr auto PITCH_KICK_MAX_DEGREES = 1.3f;
constexpr auto YAW_KICK_DEGREES = 0.35f;
constexpr auto RECOIL_KEPT = 0.7f;
constexpr auto RECOIL_STIFFNESS = 220.0f;
constexpr auto RECOIL_DAMPING = 26.0f;
constexpr auto RECOIL_MAX_STEP = 0.008f;

constexpr auto MAX_RESERVE = 180;

constexpr auto HIDDEN_Y = -500.0f;
constexpr auto IMPACT_COUNT = 48_sz;
constexpr auto IMPACT_SIZE_XZ = 0.08f;
constexpr auto IMPACT_SIZE_Y = 0.012f;
constexpr auto IMPACT_LIFT = 0.006f;

constexpr auto MUZZLE_LIGHT_TIME = 0.06f;
constexpr auto MUZZLE_LIGHT_INTENSITY = 60.0f;
constexpr auto MUZZLE_LIGHT_RADIUS = 7.0f;

constexpr auto VIEWMODEL_KICK_DISTANCE = 0.045f;
constexpr auto VIEWMODEL_KICK_RISE = 0.01f;
constexpr auto VIEWMODEL_KICK_PITCH = 0.05f;
constexpr auto VIEWMODEL_RELOAD_DROP = 0.17f;
constexpr auto VIEWMODEL_RELOAD_ROLL = 0.45f;
constexpr auto VIEWMODEL_RELOAD_PITCH = 0.35f;
constexpr auto VIEWMODEL_HIP_YAW = 0.05f;
constexpr auto VIEWMODEL_BOB_SCALE = 0.6f;
constexpr auto VIEWMODEL_MAX_ARENA_KICK = 1.6f;
constexpr auto VIEWMODEL_SWITCH_DROP = 0.25f;

// thicker and shorter than the modelled proportions so the guns read as chunky up close
const auto VIEWMODEL_SCALE = glm::vec3(1.2f, 1.2f, 0.7f);
constexpr auto VIEWMODEL_PULSE_BASE = 1.025f;
constexpr auto VIEWMODEL_PULSE_AMPLITUDE = 0.225f;

struct PartContext {
  Scene* scene = nullptr;
  AssetLibrary* assets = nullptr;
  flecs::entity root = {};
  bool is_shadow_caster = false;
};

static auto rot_x(f32 angle) -> glm::quat { return glm::angleAxis(angle, glm::vec3(1.0f, 0.0f, 0.0f)); }

static auto rot_y(f32 angle) -> glm::quat { return glm::angleAxis(angle, glm::vec3(0.0f, 1.0f, 0.0f)); }

static auto rot_z(f32 angle) -> glm::quat { return glm::angleAxis(angle, glm::vec3(0.0f, 0.0f, 1.0f)); }

static auto is_glow_material(MaterialKind material) -> bool {
  return material == MaterialKind::GlowRed || material == MaterialKind::GlowAmber ||
         material == MaterialKind::GlowCyan || material == MaterialKind::GlowGreen ||
         material == MaterialKind::GlowViolet;
}

static auto add_part(
  const PartContext& context,
  std::string_view name,
  ShapeKind kind,
  glm::vec3 size,
  f32 detail,
  MaterialKind material,
  glm::vec3 position,
  const glm::quat& rotation,
  flecs::entity parent = {}
) -> flecs::entity {
  return spawn_part(
    *context.scene,
    *context.assets,
    parent.is_valid() ? parent : context.root,
    name,
    ShapeKey{.kind = kind, .size = size, .tile_size = 0.25f, .detail = detail},
    material,
    position,
    rotation,
    context.is_shadow_caster && !is_glow_material(material)
  );
}

static auto spin_parts(std::span<const Spinner> spinners, f32 time) -> void {
  for (const auto& spinner : spinners) {
    auto* transform = spinner.entity.try_get_mut<TransformComponent>();
    if (transform == nullptr) {
      continue;
    }

    if (spinner.is_pulsing) {
      const auto wobble = 0.6f * std::sin(time * 5.3f) + 0.4f * std::sin(time * 8.7f + 1.3f);
      transform->scale = glm::vec3(VIEWMODEL_PULSE_BASE + VIEWMODEL_PULSE_AMPLITUDE * wobble);
    } else {
      transform->rotation = glm::angleAxis(spinner.speed * time, spinner.axis) * spinner.base_rotation;
    }

    spinner.entity.modified<TransformComponent>();
  }
}

static auto start_reload(Weapon& weapon) -> void {
  weapon.state = WeaponState::Reloading;
  weapon.reload_remaining = RIFLE_RELOAD_TIME;
}

static auto finish_reload(Weapon& weapon) -> void {
  const auto taken = std::min(weapon.magazine_size - weapon.ammo, weapon.reserve);
  weapon.ammo += taken;
  weapon.reserve -= taken;
  weapon.state = WeaponState::Ready;
  weapon.reload_remaining = 0.0f;
}

static auto step_recoil_spring(Weapon& weapon, f32 dt) -> void {
  const auto steps = std::max(1, static_cast<i32>(std::ceil(dt / RECOIL_MAX_STEP)));
  const auto step = dt / static_cast<f32>(steps);
  for (i32 i = 0; i < steps; i++) {
    const auto acceleration = -RECOIL_STIFFNESS * weapon.recoil_offset - RECOIL_DAMPING * weapon.recoil_velocity;
    weapon.recoil_velocity += acceleration * step;
    weapon.recoil_offset += weapon.recoil_velocity * step;
  }
}

auto Weapon::reset(this Weapon& self) -> void { self = Weapon{}; }

auto Weapon::update(this Weapon& self, f32 dt, const WeaponInput& input) -> bool {
  self.flash_remaining = std::max(self.flash_remaining - dt, 0.0f);
  self.kick_back *= std::exp(-KICK_BACK_DECAY * dt);
  self.bloom_degrees = std::max(self.bloom_degrees - BLOOM_RECOVERY_DEGREES * dt, 0.0f);

  step_recoil_spring(self, dt);

  auto spread = HIP_SPREAD_DEGREES + self.bloom_degrees;
  if (input.is_airborne) {
    spread *= AIRBORNE_SPREAD_SCALE;
  }

  self.spread_degrees = spread;

  auto carry = 0.0f;
  if (self.state == WeaponState::Reloading) {
    self.reload_remaining -= dt;
    if (self.reload_remaining > 0.0f) {
      return false;
    }

    finish_reload(self);
  } else if (self.state == WeaponState::Firing) {
    self.cooldown -= dt;
    if (self.cooldown > 0.0f) {
      return false;
    }

    carry = std::max(self.cooldown, -dt);
    self.state = self.ammo > 0 ? WeaponState::Ready : WeaponState::Empty;
  }

  if (input.is_reload_pressed && self.ammo < self.magazine_size && self.reserve > 0) {
    start_reload(self);
    return false;
  }

  if (!input.is_trigger_held) {
    return false;
  }

  if (self.ammo <= 0) {
    if (self.reserve > 0) {
      start_reload(self);
    } else {
      self.state = WeaponState::Empty;
    }

    return false;
  }

  self.shot_spread_degrees = spread;
  self.ammo -= 1;
  self.bloom_degrees = std::min(self.bloom_degrees + BLOOM_PER_SHOT_DEGREES, BLOOM_MAX_DEGREES);
  self.state = WeaponState::Firing;
  self.cooldown = FIRE_INTERVAL + carry;
  self.flash_remaining = FLASH_TIME;
  return true;
}

auto Weapon::apply_recoil(this Weapon& self, Rng& rng) -> glm::vec2 {
  const auto kick = glm::vec2(
    glm::radians(rng.range(PITCH_KICK_MIN_DEGREES, PITCH_KICK_MAX_DEGREES)),
    glm::radians(rng.range(-YAW_KICK_DEGREES, YAW_KICK_DEGREES))
  );
  self.recoil_offset += kick * (1.0f - RECOIL_KEPT);
  self.kick_back = 1.0f;
  return kick * RECOIL_KEPT;
}

auto Weapon::reload_progress(this const Weapon& self) -> f32 {
  if (self.state != WeaponState::Reloading) {
    return 0.0f;
  }

  return glm::clamp(1.0f - self.reload_remaining / RIFLE_RELOAD_TIME, 0.0f, 1.0f);
}

auto Weapon::add_reserve(this Weapon& self, i32 amount) -> i32 {
  const auto gained = std::clamp(MAX_RESERVE - self.reserve, 0, std::max(amount, 0));
  self.reserve += gained;
  return gained;
}

auto build_rifle(Scene& scene, AssetLibrary& assets, flecs::entity parent, std::string_view name, bool is_shadow_caster)
  -> Rifle {
  auto rifle = Rifle{};
  rifle.root = spawn_pivot(scene, parent, name, glm::vec3(0.0f));

  const auto context = PartContext{&scene, &assets, rifle.root, is_shadow_caster};
  const auto identity = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  const auto flash_shape = ShapeKey{.kind = ShapeKind::Box, .size = {0.09f, 0.09f, 0.12f}, .tile_size = 0.1f};
  const auto imported = assets.spawn_imported(
    scene, ImportedModel::VoidRepeater, rifle.root, glm::vec3(0.0f), identity, glm::vec3(1.0f), is_shadow_caster
  );
  if (imported.is_valid()) {
    rifle.emitter = spawn_pivot(scene, rifle.root, "emitter", RIFLE_FLASH_POSITION + glm::vec3(0.0f, 0.0f, 0.055f));
    rifle.flash = spawn_part(
      scene,
      assets,
      rifle.root,
      "muzzle_flash",
      flash_shape,
      MaterialKind::MuzzleFlash,
      glm::vec3(0.0f, HIDDEN_Y, 0.0f),
      identity,
      false
    );
    return rifle;
  }

  const auto along_z = rot_x(glm::half_pi<f32>());
  const auto forward = rot_x(-glm::half_pi<f32>());
  const auto across_x = rot_z(glm::half_pi<f32>());
  const auto add = [&](std::string_view part, ShapeKind kind, glm::vec3 size, f32 detail, MaterialKind material,
                       glm::vec3 position, const glm::quat& rotation) -> flecs::entity {
    return add_part(context, part, kind, size, detail, material, position, rotation);
  };
  const auto obsidian = MaterialKind::Obsidian;
  const auto bone = MaterialKind::Bone;
  const auto chitin = MaterialKind::ChitinBasalt;
  const auto bronze = MaterialKind::DarkBronze;
  const auto rune = MaterialKind::RunePlate;
  const auto void_black = MaterialKind::VoidBlack;
  const auto glow = MaterialKind::GlowRed;
  const auto bevel = ShapeKind::BeveledBox;
  const auto capsule = ShapeKind::Capsule;
  const auto obelisk = ShapeKind::Obelisk;

  add("body_rear", bevel, {0.052f, 0.064f, 0.22f}, 0.008f, obsidian, {0.0f, 0.004f, 0.03f}, identity);
  add("body_mid", bevel, {0.046f, 0.05f, 0.26f}, 0.008f, obsidian, {0.004f, 0.0f, -0.22f}, rot_y(0.02f));
  add("body_facet_top", bevel, {0.03f, 0.02f, 0.34f}, 0.006f, obsidian, {-0.006f, 0.038f, -0.1f}, rot_y(0.03f));
  add("body_facet_side", bevel, {0.014f, 0.05f, 0.18f}, 0.004f, obsidian, {0.032f, -0.004f, 0.0f}, identity);
  add("body_underbelly", bevel, {0.036f, 0.03f, 0.3f}, 0.006f, void_black, {0.0f, -0.035f, -0.12f}, identity);

  add("prow_main", obelisk, {0.05f, 0.3f, 0.05f}, 0.25f, obsidian, {0.0f, 0.008f, -0.47f}, forward);
  add("prow_upper", obelisk, {0.024f, 0.2f, 0.024f}, 0.2f, obsidian, {0.03f, 0.03f, -0.42f}, rot_y(0.06f) * forward);
  add(
    "prow_lower", obelisk, {0.024f, 0.18f, 0.024f}, 0.2f, obsidian, {-0.028f, -0.02f, -0.44f}, rot_y(-0.06f) * forward
  );

  for (i32 i = 0; i < 3; i++) {
    const auto step = static_cast<f32>(i);
    const auto z = 0.06f - step * 0.13f;
    add("vein_top", capsule, {0.007f, 0.07f, 0.007f}, 0.0f, bone, {0.0f, 0.05f, z}, across_x);
    add("vein_left", capsule, {0.007f, 0.07f, 0.007f}, 0.0f, bone, {-0.03f, 0.012f, z + 0.008f}, rot_z(0.08f));
    add("vein_right", capsule, {0.007f, 0.07f, 0.007f}, 0.0f, bone, {0.03f, 0.012f, z - 0.008f}, rot_z(-0.08f));
  }

  add("rune_left", bevel, {0.006f, 0.028f, 0.22f}, 0.001f, rune, {-0.026f, 0.002f, -0.22f}, identity);
  add("rune_right", bevel, {0.006f, 0.028f, 0.22f}, 0.001f, rune, {0.026f, 0.002f, -0.22f}, identity);

  add("energy_channel", ShapeKind::Box, {0.008f, 0.006f, 0.5f}, 0.0f, glow, {0.0f, 0.062f, -0.28f}, identity);
  add("energy_feeder", ShapeKind::Box, {0.008f, 0.006f, 0.077f}, 0.0f, glow, {0.0f, 0.046f, -0.565f}, rot_x(-0.43f));
  add("energy_node", ShapeKind::Box, {0.016f, 0.01f, 0.022f}, 0.0f, glow, {0.0f, 0.064f, -0.14f}, identity);
  add("energy_node", ShapeKind::Box, {0.016f, 0.01f, 0.022f}, 0.0f, glow, {0.0f, 0.064f, -0.38f}, identity);

  rifle.emitter = add(
    "emitter",
    ShapeKind::Crystal,
    {0.045f, 0.11f, 0.045f},
    0.0f,
    glow,
    RIFLE_FLASH_POSITION + glm::vec3(0.0f, 0.0f, 0.055f),
    along_z
  );
  add("fang", obelisk, {0.012f, 0.12f, 0.012f}, 0.2f, bone, {0.028f, 0.03f, -0.62f}, rot_y(0.14f) * forward);
  add("fang", obelisk, {0.012f, 0.12f, 0.012f}, 0.2f, bone, {-0.028f, 0.03f, -0.62f}, rot_y(-0.14f) * forward);
  add("fang", obelisk, {0.012f, 0.12f, 0.012f}, 0.2f, bone, {0.0f, -0.016f, -0.62f}, rot_x(0.14f) * forward);
  add("collar", ShapeKind::Ring, {0.07f, 0.016f, 0.07f}, 0.5f, bronze, {0.0f, 0.015f, -0.585f}, along_z);
  add("collar", ShapeKind::Ring, {0.058f, 0.012f, 0.058f}, 0.5f, bronze, {0.0f, 0.015f, -0.555f}, along_z);

  add("grip_upper", bevel, {0.034f, 0.06f, 0.04f}, 0.008f, chitin, {0.0f, -0.065f, 0.07f}, rot_x(-0.2f));
  add("grip", bevel, {0.032f, 0.07f, 0.04f}, 0.008f, bone, {0.0f, -0.12f, 0.1f}, rot_x(-0.35f));
  add("grip_heel", capsule, {0.017f, 0.06f, 0.017f}, 0.0f, chitin, {0.0f, -0.17f, 0.125f}, rot_x(-0.5f));
  add("trigger_claw", obelisk, {0.01f, 0.04f, 0.01f}, 0.2f, bone, {0.0f, -0.045f, 0.02f}, rot_z(glm::pi<f32>()));

  add("hold_knuckle", bevel, {0.04f, 0.034f, 0.1f}, 0.006f, chitin, {0.0f, -0.042f, -0.28f}, identity);
  add("hold_hook", obelisk, {0.016f, 0.05f, 0.016f}, 0.2f, bone, {0.0f, -0.075f, -0.32f}, rot_z(glm::pi<f32>()));

  add("spur_base", obelisk, {0.044f, 0.14f, 0.044f}, 0.3f, chitin, {0.0f, 0.0f, 0.21f}, along_z);
  add("spur_hook", obelisk, {0.026f, 0.1f, 0.026f}, 0.15f, bone, {0.0f, 0.035f, 0.28f}, rot_x(0.9f));

  add("sight_rear", capsule, {0.005f, 0.07f, 0.005f}, 0.0f, bone, {0.016f, 0.071f, 0.03f}, identity);
  add("sight_rear", capsule, {0.005f, 0.07f, 0.005f}, 0.0f, bone, {-0.016f, 0.071f, 0.03f}, identity);
  add("sight_post", capsule, {0.004f, 0.04f, 0.004f}, 0.0f, bone, {0.0f, 0.075f, -0.52f}, identity);
  const auto bead = glm::vec3(0.0f, RIFLE_OPTIC_HEIGHT, -0.52f);
  add("sight_bead", ShapeKind::Crystal, {0.012f, 0.02f, 0.012f}, 0.0f, glow, bead, identity);

  rifle.flash = spawn_part(
    scene,
    assets,
    rifle.root,
    "muzzle_flash",
    flash_shape,
    MaterialKind::MuzzleFlash,
    glm::vec3(0.0f, HIDDEN_Y, 0.0f),
    identity,
    false
  );
  return rifle;
}


auto rifle_muzzle_world(flecs::entity rifle_root) -> glm::vec3 {
  return glm::vec3(Scene::get_world_transform(rifle_root) * glm::vec4(RIFLE_FLASH_POSITION, 1.0f));
}

auto MuzzleLight::build(this MuzzleLight& self, Scene& scene, std::string_view name) -> void {
  self.entity = scene.create_entity(std::string(name), true);
  self.entity.set<TransformComponent>({.position = glm::vec3(0.0f, HIDDEN_Y, 0.0f)});
  self.entity.set<LightComponent>(
    {.type = LightComponent::LightType::Point,
     .color = glm::vec3(1.0f, 0.7f, 0.35f),
     .intensity = 0.0f,
     .radius = MUZZLE_LIGHT_RADIUS,
     .cast_shadows = false}
  );
}

auto MuzzleLight::trigger(this MuzzleLight& self) -> void { self.remaining = MUZZLE_LIGHT_TIME; }

auto MuzzleLight::update(this MuzzleLight& self, f32 dt, glm::vec3 position) -> void {
  self.remaining = std::max(self.remaining - dt, 0.0f);
  const auto is_lit = self.remaining > 0.0f;
  if (!is_lit && !self.is_lit) {
    return;
  }

  self.is_lit = is_lit;
  const auto target = is_lit ? position : glm::vec3(0.0f, HIDDEN_Y, 0.0f);
  set_transform(self.entity, target, glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f));
  if (auto* light = self.entity.try_get_mut<LightComponent>()) {
    light->intensity = is_lit ? MUZZLE_LIGHT_INTENSITY * (self.remaining / MUZZLE_LIGHT_TIME) : 0.0f;
  }
}

static auto arena_grip_position(WeaponKind kind) -> glm::vec3 {
  switch (kind) {
    case WeaponKind::RocketLauncher: return {0.0f, -0.11f, 0.09f};
    case WeaponKind::Railgun       : return {0.0f, -0.1f, 0.08f};
    default                        : return {0.0f, -0.1f, 0.09f};
  }
}

auto build_weapon_model(
  Scene& scene,
  AssetLibrary& assets,
  WeaponKind kind,
  flecs::entity parent,
  bool is_shadow_caster,
  ankerl::svector<Spinner, 8>* spinners
) -> flecs::entity {
  const auto name = "weapon_model_" + std::string(weapon_stats(kind).name);
  const auto root = spawn_pivot(scene, parent, name, glm::vec3(0.0f));
  const auto add_spinner = [spinners](const Spinner& spinner) -> void {
    if (spinners != nullptr) {
      spinners->push_back(spinner);
    }
  };

  const auto context = PartContext{&scene, &assets, root, is_shadow_caster};
  const auto identity = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  const auto along_z = rot_x(glm::half_pi<f32>());
  const auto forward = rot_x(-glm::half_pi<f32>());
  const auto across_x = rot_z(glm::half_pi<f32>());
  const auto flip = rot_z(glm::pi<f32>());
  const auto grip_tilt = rot_x(-0.32f);
  const auto grip = arena_grip_position(kind);

  const auto imported_kind = kind == WeaponKind::RocketLauncher    ? ImportedModel::AbyssalLauncher
                             : kind == WeaponKind::Railgun         ? ImportedModel::SingularityNeedle
                             : kind == WeaponKind::Shotgun         ? ImportedModel::TheMaw
                             : kind == WeaponKind::LightningGun    ? ImportedModel::StormTendril
                             : kind == WeaponKind::GrenadeLauncher ? ImportedModel::GraveMortar
                             : kind == WeaponKind::PlasmaGun       ? ImportedModel::NovaCaster
                                                                   : ImportedModel::Count;
  if (imported_kind != ImportedModel::Count && assets.has_imported(imported_kind)) {
    const auto offset = kind == WeaponKind::RocketLauncher ? glm::vec3(0.0f, -0.11f, 0.0f)
                                                           : glm::vec3(0.0f, -0.1f, 0.0f);
    assets.spawn_imported(scene, imported_kind, root, offset, identity, glm::vec3(1.0f), is_shadow_caster);
    return root;
  }

  const auto add = [&](std::string_view part, ShapeKind shape, glm::vec3 size, f32 detail, MaterialKind material,
                       glm::vec3 position, const glm::quat& rotation, flecs::entity parent = {}) -> flecs::entity {
    return add_part(context, part, shape, size, detail, material, position, rotation, parent);
  };
  const auto obsidian = MaterialKind::Obsidian;
  const auto bone = MaterialKind::Bone;
  const auto chitin = MaterialKind::ChitinBasalt;
  const auto abyss = MaterialKind::AbyssChitin;
  const auto bronze = MaterialKind::DarkBronze;
  const auto void_black = MaterialKind::VoidBlack;
  const auto glow = MaterialKind::GlowRed;
  const auto bevel = ShapeKind::BeveledBox;
  const auto capsule = ShapeKind::Capsule;
  const auto obelisk = ShapeKind::Obelisk;
  const auto ring = ShapeKind::Ring;
  const auto crystal = ShapeKind::Crystal;
  const auto cylinder = ShapeKind::Cylinder;

  switch (kind) {
    case WeaponKind::Shotgun: {
      constexpr auto bore_x = 0.048f;
      add("body", bevel, {0.11f, 0.09f, 0.2f}, 0.01f, chitin, {0.0f, 0.0f, 0.0f}, identity);
      add("jaw_upper", bevel, {0.15f, 0.02f, 0.36f}, 0.005f, chitin, {0.0f, 0.062f, -0.26f}, rot_x(0.08f));
      add("jaw_lower", bevel, {0.15f, 0.02f, 0.36f}, 0.005f, chitin, {0.0f, -0.05f, -0.26f}, rot_x(-0.08f));
      add("bone_rib", capsule, {0.008f, 0.11f, 0.008f}, 0.0f, bone, {0.0f, 0.047f, 0.06f}, across_x);
      add("bone_rib", capsule, {0.008f, 0.11f, 0.008f}, 0.0f, bone, {0.0f, 0.047f, 0.0f}, across_x);

      for (const auto side : {-1.0f, 1.0f}) {
        const auto x = side * bore_x;
        add("throat", cylinder, {0.03f, 0.32f, 0.03f}, 0.0f, chitin, {x, 0.01f, -0.26f}, along_z);
        add("band", ring, {0.092f, 0.016f, 0.092f}, 0.72f, bronze, {x, 0.01f, -0.2f}, along_z);
        add("rim", ring, {0.092f, 0.02f, 0.092f}, 0.72f, bronze, {x, 0.01f, -0.405f}, along_z);
        add("gullet", cylinder, {0.026f, 0.004f, 0.026f}, 0.0f, glow, {x, 0.01f, -0.421f}, along_z);
      }

      for (const auto x : {-0.075f, -0.025f, 0.025f, 0.075f}) {
        add("fang_upper", obelisk, {0.014f, 0.06f, 0.014f}, 0.2f, bone, {x, 0.035f, -0.43f}, flip);
      }

      for (const auto x : {-0.07f, 0.0f, 0.07f}) {
        add("fang_lower", obelisk, {0.014f, 0.06f, 0.014f}, 0.2f, bone, {x, -0.01f, -0.43f}, identity);
      }

      add("grip", bevel, {0.04f, 0.11f, 0.05f}, 0.008f, chitin, grip, grip_tilt);
      add("spur", obelisk, {0.03f, 0.09f, 0.03f}, 0.2f, bone, {0.0f, -0.01f, 0.14f}, along_z);
      break;
    }
    case WeaponKind::RocketLauncher: {
      constexpr auto body_y = 0.035f;
      add("body_rear", ShapeKind::HexColumn, {0.075f, 0.2f, 0.075f}, 0.0f, void_black, {0.0f, body_y, 0.02f}, along_z);
      add(
        "body_front", ShapeKind::HexColumn, {0.075f, 0.36f, 0.075f}, 0.0f, void_black, {0.0f, body_y, -0.38f}, along_z
      );
      add("shaft", ShapeKind::HexColumn, {0.025f, 0.16f, 0.025f}, 0.0f, void_black, {0.0f, body_y, -0.14f}, along_z);

      const auto core = add("core", crystal, {0.07f, 0.09f, 0.07f}, 0.0f, glow, {0.0f, body_y, -0.14f}, identity);
      const auto ring_a_base = rot_z(0.6f) * along_z;
      const auto ring_b_base = rot_y(-0.7f) * along_z;
      const auto ring_a = add(
        "orbit_ring", ring, {0.17f, 0.01f, 0.17f}, 0.85f, bronze, {0.0f, body_y, -0.14f}, ring_a_base
      );
      const auto ring_b = add(
        "orbit_ring", ring, {0.14f, 0.01f, 0.14f}, 0.8f, bronze, {0.0f, body_y, -0.14f}, ring_b_base
      );
      add_spinner(Spinner{.entity = core, .is_pulsing = true});
      add_spinner(Spinner{.entity = ring_a, .axis = {0.0f, 0.0f, 1.0f}, .speed = 2.0f, .base_rotation = ring_a_base});
      add_spinner(Spinner{.entity = ring_b, .axis = {0.0f, 1.0f, 0.0f}, .speed = -3.0f, .base_rotation = ring_b_base});

      add("plate_top", bevel, {0.1f, 0.02f, 0.1f}, 0.006f, bronze, {0.006f, 0.108f, 0.06f}, identity);
      add("plate_top", bevel, {0.1f, 0.02f, 0.1f}, 0.006f, bronze, {-0.006f, 0.108f, -0.015f}, identity);
      add("plate_top", bevel, {0.1f, 0.02f, 0.12f}, 0.006f, bronze, {0.006f, 0.108f, -0.27f}, identity);
      add("plate_top", bevel, {0.1f, 0.02f, 0.12f}, 0.006f, bronze, {-0.006f, 0.108f, -0.38f}, identity);
      add("plate_side", bevel, {0.016f, 0.09f, 0.14f}, 0.004f, bronze, {-0.083f, body_y, 0.02f}, identity);
      add("plate_side", bevel, {0.016f, 0.09f, 0.14f}, 0.004f, bronze, {0.083f, body_y, -0.38f}, identity);

      add("cradle", bevel, {0.08f, 0.03f, 0.46f}, 0.008f, chitin, {0.0f, -0.05f, -0.18f}, identity);
      add("grip", bevel, {0.04f, 0.12f, 0.05f}, 0.008f, chitin, grip, grip_tilt);

      add("muzzle_top", bevel, {0.13f, 0.03f, 0.09f}, 0.005f, obsidian, {0.0f, body_y + 0.05f, -0.6f}, identity);
      add("muzzle_bottom", bevel, {0.13f, 0.03f, 0.09f}, 0.005f, obsidian, {0.0f, body_y - 0.05f, -0.6f}, identity);
      add("muzzle_left", bevel, {0.03f, 0.07f, 0.09f}, 0.005f, obsidian, {-0.05f, body_y, -0.6f}, identity);
      add("muzzle_right", bevel, {0.03f, 0.07f, 0.09f}, 0.005f, obsidian, {0.05f, body_y, -0.6f}, identity);
      add("bore", ShapeKind::Box, {0.07f, 0.07f, 0.01f}, 0.0f, void_black, {0.0f, body_y, -0.56f}, identity);
      add("bore_glow", ShapeKind::Box, {0.03f, 0.03f, 0.006f}, 0.0f, glow, {0.0f, body_y, -0.568f}, identity);

      for (i32 i = 0; i < 3; i++) {
        const auto z = 0.09f - static_cast<f32>(i) * 0.03f;
        add("vent", ShapeKind::Box, {0.008f, 0.05f, 0.012f}, 0.0f, glow, {0.07f, body_y, z}, identity);
      }

      break;
    }
    case WeaponKind::Railgun: {
      add("needle", obelisk, {0.03f, 0.75f, 0.03f}, 0.1f, obsidian, {0.0f, 0.0f, -0.425f}, forward);
      add("spine", ShapeKind::Box, {0.008f, 0.008f, 0.5f}, 0.0f, void_black, {0.0f, 0.013f, -0.3f}, identity);

      constexpr auto ring_speeds = std::array<f32, 3>{3.0f, -4.5f, 6.5f};
      for (usize i = 0; i < ring_speeds.size(); i++) {
        const auto step = static_cast<f32>(i);
        const auto diameter = 0.09f - step * 0.01f;
        const auto position = glm::vec3(0.0f, 0.0f, -0.22f - step * 0.2f);
        const auto magnet = add("magnet_ring", ring, {diameter, 0.014f, diameter}, 0.65f, bronze, position, along_z);
        const auto glow_diameter = diameter * 0.65f - 0.004f;
        add("magnet_glow", ring, {glow_diameter, 0.006f, glow_diameter}, 0.8f, glow, glm::vec3(0.0f), identity, magnet);
        const auto lug_position = glm::vec3(diameter * 0.5f, 0.0f, 0.0f);
        add("magnet_lug", crystal, {0.012f, 0.03f, 0.012f}, 0.0f, glow, lug_position, identity, magnet);
        add_spinner(
          Spinner{.entity = magnet, .axis = {0.0f, 0.0f, 1.0f}, .speed = ring_speeds[i], .base_rotation = along_z}
        );
      }

      add("body", bevel, {0.05f, 0.065f, 0.16f}, 0.008f, abyss, {0.0f, 0.0f, 0.05f}, identity);
      add("body_facet", bevel, {0.036f, 0.05f, 0.12f}, 0.006f, abyss, {0.0f, 0.04f, 0.0f}, rot_x(-0.12f));
      add("capacitor", crystal, {0.032f, 0.09f, 0.032f}, 0.0f, glow, {0.0f, 0.075f, 0.06f}, identity);
      add("vein", bevel, {0.004f, 0.03f, 0.1f}, 0.001f, glow, {0.026f, 0.0f, 0.05f}, identity);
      add("vein", bevel, {0.004f, 0.03f, 0.1f}, 0.001f, glow, {-0.026f, 0.0f, 0.05f}, identity);
      add("tail", obelisk, {0.04f, 0.1f, 0.04f}, 0.2f, abyss, {0.0f, 0.0f, 0.17f}, along_z);
      add("grip", bevel, {0.03f, 0.1f, 0.038f}, 0.008f, bone, grip, grip_tilt);
      break;
    }
    case WeaponKind::LightningGun: {
      add("body", bevel, {0.075f, 0.085f, 0.26f}, 0.008f, abyss, {0.0f, 0.0f, -0.02f}, identity);
      add("body_facet", bevel, {0.05f, 0.03f, 0.2f}, 0.006f, abyss, {0.0f, 0.05f, -0.04f}, identity);
      add("vein", ShapeKind::Box, {0.008f, 0.006f, 0.2f}, 0.0f, glow, {0.0f, 0.068f, -0.03f}, identity);
      add("neck", cylinder, {0.02f, 0.12f, 0.02f}, 0.0f, abyss, {0.0f, 0.0f, -0.21f}, along_z);

      for (i32 i = 0; i < 4; i++) {
        const auto step = static_cast<f32>(i);
        const auto diameter = 0.1f - step * 0.01f;
        add("coil", ring, {diameter, 0.012f, diameter}, 0.66f, bronze, {0.0f, 0.0f, -0.17f - step * 0.03f}, along_z);
      }

      add("core", crystal, {0.045f, 0.12f, 0.045f}, 0.0f, glow, {0.0f, 0.0f, -0.35f}, along_z);
      add("spark", crystal, {0.016f, 0.05f, 0.016f}, 0.0f, MaterialKind::GlowCyan, {0.0f, 0.0f, -0.43f}, along_z);

      const auto points = std::array<glm::vec2, 4>{
        glm::vec2(0.045f, -0.14f), glm::vec2(0.075f, -0.3f), glm::vec2(0.045f, -0.42f), glm::vec2(0.012f, -0.5f)
      };
      for (i32 k = 0; k < 3; k++) {
        const auto angle = glm::half_pi<f32>() + static_cast<f32>(k) * glm::two_pi<f32>() / 3.0f;
        const auto radial = glm::vec2(std::cos(angle), std::sin(angle));
        for (usize s = 0; s + 1 < points.size(); s++) {
          const auto from = glm::vec3(radial * points[s].x, points[s].y);
          const auto to = glm::vec3(radial * points[s + 1].x, points[s + 1].y);
          const auto length = glm::length(to - from);
          add(
            "prong",
            capsule,
            {0.008f, length + 0.016f, 0.008f},
            0.0f,
            bone,
            (from + to) * 0.5f,
            rotation_between(glm::vec3(0.0f, 1.0f, 0.0f), (to - from) / length)
          );
        }
      }

      add("grip", bevel, {0.036f, 0.1f, 0.045f}, 0.008f, bone, grip, grip_tilt);
      break;
    }
    case WeaponKind::GrenadeLauncher: {
      add("body", bevel, {0.09f, 0.09f, 0.2f}, 0.01f, chitin, {0.0f, 0.02f, 0.06f}, identity);
      add("barrel", cylinder, {0.07f, 0.4f, 0.07f}, 0.0f, void_black, {0.0f, 0.03f, -0.22f}, along_z);
      add("muzzle", ring, {0.105f, 0.02f, 0.105f}, 0.7f, bronze, {0.0f, 0.03f, -0.42f}, along_z);
      add("bore_glow", cylinder, {0.04f, 0.004f, 0.04f}, 0.0f, glow, {0.0f, 0.03f, -0.421f}, along_z);
      add("drum", cylinder, {0.12f, 0.1f, 0.12f}, 0.0f, bronze, {0.0f, -0.02f, -0.05f}, along_z);
      add("drum_hub", cylinder, {0.04f, 0.12f, 0.04f}, 0.0f, abyss, {0.0f, -0.02f, -0.05f}, along_z);

      for (i32 i = 0; i < 6; i++) {
        const auto angle = static_cast<f32>(i) * glm::two_pi<f32>() / 6.0f;
        const auto position = glm::vec3(std::cos(angle) * 0.045f, -0.02f + std::sin(angle) * 0.045f, -0.05f);
        add("chamber", cylinder, {0.018f, 0.104f, 0.018f}, 0.0f, void_black, position, along_z);
      }

      add("sight", bevel, {0.02f, 0.04f, 0.05f}, 0.005f, bone, {0.0f, 0.1f, -0.1f}, identity);
      add("grip", bevel, {0.04f, 0.11f, 0.05f}, 0.008f, chitin, grip, grip_tilt);
      break;
    }
    case WeaponKind::PlasmaGun: {
      add("body", bevel, {0.06f, 0.07f, 0.22f}, 0.008f, abyss, {0.0f, 0.0f, 0.03f}, identity);
      add("body_facet", bevel, {0.036f, 0.03f, 0.18f}, 0.006f, abyss, {0.0f, 0.045f, 0.02f}, identity);
      add("fin", bevel, {0.012f, 0.07f, 0.2f}, 0.004f, bronze, {-0.04f, 0.0f, -0.12f}, identity);
      add("fin", bevel, {0.012f, 0.07f, 0.2f}, 0.004f, bronze, {0.04f, 0.0f, -0.12f}, identity);
      add("barrel", cylinder, {0.022f, 0.26f, 0.022f}, 0.0f, obsidian, {0.0f, 0.0f, -0.28f}, along_z);
      add("emitter", crystal, {0.034f, 0.14f, 0.034f}, 0.0f, MaterialKind::GlowCyan, {0.0f, 0.0f, -0.2f}, along_z);
      add("coil", ring, {0.085f, 0.012f, 0.085f}, 0.7f, bronze, {0.0f, 0.0f, -0.18f}, along_z);
      add("coil", ring, {0.07f, 0.012f, 0.07f}, 0.7f, bronze, {0.0f, 0.0f, -0.26f}, along_z);
      add("tip", crystal, {0.02f, 0.06f, 0.02f}, 0.0f, MaterialKind::GlowViolet, {0.0f, 0.0f, -0.43f}, along_z);
      add("vein", ShapeKind::Box, {0.008f, 0.006f, 0.16f}, 0.0f, MaterialKind::GlowViolet, {0.0f, 0.068f, 0.02f}, identity);
      add("grip", bevel, {0.036f, 0.1f, 0.045f}, 0.008f, bone, grip, grip_tilt);
      break;
    }
    default: break;
  }

  return root;
}

struct ArmSkin {
  MaterialKind sleeve = MaterialKind::VoidWeave;
  MaterialKind glove = MaterialKind::VoidBlack;
};

static auto arm_skin(ChampionKind kind) -> ArmSkin {
  switch (kind) {
    case ChampionKind::Monolith: return ArmSkin{.sleeve = MaterialKind::ChitinBasalt, .glove = MaterialKind::DarkBronze};
    case ChampionKind::Herald  : return ArmSkin{.sleeve = MaterialKind::AbyssChitin, .glove = MaterialKind::Bone};
    case ChampionKind::Acolyte :
    case ChampionKind::Count   : break;
  }

  return ArmSkin{};
}

static auto spawn_rifle_arms(
  Scene& scene, AssetLibrary& assets, flecs::entity root, ChampionKind champion, ankerl::svector<flecs::entity, 6>& out
) -> void {
  const auto skin = arm_skin(champion);
  const auto identity = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  const auto add_limb = [&](std::string_view name, glm::vec3 from, glm::vec3 to) -> void {
    const auto direction = to - from;
    const auto length = glm::length(direction);
    out.push_back(
      spawn_part(
        scene,
        assets,
        root,
        name,
        ShapeKey{.kind = ShapeKind::Capsule, .size = {0.036f, length + 0.036f, 0.036f}, .tile_size = 0.3f},
        skin.sleeve,
        (from + to) * 0.5f,
        rotation_between(glm::vec3(0.0f, 1.0f, 0.0f), direction / length),
        false
      )
    );
  };
  const auto add_glove = [&](std::string_view name, glm::vec3 size, glm::vec3 position) -> void {
    out.push_back(
      spawn_part(
        scene,
        assets,
        root,
        name,
        ShapeKey{.kind = ShapeKind::BeveledBox, .size = size, .tile_size = 0.2f, .detail = 0.015f},
        skin.glove,
        position,
        identity,
        false
      )
    );
  };

  const auto right_from = RIFLE_PISTOL_GRIP + glm::vec3(0.0f, -0.05f, 0.03f);
  const auto right_to = right_from + glm::vec3(0.04f, -0.24f, 0.07f);
  add_limb("viewmodel_right_sleeve", right_from, right_to);
  add_glove("viewmodel_right_glove", {0.06f, 0.09f, 0.075f}, RIFLE_PISTOL_GRIP + glm::vec3(0.0f, 0.005f, 0.005f));
  add_glove("viewmodel_left_glove", {0.078f, 0.06f, 0.10f}, RIFLE_HANDGUARD_GRIP + glm::vec3(0.0f, -0.025f, 0.0f));

  if (champion == ChampionKind::Monolith) {
    const auto direction = glm::normalize(right_to - right_from);
    out.push_back(
      spawn_part(
        scene,
        assets,
        root,
        "viewmodel_forearm_plate",
        ShapeKey{.kind = ShapeKind::BeveledBox, .size = {0.055f, 0.1f, 0.045f}, .tile_size = 0.2f, .detail = 0.01f},
        MaterialKind::DarkBronze,
        (right_from + right_to) * 0.5f + glm::vec3(0.0f, 0.03f, 0.0f),
        rotation_between(glm::vec3(0.0f, 1.0f, 0.0f), direction),
        false
      )
    );
  }
}

static auto spawn_arena_glove(
  Scene& scene,
  AssetLibrary& assets,
  flecs::entity root,
  ChampionKind champion,
  WeaponKind kind,
  ankerl::svector<flecs::entity, 6>& out
) -> void {
  out.push_back(
    spawn_part(
      scene,
      assets,
      root,
      "viewmodel_right_glove",
      ShapeKey{.kind = ShapeKind::BeveledBox, .size = {0.06f, 0.09f, 0.075f}, .tile_size = 0.2f, .detail = 0.015f},
      arm_skin(champion).glove,
      arena_grip_position(kind) + glm::vec3(0.0f, -0.005f, 0.005f),
      glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f),
      false
    )
  );
}

auto Viewmodel::set_champion(this Viewmodel& self, Scene& scene, AssetLibrary& assets, ChampionKind kind) -> void {
  ZoneScoped;

  for (auto& parts : self.arm_parts) {
    for (const auto part : parts) {
      if (part.is_alive()) {
        part.destruct();
      }
    }

    parts.clear();
  }

  self.champion = kind;
  if (!self.controller.owns(WeaponKind::Rifle)) {
    spawn_rifle_arms(scene, assets, self.roots[0], kind, self.arm_parts[0]);
  }

  for (usize i = 1; i < WEAPON_COUNT; i++) {
    if (self.controller.owns(static_cast<WeaponKind>(i))) {
      continue;
    }

    spawn_arena_glove(scene, assets, self.roots[i], kind, static_cast<WeaponKind>(i), self.arm_parts[i]);
  }
}

auto Viewmodel::build(this Viewmodel& self, Scene& scene, AssetLibrary& assets) -> void {
  const auto identity = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  self.controller.build(scene, assets);

  if (self.controller.owns(WeaponKind::Rifle)) {
    self.root = self.controller.root(WeaponKind::Rifle);
    self.roots[0] = self.root;
    self.flash = spawn_part(
      scene,
      assets,
      self.root,
      "muzzle_flash",
      ShapeKey{.kind = ShapeKind::Box, .size = {0.09f, 0.09f, 0.12f}, .tile_size = 0.1f},
      MaterialKind::MuzzleFlash,
      glm::vec3(0.0f, HIDDEN_Y, 0.0f),
      identity,
      false
    );
  } else {
    const auto rifle = build_rifle(scene, assets, flecs::entity{}, "viewmodel", false);
    self.root = rifle.root;
    self.flash = rifle.flash;
    self.roots[0] = rifle.root;
    self.spinners[0].push_back(
      Spinner{
        .entity = rifle.emitter,
        .axis = {0.0f, 0.0f, 1.0f},
        .speed = 1.5f,
        .base_rotation = rot_x(glm::half_pi<f32>()),
      }
    );
  }

  for (usize i = 1; i < WEAPON_COUNT; i++) {
    const auto kind = static_cast<WeaponKind>(i);
    if (self.controller.owns(kind)) {
      self.roots[i] = self.controller.root(kind);
      continue;
    }

    self.roots[i] = build_weapon_model(scene, assets, kind, flecs::entity{}, false, &self.spinners[i]);
    set_transform(self.roots[i], glm::vec3(0.0f, HIDDEN_Y, 0.0f), identity);
  }

  for (usize i = 0; i < WEAPON_COUNT; i++) {
    if (self.controller.owns(static_cast<WeaponKind>(i))) {
      continue;
    }

    const auto root = self.roots[i];
    if (auto* transform = root.try_get_mut<TransformComponent>()) {
      transform->scale = VIEWMODEL_SCALE;
      root.modified<TransformComponent>();
    }
  }

  self.set_champion(scene, assets, ChampionKind::Acolyte);
}

auto Viewmodel::place(this Viewmodel& self, const ViewmodelPose& pose) -> void {
  const auto hidden_position = glm::vec3(0.0f, HIDDEN_Y, 0.0f);
  const auto identity = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  if (!pose.is_visible) {
    if (!self.is_hidden) {
      for (const auto root : self.roots) {
        set_transform(root, hidden_position, identity);
      }

      self.controller.reset();
      self.is_hidden = true;
    }

    return;
  }

  self.is_hidden = false;

  if (pose.kind != self.shown_kind) {
    if (self.shown_kind < WeaponKind::Count) {
      set_transform(self.roots[static_cast<usize>(self.shown_kind)], hidden_position, identity);
    }

    self.shown_kind = pose.kind;
    self.controller.active = WeaponKind::Count;
  }

  const auto update_flash = [&self, &pose]() -> void {
    if (pose.is_flash_visible == self.is_flash_shown) {
      return;
    }

    self.is_flash_shown = pose.is_flash_visible;
    const auto local = pose.is_flash_visible ? RIFLE_FLASH_POSITION : glm::vec3(0.0f, HIDDEN_Y, 0.0f);
    set_transform(self.flash, local, glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f));
  };

  if (self.controller.owns(pose.kind)) {
    self.controller.update(pose);
    if (pose.kind == WeaponKind::Rifle) {
      update_flash();
    }

    return;
  }

  spin_parts(self.spinners[static_cast<usize>(pose.kind)], pose.time);

  if (pose.kind != WeaponKind::Rifle) {
    const auto kick = std::min(pose.kick_back, VIEWMODEL_MAX_ARENA_KICK);
    auto arena_offset = glm::vec3(0.18f, -0.23f, -0.38f);
    arena_offset.x += pose.bob.x * VIEWMODEL_BOB_SCALE;
    arena_offset.y += pose.bob.y * VIEWMODEL_BOB_SCALE + VIEWMODEL_KICK_RISE * kick;
    arena_offset.y -= VIEWMODEL_SWITCH_DROP * glm::clamp(pose.switch_blend, 0.0f, 1.0f);
    arena_offset.z += VIEWMODEL_KICK_DISTANCE * kick;

    const auto vent = pose.is_venting ? vent_pose(pose.vent_style, pose.vent_progress, pose.time) : VentPose{};
    arena_offset += vent.offset;

    const auto arena_rotation = glm::angleAxis(VIEWMODEL_HIP_YAW, glm::vec3(0.0f, 1.0f, 0.0f)) *
                                glm::angleAxis(VIEWMODEL_KICK_PITCH * kick + vent.pitch, glm::vec3(1.0f, 0.0f, 0.0f)) *
                                glm::angleAxis(vent.roll, glm::vec3(0.0f, 0.0f, 1.0f));
    set_transform(
      self.roots[static_cast<usize>(pose.kind)],
      pose.camera_position + pose.camera_rotation * arena_offset,
      pose.camera_rotation * arena_rotation
    );
    return;
  }

  const auto reload_phase = pose.is_reloading ? std::sin(glm::clamp(pose.reload_progress, 0.0f, 1.0f) * glm::pi<f32>())
                                              : 0.0f;

  auto offset = glm::vec3(0.17f, -0.22f, -0.4f);
  offset.x += pose.bob.x * VIEWMODEL_BOB_SCALE;
  offset.y += pose.bob.y * VIEWMODEL_BOB_SCALE;
  offset.z += VIEWMODEL_KICK_DISTANCE * pose.kick_back;
  offset.y += VIEWMODEL_KICK_RISE * pose.kick_back - VIEWMODEL_RELOAD_DROP * reload_phase;
  offset.y -= VIEWMODEL_SWITCH_DROP * glm::clamp(pose.switch_blend, 0.0f, 1.0f);

  const auto local_rotation = glm::angleAxis(VIEWMODEL_HIP_YAW, glm::vec3(0.0f, 1.0f, 0.0f)) *
                              glm::angleAxis(
                                VIEWMODEL_KICK_PITCH * pose.kick_back - VIEWMODEL_RELOAD_PITCH * reload_phase,
                                glm::vec3(1.0f, 0.0f, 0.0f)
                              ) *
                              glm::angleAxis(VIEWMODEL_RELOAD_ROLL * reload_phase, glm::vec3(0.0f, 0.0f, 1.0f));

  set_transform(self.root, pose.camera_position + pose.camera_rotation * offset, pose.camera_rotation * local_rotation);

  update_flash();
}

auto ImpactPool::build(this ImpactPool& self, Scene& scene, AssetLibrary& assets) -> void {
  const auto size = glm::vec3(IMPACT_SIZE_XZ, IMPACT_SIZE_Y, IMPACT_SIZE_XZ);
  const auto model = assets.model(ShapeKey{.kind = ShapeKind::Box, .size = size, .tile_size = IMPACT_SIZE_XZ});
  for (usize i = 0; i < IMPACT_COUNT; i++) {
    const auto name = std::string("impact_") + std::to_string(i);
    self.entities.push_back(
      assets.spawn_mesh(
        scene,
        MeshSpawnInfo{
          .name = name,
          .model_uuid = model,
          .material = MaterialKind::Impact,
          .position = {0.0f, HIDDEN_Y, 0.0f},
          .half_extents = size * 0.5f,
          .cast_shadows = false,
        }
      )
    );
  }
}

auto ImpactPool::place(this ImpactPool& self, glm::vec3 point, glm::vec3 normal) -> void {
  if (self.entities.empty()) {
    return;
  }

  const auto entity = self.entities[self.next];
  self.next = (self.next + 1) % self.entities.size();
  set_transform(entity, point + normal * IMPACT_LIFT, rotation_between(glm::vec3(0.0f, 1.0f, 0.0f), normal));
}
} // namespace ox::shooter
