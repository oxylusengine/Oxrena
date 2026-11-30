#include <algorithm>
#include <array>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>
#include <string>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Character.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/Weapon.hpp"

namespace ox::shooter {
constexpr auto PART_TILE = 0.4f;

constexpr auto HIP_HEIGHT = 0.95f;
constexpr auto SPINE_OFFSET = 0.08f;
constexpr auto CHEST_OFFSET = 0.14f;
constexpr auto NECK_OFFSET = 0.31f;
constexpr auto HEAD_OFFSET = 0.08f;
constexpr auto SHOULDER_X = 0.25f;
constexpr auto SHOULDER_Y = 0.22f;
constexpr auto THIGH_X = 0.115f;
constexpr auto THIGH_Y = -0.03f;
constexpr auto THIGH_LENGTH = 0.45f;
constexpr auto SHIN_LENGTH = 0.43f;
constexpr auto UPPER_ARM_LENGTH = 0.29f;
constexpr auto FOREARM_LENGTH = 0.27f;

constexpr auto REFERENCE_RUN_SPEED = 5.0f;
constexpr auto STRIDE_LENGTH = 3.0f;
constexpr auto LEG_SWING_DEGREES = 35.0f;
constexpr auto KICK_DECAY = 16.0f;
constexpr auto BLEND_RATE = 10.0f;
constexpr auto DEATH_BLEND_RATE = 4.0f;

constexpr auto ACCENT_BLEND_RATE = 18.0f;
constexpr auto ACCENT_SCALE_GAIN = 0.5f;
constexpr auto ACCENT_LIGHT_BASE = 1.5f;
constexpr auto ACCENT_LIGHT_GAIN = 10.0f;
constexpr auto ACCENT_LIGHT_RADIUS = 3.0f;
constexpr auto SWAY_DEGREES = 8.0f;
constexpr auto SWAY_MOVE_GAIN = 0.5f;

auto champion_name(ChampionKind kind) -> std::string_view {
  switch (kind) {
    case ChampionKind::Acolyte : return "VOID-BOUND ACOLYTE";
    case ChampionKind::Monolith: return "ELDRED MONOLITH";
    case ChampionKind::Herald  : return "STAR-SPAWN HERALD";
    case ChampionKind::Count   : break;
  }

  return {};
}

auto spawn_pivot(Scene& scene, flecs::entity parent, std::string_view name, glm::vec3 position) -> flecs::entity {
  // names are unique per parent in flecs, so the left and right limbs need the parent-scoped name
  const auto pivot = scene.create_entity(scene.safe_entity_name(std::string(name), parent), false);
  pivot.set<TransformComponent>({.position = position});
  if (parent.is_valid()) {
    pivot.child_of(parent);
    pivot.modified<TransformComponent>();
  }

  return pivot;
}

auto spawn_part(
  Scene& scene,
  AssetLibrary& assets,
  flecs::entity parent,
  std::string_view name,
  const ShapeKey& key,
  MaterialKind material,
  glm::vec3 position,
  const glm::quat& rotation,
  bool is_shadow_caster
) -> flecs::entity {
  const auto is_round = key.kind == ShapeKind::Cylinder || key.kind == ShapeKind::Capsule ||
                        key.kind == ShapeKind::HexColumn;
  const auto half_extents = is_round ? glm::vec3(key.size.x, key.size.y * 0.5f, key.size.z) : key.size * 0.5f;
  return assets.spawn_mesh(
    scene,
    MeshSpawnInfo{
      .name = name,
      .model_uuid = assets.model(key),
      .material = material,
      .position = position,
      .rotation = rotation,
      .half_extents = half_extents,
      .cast_shadows = is_shadow_caster,
      .parent = parent,
    }
  );
}

static auto set_rotation(flecs::entity entity, const glm::quat& rotation) -> void {
  auto* transform = entity.try_get_mut<TransformComponent>();
  if (transform == nullptr) {
    return;
  }

  transform->rotation = rotation;
  entity.modified<TransformComponent>();
}

static auto euler_rotation(glm::vec3 degrees) -> glm::quat {
  const auto radians = glm::radians(degrees);
  return glm::angleAxis(radians.z, glm::vec3(0.0f, 0.0f, 1.0f)) *
         glm::angleAxis(radians.y, glm::vec3(0.0f, 1.0f, 0.0f)) *
         glm::angleAxis(radians.x, glm::vec3(1.0f, 0.0f, 0.0f));
}

static auto is_glow(MaterialKind material) -> bool {
  return material == MaterialKind::GlowRed || material == MaterialKind::GlowAmber ||
         material == MaterialKind::GlowCyan || material == MaterialKind::GlowGreen ||
         material == MaterialKind::GlowViolet;
}

struct ArmSolution {
  glm::quat upper = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  glm::quat fore = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
};

static auto solve_arm(glm::vec3 shoulder, glm::vec3 target, glm::vec3 bend_hint) -> ArmSolution {
  const auto down = glm::vec3(0.0f, -1.0f, 0.0f);
  auto delta = target - shoulder;
  if (glm::dot(delta, delta) < 1.0e-6f) {
    delta = down * 0.1f;
  }

  const auto reach = std::clamp(glm::length(delta), 0.08f, (UPPER_ARM_LENGTH + FOREARM_LENGTH) * 0.995f);
  const auto direction = glm::normalize(delta);
  const auto along = (UPPER_ARM_LENGTH * UPPER_ARM_LENGTH - FOREARM_LENGTH * FOREARM_LENGTH + reach * reach) /
                     (2.0f * reach);
  const auto height = std::sqrt(std::max(UPPER_ARM_LENGTH * UPPER_ARM_LENGTH - along * along, 0.0f));

  auto bend = bend_hint - direction * glm::dot(bend_hint, direction);
  bend = glm::dot(bend, bend) > 1.0e-6f ? glm::normalize(bend) : down;

  const auto elbow = shoulder + direction * along + bend * height;
  const auto wrist = shoulder + direction * reach;
  const auto upper = rotation_between(down, glm::normalize(elbow - shoulder));
  const auto fore = rotation_between(down, glm::inverse(upper) * glm::normalize(wrist - elbow));
  return ArmSolution{.upper = upper, .fore = fore};
}

struct PartBuilder {
  Scene& scene;
  AssetLibrary& assets;
  CharacterRig& rig;

  auto part(
    this const PartBuilder& self,
    flecs::entity parent,
    std::string_view name,
    ShapeKind kind,
    glm::vec3 size,
    f32 detail,
    MaterialKind material,
    glm::vec3 position,
    glm::vec3 euler_degrees = glm::vec3(0.0f)
  ) -> flecs::entity {
    return spawn_part(
      self.scene,
      self.assets,
      parent,
      name,
      ShapeKey{.kind = kind, .size = size, .tile_size = PART_TILE, .detail = detail},
      material,
      position,
      euler_rotation(euler_degrees),
      !is_glow(material)
    );
  }

  auto capsule(
    this const PartBuilder& self,
    flecs::entity parent,
    std::string_view name,
    f32 radius,
    f32 length,
    MaterialKind material,
    glm::vec3 position,
    glm::vec3 euler_degrees = glm::vec3(0.0f)
  ) -> flecs::entity {
    return self.part(
      parent,
      name,
      ShapeKind::Capsule,
      glm::vec3(radius, length, radius),
      0.0f,
      material,
      position,
      euler_degrees
    );
  }

  // positive lean trails toward +z (back), the tilt grows by `curl_degrees` per segment
  auto chain(
    this const PartBuilder& self,
    flecs::entity parent,
    std::string_view name,
    glm::vec3 position,
    i32 segments,
    f32 radius,
    f32 length,
    f32 lean_degrees,
    f32 curl_degrees,
    MaterialKind material
  ) -> void {
    const auto pivot = spawn_pivot(self.scene, parent, name, position);
    self.rig.sway.push_back(pivot);

    auto cursor = glm::vec3(0.0f);
    for (i32 i = 0; i < segments; i++) {
      const auto tilt_degrees = lean_degrees + curl_degrees * static_cast<f32>(i);
      const auto tilt = glm::radians(tilt_degrees);
      const auto direction = glm::vec3(0.0f, -std::cos(tilt), std::sin(tilt));
      self.capsule(
        pivot,
        "filament",
        radius,
        length,
        material,
        cursor + direction * (length * 0.5f),
        glm::vec3(-tilt_degrees, 0.0f, 0.0f)
      );
      cursor += direction * (length - radius * 2.0f);
    }
  }
};

struct AcolyteStrip {
  glm::vec2 position = {};
  glm::vec2 tilt_degrees = {};
  f32 length = 0.0f;
};

static auto build_skeleton(Scene& scene, AssetLibrary& assets, flecs::entity root, CharacterRig& rig) -> void {
  rig.hips = spawn_pivot(scene, root, "hips", glm::vec3(0.0f, HIP_HEIGHT, 0.0f));

  for (usize side = 0; side < 2; side++) {
    const auto sign = side == 0 ? -1.0f : 1.0f;
    auto& leg = rig.legs[side];
    leg.thigh = spawn_pivot(scene, rig.hips, "thigh", glm::vec3(sign * THIGH_X, THIGH_Y, 0.0f));
    leg.shin = spawn_pivot(scene, leg.thigh, "shin", glm::vec3(0.0f, -THIGH_LENGTH, 0.0f));
    leg.foot = spawn_pivot(scene, leg.shin, "foot", glm::vec3(0.0f, -SHIN_LENGTH, 0.0f));
  }

  rig.spine = spawn_pivot(scene, rig.hips, "spine", glm::vec3(0.0f, SPINE_OFFSET, 0.0f));
  rig.chest = spawn_pivot(scene, rig.spine, "chest", glm::vec3(0.0f, CHEST_OFFSET, 0.0f));
  rig.neck = spawn_pivot(scene, rig.chest, "neck", glm::vec3(0.0f, NECK_OFFSET, 0.0f));
  rig.head = spawn_pivot(scene, rig.neck, "head", glm::vec3(0.0f, HEAD_OFFSET, 0.0f));

  for (usize side = 0; side < 2; side++) {
    const auto sign = side == 0 ? -1.0f : 1.0f;
    auto& arm = rig.arms[side];
    arm.shoulder = spawn_pivot(scene, rig.chest, "shoulder", glm::vec3(sign * SHOULDER_X, SHOULDER_Y, 0.0f));
    arm.upper = spawn_pivot(scene, arm.shoulder, "upper_arm", glm::vec3(0.0f));
    arm.fore = spawn_pivot(scene, arm.upper, "forearm", glm::vec3(0.0f, -UPPER_ARM_LENGTH, 0.0f));
    arm.hand = spawn_pivot(scene, arm.fore, "hand", glm::vec3(0.0f, -FOREARM_LENGTH, 0.0f));
  }

  const auto rifle = build_rifle(scene, assets, rig.chest, "bot_rifle", true);
  rig.rifle = rifle.root;
  rig.flash = rifle.flash;
  if (auto* transform = rig.rifle.try_get_mut<TransformComponent>()) {
    transform->scale = glm::vec3(1.35f, 1.35f, 0.9f);
    rig.rifle.modified<TransformComponent>();
  }
}

static auto build_acolyte(const PartBuilder& b) -> void {
  auto& rig = b.rig;
  const auto weave = MaterialKind::VoidWeave;
  const auto black = MaterialKind::VoidBlack;
  const auto rune = MaterialKind::RunePlate;
  const auto bevel = ShapeKind::BeveledBox;

  b.part(rig.hips, "pelvis", bevel, {0.36f, 0.18f, 0.24f}, 0.03f, weave, {0.0f, 0.02f, 0.0f});

  for (usize side = 0; side < 2; side++) {
    const auto& leg = rig.legs[side];
    b.capsule(leg.thigh, "thigh_mesh", 0.09f, 0.5f, weave, {0.0f, -0.22f, 0.0f});
    b.capsule(leg.shin, "shin_mesh", 0.07f, 0.5f, weave, {0.0f, -0.21f, 0.0f});
    b.part(leg.foot, "boot", bevel, {0.115f, 0.115f, 0.3f}, 0.02f, black, {0.0f, 0.015f, -0.06f});

    const auto& arm = rig.arms[side];
    b.capsule(arm.upper, "upper_arm_mesh", 0.068f, 0.34f, weave, {0.0f, -0.14f, 0.0f});
    b.capsule(arm.fore, "forearm_mesh", 0.055f, 0.32f, weave, {0.0f, -0.13f, 0.0f});
    b.part(arm.hand, "glove", bevel, {0.085f, 0.105f, 0.105f}, 0.02f, black, {0.0f, -0.04f, 0.0f});
  }

  const auto strips = std::array{
    AcolyteStrip{{-0.08f, -0.13f}, {-6.0f, 3.0f}, 0.34f},
    AcolyteStrip{{0.07f, -0.135f}, {-9.0f, -4.0f}, 0.28f},
    AcolyteStrip{{-0.07f, 0.13f}, {8.0f, -3.0f}, 0.32f},
    AcolyteStrip{{0.08f, 0.135f}, {6.0f, 4.0f}, 0.36f},
    AcolyteStrip{{-0.195f, 0.0f}, {0.0f, -8.0f}, 0.30f},
    AcolyteStrip{{0.2f, 0.01f}, {2.0f, 9.0f}, 0.26f},
  };
  for (const auto& strip : strips) {
    b.part(
      rig.hips,
      "waist_strip",
      bevel,
      {0.075f, strip.length, 0.014f},
      0.003f,
      weave,
      {strip.position.x, -0.06f - strip.length * 0.5f, strip.position.y},
      {strip.tilt_degrees.x, 0.0f, strip.tilt_degrees.y}
    );
  }

  b.capsule(rig.chest, "torso_core", 0.15f, 0.56f, weave, {0.0f, 0.05f, 0.0f});
  b.part(rig.chest, "ribcage", bevel, {0.46f, 0.3f, 0.26f}, 0.06f, weave, {0.0f, 0.15f, 0.0f});
  b.capsule(rig.arms[0].upper, "deltoid", 0.09f, 0.2f, weave, {0.0f, -0.02f, 0.0f});
  b.capsule(rig.arms[1].upper, "deltoid", 0.09f, 0.2f, weave, {0.0f, -0.02f, 0.0f});
  b.part(rig.chest, "shoulder_plate", bevel, {0.22f, 0.04f, 0.24f}, 0.01f, rune, {-0.31f, 0.35f, 0.0f}, {0.0f, 0.0f, 12.0f});
  b.part(rig.chest, "shoulder_plate", bevel, {0.22f, 0.04f, 0.24f}, 0.01f, rune, {0.31f, 0.35f, 0.0f}, {0.0f, 0.0f, -12.0f});
  b.part(rig.chest, "chest_plate", bevel, {0.32f, 0.3f, 0.03f}, 0.008f, rune, {0.0f, 0.13f, -0.205f});
  b.part(rig.chest, "back_plate", bevel, {0.32f, 0.3f, 0.03f}, 0.008f, rune, {0.0f, 0.12f, 0.205f});
  b.part(rig.arms[0].fore, "forearm_plate", bevel, {0.02f, 0.12f, 0.06f}, 0.005f, rune, {-0.1f, -0.13f, 0.0f});

  b.chain(rig.chest, "filament_left_a", {-0.34f, 0.3f, 0.06f}, 3, 0.02f, 0.2f, 18.0f, 10.0f, black);
  b.chain(rig.chest, "filament_left_b", {-0.3f, 0.27f, 0.13f}, 2, 0.02f, 0.2f, 30.0f, 8.0f, black);
  b.chain(rig.chest, "filament_left_c", {-0.37f, 0.23f, 0.0f}, 3, 0.02f, 0.2f, 12.0f, 14.0f, black);
  b.chain(rig.chest, "filament_right", {0.33f, 0.29f, 0.08f}, 3, 0.02f, 0.2f, 22.0f, 10.0f, black);

  b.capsule(rig.neck, "neck_mesh", 0.06f, 0.16f, weave, {0.0f, 0.02f, 0.0f});
  b.part(rig.head, "mask", bevel, {0.17f, 0.27f, 0.19f}, 0.05f, black, {0.0f, 0.10f, 0.0f});
  b.part(rig.head, "hood", bevel, {0.2f, 0.23f, 0.13f}, 0.04f, weave, {0.0f, 0.12f, 0.09f});
  rig.accent = b.part(
    rig.head,
    "eye_aperture",
    ShapeKind::Crystal,
    {0.03f, 0.08f, 0.02f},
    0.0f,
    MaterialKind::GlowRed,
    {0.0f, 0.12f, -0.1f}
  );
}

static auto build_monolith(const PartBuilder& b) -> void {
  auto& rig = b.rig;
  const auto chitin = MaterialKind::ChitinBasalt;
  const auto obsidian = MaterialKind::Obsidian;
  const auto bronze = MaterialKind::DarkBronze;
  const auto bone = MaterialKind::Bone;
  const auto red = MaterialKind::GlowRed;
  const auto bevel = ShapeKind::BeveledBox;

  b.part(rig.hips, "pelvis", bevel, {0.48f, 0.23f, 0.33f}, 0.04f, chitin, {0.0f, 0.02f, 0.0f});

  for (usize side = 0; side < 2; side++) {
    const auto sign = side == 0 ? -1.0f : 1.0f;
    const auto& leg = rig.legs[side];
    b.capsule(leg.thigh, "thigh_mesh", 0.13f, 0.5f, chitin, {0.0f, -0.22f, 0.0f});
    b.capsule(leg.shin, "shin_mesh", 0.102f, 0.5f, chitin, {0.0f, -0.21f, 0.0f});
    b.part(leg.shin, "knee_plate", bevel, {0.21f, 0.15f, 0.11f}, 0.02f, bronze, {0.0f, 0.0f, -0.11f});
    b.part(leg.shin, "greave", bevel, {0.23f, 0.24f, 0.23f}, 0.02f, bronze, {0.0f, -0.2f, -0.015f});
    b.part(leg.foot, "boot", bevel, {0.21f, 0.17f, 0.39f}, 0.03f, chitin, {0.0f, 0.04f, -0.075f});

    const auto& arm = rig.arms[side];
    b.capsule(arm.upper, "upper_arm_mesh", 0.1f, 0.34f, chitin, {0.0f, -0.14f, 0.0f});
    b.capsule(arm.fore, "forearm_mesh", 0.084f, 0.32f, chitin, {0.0f, -0.13f, 0.0f});
    b.part(arm.fore, "bracer", bevel, {0.19f, 0.18f, 0.19f}, 0.02f, bronze, {0.0f, -0.12f, 0.0f});
    b.part(arm.hand, "glove", bevel, {0.14f, 0.14f, 0.15f}, 0.025f, chitin, {0.0f, -0.05f, 0.0f});

    b.part(rig.chest, "pauldron", bevel, {0.34f, 0.18f, 0.32f}, 0.03f, obsidian, {sign * 0.42f, 0.3f, 0.0f});
    b.part(rig.chest, "pauldron_cap", bevel, {0.25f, 0.1f, 0.25f}, 0.02f, chitin, {sign * 0.43f, 0.41f, 0.0f});
    b.part(rig.chest, "pauldron_trim", bevel, {0.03f, 0.18f, 0.33f}, 0.008f, bronze, {sign * 0.595f, 0.3f, 0.0f});
    b.part(rig.chest, "pauldron_rim", bevel, {0.33f, 0.03f, 0.31f}, 0.006f, bronze, {sign * 0.42f, 0.2f, 0.0f});
  }

  b.part(rig.chest, "torso_core", bevel, {0.52f, 0.56f, 0.33f}, 0.05f, chitin, {0.0f, 0.05f, 0.0f});
  b.part(rig.chest, "front_slab", bevel, {0.48f, 0.44f, 0.08f}, 0.02f, obsidian, {0.0f, 0.1f, -0.2f});
  b.part(rig.chest, "back_slab", bevel, {0.48f, 0.44f, 0.08f}, 0.02f, obsidian, {0.0f, 0.1f, 0.2f});
  b.part(rig.chest, "belt", bevel, {0.54f, 0.14f, 0.37f}, 0.03f, chitin, {0.0f, -0.2f, 0.0f});
  b.part(rig.chest, "core_frame", ShapeKind::Ring, {0.21f, 0.03f, 0.21f}, 0.55f, bronze, {0.0f, 0.19f, -0.245f}, {90.0f, 0.0f, 0.0f});
  rig.accent = b.part(rig.chest, "core_crystal", ShapeKind::Crystal, {0.1f, 0.16f, 0.07f}, 0.0f, red, {0.0f, 0.19f, -0.24f});

  b.capsule(rig.neck, "neck_mesh", 0.115f, 0.16f, chitin, {0.0f, 0.02f, 0.0f});
  b.part(rig.head, "skull_block", bevel, {0.25f, 0.19f, 0.24f}, 0.04f, chitin, {0.0f, 0.07f, 0.0f});
  b.part(rig.head, "brow", bevel, {0.27f, 0.05f, 0.11f}, 0.015f, chitin, {0.0f, 0.17f, -0.095f});

  struct Eye {
    glm::vec2 position = {};
    f32 size = 0.0f;
  };

  const auto eyes = std::array{
    Eye{{-0.06f, 0.10f}, 0.034f},
    Eye{{-0.015f, 0.115f}, 0.020f},
    Eye{{0.03f, 0.095f}, 0.038f},
    Eye{{0.07f, 0.12f}, 0.018f},
    Eye{{0.045f, 0.055f}, 0.026f},
  };
  for (const auto& eye : eyes) {
    b.part(
      rig.head,
      "eye",
      ShapeKind::Crystal,
      {eye.size, eye.size * 1.4f, eye.size * 0.6f},
      0.0f,
      red,
      {eye.position.x, eye.position.y, -0.122f}
    );
  }

  b.part(rig.head, "jaw", bevel, {0.19f, 0.04f, 0.13f}, 0.01f, bone, {0.0f, -0.04f, -0.06f});
  b.part(rig.head, "fang", ShapeKind::Obelisk, {0.035f, 0.09f, 0.035f}, 0.25f, bone, {-0.06f, -0.07f, -0.12f}, {180.0f, 0.0f, 0.0f});
  b.part(rig.head, "fang", ShapeKind::Obelisk, {0.035f, 0.09f, 0.035f}, 0.25f, bone, {0.06f, -0.07f, -0.12f}, {180.0f, 0.0f, 0.0f});
}

static auto build_herald(const PartBuilder& b) -> void {
  auto& rig = b.rig;
  const auto chitin = MaterialKind::AbyssChitin;
  const auto bone = MaterialKind::Bone;
  const auto bronze = MaterialKind::DarkBronze;
  const auto black = MaterialKind::VoidBlack;
  const auto bevel = ShapeKind::BeveledBox;

  b.part(rig.hips, "pelvis", bevel, {0.4f, 0.2f, 0.26f}, 0.03f, chitin, {0.0f, 0.02f, 0.0f});

  for (usize side = 0; side < 2; side++) {
    const auto sign = side == 0 ? -1.0f : 1.0f;
    const auto& leg = rig.legs[side];
    b.capsule(leg.thigh, "thigh_mesh", 0.104f, 0.5f, chitin, {0.0f, -0.22f, 0.0f});
    b.capsule(leg.shin, "shin_mesh", 0.08f, 0.5f, chitin, {0.0f, -0.21f, 0.0f});
    b.part(leg.foot, "boot", bevel, {0.135f, 0.13f, 0.32f}, 0.025f, chitin, {0.0f, 0.015f, -0.06f});
    b.part(leg.shin, "shin_rib", bevel, {0.16f, 0.02f, 0.035f}, 0.004f, bone, {0.0f, -0.15f, -0.07f});
    b.part(leg.shin, "shin_rib", bevel, {0.16f, 0.02f, 0.035f}, 0.004f, bone, {0.0f, -0.24f, -0.07f});
    b.part(rig.hips, "hip_gear", ShapeKind::Ring, {0.18f, 0.03f, 0.18f}, 0.5f, bronze, {sign * 0.24f, 0.0f, 0.0f}, {0.0f, 0.0f, 90.0f});

    const auto& arm = rig.arms[side];
    b.capsule(arm.upper, "upper_arm_mesh", 0.08f, 0.34f, chitin, {0.0f, -0.14f, 0.0f});
    b.capsule(arm.fore, "forearm_mesh", 0.066f, 0.32f, chitin, {0.0f, -0.13f, 0.0f});
    b.part(arm.fore, "forearm_rib", bevel, {0.135f, 0.018f, 0.03f}, 0.004f, bone, {0.0f, -0.08f, -0.058f});
    b.part(arm.fore, "forearm_rib", bevel, {0.135f, 0.018f, 0.03f}, 0.004f, bone, {0.0f, -0.16f, -0.058f});
    b.part(arm.hand, "glove", bevel, {0.1f, 0.12f, 0.12f}, 0.02f, chitin, {0.0f, -0.04f, 0.0f});
    b.part(rig.chest, "pauldron", bevel, {0.26f, 0.09f, 0.24f}, 0.02f, chitin, {sign * 0.33f, 0.33f, 0.0f}, {0.0f, 0.0f, -sign * 28.0f});
    b.part(rig.chest, "shoulder_gear", ShapeKind::HexColumn, {0.08f, 0.04f, 0.08f}, 0.0f, bronze, {sign * 0.37f, 0.2f, 0.0f}, {0.0f, 0.0f, 90.0f});
  }

  b.capsule(rig.chest, "torso_core", 0.175f, 0.56f, chitin, {0.0f, 0.05f, 0.0f});
  b.part(rig.chest, "thorax", bevel, {0.48f, 0.32f, 0.29f}, 0.07f, chitin, {0.0f, 0.15f, 0.0f});
  b.part(rig.chest, "abdomen_plate", bevel, {0.3f, 0.16f, 0.06f}, 0.02f, chitin, {0.0f, -0.1f, -0.16f});
  b.part(rig.chest, "chest_wedge", bevel, {0.36f, 0.28f, 0.07f}, 0.02f, chitin, {0.0f, 0.14f, -0.165f}, {-8.0f, 0.0f, 0.0f});
  for (i32 i = 0; i < 5; i++) {
    const auto step = static_cast<f32>(i);
    b.part(rig.chest, "back_rib", bevel, {0.42f - 0.04f * step, 0.028f, 0.045f}, 0.005f, bone, {0.0f, 0.28f - 0.065f * step, 0.16f});
  }

  b.capsule(rig.neck, "neck_mesh", 0.07f, 0.14f, chitin, {0.0f, 0.02f, 0.0f});
  b.part(rig.head, "skull", bevel, {0.19f, 0.23f, 0.22f}, 0.045f, chitin, {0.0f, 0.09f, 0.01f});

  for (i32 i = 0; i < 5; i++) {
    const auto offset = static_cast<f32>(i - 2);
    const auto spread = std::abs(offset);
    b.part(
      rig.head,
      "crown_crest",
      ShapeKind::Obelisk,
      {0.028f, 0.17f, 0.028f},
      0.2f,
      bone,
      {offset * 0.045f, 0.255f - 0.012f * spread, 0.04f + 0.012f * spread},
      {28.0f, 0.0f, -offset * 16.0f}
    );
  }

  rig.accent = b.part(rig.head, "crown_crystal", ShapeKind::Crystal, {0.03f, 0.065f, 0.03f}, 0.0f, MaterialKind::GlowRed, {0.0f, 0.215f, -0.04f});

  const auto leans = std::array{-8.0f, 6.0f, -4.0f, 10.0f};
  const auto curls = std::array{12.0f, -10.0f, 9.0f, -12.0f};
  for (usize i = 0; i < leans.size(); i++) {
    const auto x = (static_cast<f32>(i) - 1.5f) * 0.036f;
    b.chain(rig.head, "tentacle", {x, 0.0f, -0.07f}, 2, 0.014f, 0.15f, leans[i], curls[i], black);
  }
}

static auto attach_accent_light(Scene& scene, CharacterRig& rig) -> void {
  if (!rig.accent.is_valid()) {
    return;
  }

  const auto* transform = rig.accent.try_get<TransformComponent>();
  const auto accent_position = transform != nullptr ? transform->position : glm::vec3(0.0f);
  rig.accent_light = spawn_pivot(scene, rig.accent.parent(), "accent_light", accent_position + glm::vec3(0.0f, 0.0f, -0.06f));
  rig.accent_light.set<LightComponent>(
    {.type = LightComponent::LightType::Point,
     .color = glm::vec3(1.0f, 0.12f, 0.08f),
     .intensity = 0.0f,
     .radius = ACCENT_LIGHT_RADIUS,
     .cast_shadows = false}
  );
}

auto build_character(Scene& scene, AssetLibrary& assets, flecs::entity root, ChampionKind kind) -> CharacterRig {
  ZoneScoped;

  auto rig = CharacterRig{};
  rig.champion = kind;
  build_skeleton(scene, assets, root, rig);

  const auto builder = PartBuilder{.scene = scene, .assets = assets, .rig = rig};
  switch (kind) {
    case ChampionKind::Acolyte : build_acolyte(builder); break;
    case ChampionKind::Monolith: build_monolith(builder); break;
    case ChampionKind::Herald  : build_herald(builder); break;
    case ChampionKind::Count   : break;
  }

  attach_accent_light(scene, rig);
  return rig;
}

auto animate_character(CharacterRig& rig, const CharacterPose& pose, f32 dt) -> void {
  ZoneScoped;

  const auto identity = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  const auto axis_x = glm::vec3(1.0f, 0.0f, 0.0f);
  const auto axis_y = glm::vec3(0.0f, 1.0f, 0.0f);
  const auto axis_z = glm::vec3(0.0f, 0.0f, 1.0f);

  rig.time += dt;
  const auto blend = 1.0f - std::exp(-BLEND_RATE * dt);
  const auto speed_target = glm::clamp(pose.planar_speed / REFERENCE_RUN_SPEED, 0.0f, 1.0f);
  rig.speed_blend = glm::mix(rig.speed_blend, pose.is_dead ? 0.0f : speed_target, blend);
  rig.alive_blend = move_toward(rig.alive_blend, pose.is_dead ? 0.0f : 1.0f, dt * DEATH_BLEND_RATE);
  if (pose.planar_speed > 0.3f) {
    rig.move = glm::mix(rig.move, pose.move_direction, blend);
  }

  if (!pose.is_dead) {
    rig.phase = std::fmod(rig.phase + pose.planar_speed * dt / STRIDE_LENGTH * glm::two_pi<f32>(), glm::two_pi<f32>());
  }

  if (pose.is_firing) {
    rig.kick = 1.0f;
  }

  rig.kick *= std::exp(-KICK_DECAY * dt);

  const auto alive = rig.alive_blend;
  const auto dead = 1.0f - alive;
  const auto pitch = glm::clamp(pose.aim_pitch, -1.2f, 1.2f);

  auto move = rig.move;
  move = glm::dot(move, move) > 1.0e-4f ? glm::normalize(move) : glm::vec2(0.0f, 1.0f);
  const auto travel = glm::vec3(move.x, 0.0f, -move.y);
  const auto leg_axis = glm::normalize(glm::vec3(-travel.z, 0.0f, travel.x));

  const auto swing_amplitude = glm::radians(LEG_SWING_DEGREES) * rig.speed_blend * alive;
  for (usize side = 0; side < 2; side++) {
    const auto leg_phase = rig.phase + (side == 0 ? 0.0f : glm::pi<f32>());
    const auto swing = std::sin(leg_phase) * swing_amplitude;
    const auto knee = 0.06f + 0.85f * std::max(0.0f, std::cos(leg_phase)) * rig.speed_blend * alive + 0.3f * dead;
    const auto ankle = (knee - swing) * 0.7f;
    set_rotation(rig.legs[side].thigh, glm::angleAxis(swing, leg_axis));
    set_rotation(rig.legs[side].shin, glm::angleAxis(-knee, leg_axis));
    set_rotation(rig.legs[side].foot, glm::angleAxis(ankle, leg_axis));
  }

  const auto breath = std::sin(rig.time * 1.7f) * 0.012f;
  const auto bob = -std::abs(std::sin(rig.phase)) * 0.03f * rig.speed_blend;
  if (auto* hips = rig.hips.try_get_mut<TransformComponent>()) {
    hips->position = glm::vec3(0.0f, HIP_HEIGHT + bob, 0.0f);
    rig.hips.modified<TransformComponent>();
  }

  set_rotation(rig.spine, glm::angleAxis(std::sin(rig.phase) * 0.08f * rig.speed_blend * alive, axis_y));
  set_rotation(rig.chest, glm::angleAxis(-0.1f * rig.speed_blend + pitch * 0.5f + breath, axis_x));
  set_rotation(rig.head, glm::angleAxis(pitch * 0.3f - 0.5f * dead, axis_x));
  set_rotation(rig.neck, identity);

  const auto rifle_rotation = glm::angleAxis(pitch * 0.5f + rig.kick * 0.05f - 0.7f * dead, axis_x);
  const auto rifle_position = glm::vec3(0.06f, 0.12f - 0.1f * dead + 0.008f * rig.kick, -0.18f + 0.045f * rig.kick);
  if (auto* rifle = rig.rifle.try_get_mut<TransformComponent>()) {
    rifle->position = rifle_position;
    rifle->rotation = rifle_rotation;
    rig.rifle.modified<TransformComponent>();
  }

  const auto grips = std::array<glm::vec3, 2>{RIFLE_HANDGUARD_GRIP, RIFLE_PISTOL_GRIP};
  const auto limp_fore = glm::angleAxis(-0.25f, axis_x);
  for (usize side = 0; side < 2; side++) {
    const auto sign = side == 0 ? -1.0f : 1.0f;
    const auto shoulder = glm::vec3(sign * SHOULDER_X, SHOULDER_Y, 0.0f);
    const auto target = rifle_position + rifle_rotation * grips[side];
    const auto solution = solve_arm(shoulder, target, glm::vec3(sign * 0.5f, -1.0f, 0.4f));
    set_rotation(rig.arms[side].upper, glm::slerp(identity, solution.upper, alive));
    set_rotation(rig.arms[side].fore, glm::slerp(limp_fore, solution.fore, alive));
  }

  const auto sway_amplitude = glm::radians(SWAY_DEGREES) * (1.0f + SWAY_MOVE_GAIN * rig.speed_blend);
  for (usize i = 0; i < rig.sway.size(); i++) {
    const auto offset = static_cast<f32>(i);
    const auto sway_phase = rig.time * 1.3f + offset * 1.7f;
    const auto sway_x = std::sin(sway_phase) * sway_amplitude;
    const auto sway_z = std::sin(sway_phase * 0.8f + 1.1f + offset) * sway_amplitude * 0.75f;
    set_rotation(rig.sway[i], glm::angleAxis(sway_z, axis_z) * glm::angleAxis(sway_x, axis_x));
  }

  const auto accent_blend = 1.0f - std::exp(-ACCENT_BLEND_RATE * dt);
  rig.accent_level = glm::mix(rig.accent_level, glm::clamp(pose.accent, 0.0f, 1.0f), accent_blend);
  if (auto* accent = rig.accent.try_get_mut<TransformComponent>()) {
    accent->scale = glm::vec3(1.0f + ACCENT_SCALE_GAIN * rig.accent_level);
    rig.accent.modified<TransformComponent>();
  }

  if (auto* light = rig.accent_light.try_get_mut<LightComponent>()) {
    light->intensity = (ACCENT_LIGHT_BASE + ACCENT_LIGHT_GAIN * rig.accent_level) * alive;
  }
}
} // namespace ox::shooter
