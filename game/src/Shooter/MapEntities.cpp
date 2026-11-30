#include <algorithm>
#include <ankerl/svector.h>
#include <cmath>
#include <flecs.h>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <span>
#include <string_view>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/Character.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/MapEntities.hpp"
#include "Shooter/Arsenal.hpp"
#include "Shooter/ItemAnimationSystem.hpp"
#include "Shooter/ItemVisuals.hpp"

namespace ox::shooter {
constexpr auto TILE = 0.5f;

constexpr auto JUMP_PAD_RETRIGGER_FRACTION = 0.6f;
constexpr auto JUMP_PAD_REACH_BELOW = 0.4f;
constexpr auto JUMP_PAD_MOMENTUM_KEPT = 0.25f;
constexpr auto SPEED_PAD_LATERAL_KEPT = 0.5f;
constexpr auto SPEED_PAD_MIN_ENTRY_SPEED = 1.0f;
constexpr auto SPEED_PAD_MIN_GAIN = 0.5f;

constexpr auto SMALL_HEALTH_AMOUNT = 25.0f;
constexpr auto MEDIUM_HEALTH_AMOUNT = 50.0f;
constexpr auto MEGA_HEALTH_AMOUNT = 100.0f;
constexpr auto MEGA_HEALTH_CAP = 200.0f;
constexpr auto ARMOR_SHARD_AMOUNT = 10.0f;
constexpr auto HEAVY_ARMOR_AMOUNT = 100.0f;

static auto identity_rotation() -> glm::quat { return glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f); }

static auto spawn_shape(
  Scene& scene,
  AssetLibrary& assets,
  flecs::entity parent,
  std::string_view name,
  ShapeKind kind,
  glm::vec3 size,
  f32 detail,
  MaterialKind material,
  glm::vec3 position,
  bool is_shadow_caster = false
) -> flecs::entity {
  return spawn_part(
    scene,
    assets,
    parent,
    name,
    ShapeKey{.kind = kind, .size = size, .tile_size = TILE, .detail = detail},
    material,
    position,
    identity_rotation(),
    is_shadow_caster
  );
}

static auto place_item_visual(const ItemSpawnerComponent& item) -> void { animate_item(item.visual); }

static auto hide_item_visual(const ItemSpawnerComponent& item) -> void { hide_item(item.visual); }

static auto apply_pickup(const ItemSpawnerComponent& item, const MapActor& actor) -> i32 {
  const auto gain_health = [&actor](f32 amount, f32 cap) -> i32 {
    const auto gained = std::min(amount, cap - actor.health->current);
    if (gained <= 0.0f) {
      return 0;
    }

    actor.health->current += gained;
    return std::max(1, static_cast<i32>(std::lround(gained)));
  };
  const auto gain_armor = [&actor](f32 amount) -> i32 {
    const auto gained = std::min(amount, actor.health->armor_max - actor.health->armor);
    if (gained <= 0.0f) {
      return 0;
    }

    actor.health->armor += gained;
    return std::max(1, static_cast<i32>(std::lround(gained)));
  };
  const auto grant_weapon = [&actor](WeaponKind kind) -> i32 {
    return actor.arsenal != nullptr ? actor.arsenal->grant(kind, weapon_stats(kind).pickup_ammo) : 0;
  };

  switch (item.kind) {
    case ItemKind::HealthSmall    : return gain_health(SMALL_HEALTH_AMOUNT, actor.health->max);
    case ItemKind::HealthMedium   : return gain_health(MEDIUM_HEALTH_AMOUNT, actor.health->max);
    case ItemKind::MegaHealth     : return gain_health(MEGA_HEALTH_AMOUNT, MEGA_HEALTH_CAP);
    case ItemKind::ArmorShard     : return gain_armor(ARMOR_SHARD_AMOUNT);
    case ItemKind::HeavyArmor     : return gain_armor(HEAVY_ARMOR_AMOUNT);
    case ItemKind::RocketLauncher : return grant_weapon(WeaponKind::RocketLauncher);
    case ItemKind::Railgun        : return grant_weapon(WeaponKind::Railgun);
    case ItemKind::Shotgun        : return grant_weapon(WeaponKind::Shotgun);
    case ItemKind::LightningGun   : return grant_weapon(WeaponKind::LightningGun);
    case ItemKind::GrenadeLauncher: return grant_weapon(WeaponKind::GrenadeLauncher);
    case ItemKind::PlasmaGun      : return grant_weapon(WeaponKind::PlasmaGun);
  }

  return 0;
}

template <typename T>
static auto collect_entities(Scene& scene) -> ankerl::svector<flecs::entity, 32> {
  auto entities = ankerl::svector<flecs::entity, 32>{};
  scene.world.each([&entities](flecs::entity entity, T&) -> void { entities.push_back(entity); });
  return entities;
}

static auto collect_item_spawners(Scene& scene) -> ankerl::svector<flecs::entity, 32> {
  auto spawners = collect_entities<ItemSpawnerComponent>(scene);
  std::ranges::sort(spawners, [](flecs::entity a, flecs::entity b) -> bool { return a.id() < b.id(); });
  return spawners;
}

static auto is_item_useful(const ItemSpawnerComponent& item, const MapActor& actor) -> bool {
  const auto needs_weapon = [&actor](WeaponKind kind) -> bool {
    if (actor.arsenal == nullptr) {
      return false;
    }

    const auto index = static_cast<usize>(kind);
    return !actor.arsenal->is_owned[index] || actor.arsenal->ammo[index] < weapon_stats(kind).max_ammo;
  };

  switch (item.kind) {
    case ItemKind::HealthSmall    :
    case ItemKind::HealthMedium   : return actor.health->current < actor.health->max;
    case ItemKind::MegaHealth     : return actor.health->current < MEGA_HEALTH_CAP;
    case ItemKind::ArmorShard     :
    case ItemKind::HeavyArmor     : return actor.health->armor < actor.health->armor_max;
    case ItemKind::RocketLauncher : return needs_weapon(WeaponKind::RocketLauncher);
    case ItemKind::Railgun        : return needs_weapon(WeaponKind::Railgun);
    case ItemKind::Shotgun        : return needs_weapon(WeaponKind::Shotgun);
    case ItemKind::LightningGun   : return needs_weapon(WeaponKind::LightningGun);
    case ItemKind::GrenadeLauncher: return needs_weapon(WeaponKind::GrenadeLauncher);
    case ItemKind::PlasmaGun      : return needs_weapon(WeaponKind::PlasmaGun);
  }

  return false;
}

auto item_name(ItemKind kind) -> std::string_view {
  switch (kind) {
    case ItemKind::HealthSmall    : return "HEALTH +25";
    case ItemKind::HealthMedium   : return "HEALTH +50";
    case ItemKind::MegaHealth     : return "MEGA HEALTH";
    case ItemKind::ArmorShard     : return "ARMOR SHARD";
    case ItemKind::HeavyArmor     : return "HEAVY ARMOR";
    case ItemKind::RocketLauncher : return "ABYSSAL LAUNCHER";
    case ItemKind::Railgun        : return "SINGULARITY NEEDLE";
    case ItemKind::Shotgun        : return "THE MAW";
    case ItemKind::LightningGun   : return "STORM TENDRIL";
    case ItemKind::GrenadeLauncher: return "GRAVE MORTAR";
    case ItemKind::PlasmaGun      : return "NOVA CASTER";
  }

  return "";
}

auto item_respawn_time(ItemKind kind) -> f32 {
  switch (kind) {
    case ItemKind::HealthSmall : return 15.0f;
    case ItemKind::HealthMedium: return 20.0f;
    case ItemKind::MegaHealth  : return 35.0f;
    case ItemKind::ArmorShard  : return 15.0f;
    case ItemKind::HeavyArmor  : return 25.0f;
    default                    : return 10.0f;
  }
}

auto jump_pad_velocity(glm::vec3 from, glm::vec3 to, f32 flight_time, f32 gravity) -> glm::vec3 {
  const auto delta = to - from;
  return glm::vec3(
    delta.x / flight_time,
    (delta.y + 0.5f * gravity * flight_time * flight_time) / flight_time,
    delta.z / flight_time
  );
}

auto spawn_jump_pad(Scene& scene, AssetLibrary& assets, const JumpPadInfo& info) -> flecs::entity {
  ZoneScoped;

  auto root = spawn_pivot(scene, flecs::entity{}, "jump_pad", info.position);
  spawn_shape(
    scene,
    assets,
    root,
    "jump_pad_base",
    ShapeKind::Cylinder,
    {1.1f, 0.07f, 1.1f},
    0.0f,
    MaterialKind::GunMetal,
    {0.0f, 0.035f, 0.0f}
  );
  spawn_shape(
    scene,
    assets,
    root,
    "jump_pad_ring",
    ShapeKind::Ring,
    {2.0f, 0.012f, 2.0f},
    0.82f,
    MaterialKind::GlowCyan,
    {0.0f, 0.08f, 0.0f}
  );
  spawn_shape(
    scene,
    assets,
    root,
    "jump_pad_chevron",
    ShapeKind::Chevron,
    {0.9f, 0.012f, 0.6f},
    0.25f,
    MaterialKind::GlowCyan,
    {0.0f, 0.08f, 0.0f}
  );

  auto light = spawn_pivot(scene, root, "jump_pad_light", glm::vec3(0.0f, 0.6f, 0.0f));
  light.set<LightComponent>(
    {.type = LightComponent::LightType::Point,
     .color = glm::vec3(0.2f, 0.85f, 1.0f),
     .intensity = 3.0f,
     .radius = 5.0f,
     .cast_shadows = false}
  );

  root.set<JumpPadComponent>(
    {.destination = info.destination,
     .flight_time = info.flight_time,
     .launch_velocity = jump_pad_velocity(info.position, info.destination, info.flight_time),
     .trigger_half_extents = glm::vec3(1.1f, 0.7f, 1.1f)}
  );
  return root;
}

auto spawn_speed_pad(Scene& scene, AssetLibrary& assets, const SpeedPadInfo& info) -> flecs::entity {
  ZoneScoped;

  auto root = spawn_pivot(scene, flecs::entity{}, "speed_pad", info.position);
  set_transform(root, info.position, yaw_rotation(info.yaw));

  spawn_shape(
    scene,
    assets,
    root,
    "speed_pad_panel",
    ShapeKind::Box,
    {info.size.x, 0.07f, info.size.y},
    0.0f,
    MaterialKind::GunMetal,
    {0.0f, 0.035f, 0.0f}
  );

  // two chevrons per half, each pair pointing out of its end of the strip
  const auto spacing = info.size.y / 5.0f;
  const auto chevron = ShapeKey{
    .kind = ShapeKind::Chevron,
    .size = {info.size.x * 0.55f, 0.012f, std::min(spacing * 0.7f, 1.0f)},
    .tile_size = TILE,
    .detail = 0.22f,
  };
  for (i32 i = 0; i < 4; i++) {
    const auto is_front = i < 2;
    const auto distance = (0.6f + static_cast<f32>(i % 2)) * spacing;
    spawn_part(
      scene,
      assets,
      root,
      "speed_pad_chevron",
      chevron,
      MaterialKind::GlowAmber,
      {0.0f, 0.08f, is_front ? -distance : distance},
      yaw_rotation(is_front ? 0.0f : glm::pi<f32>()),
      false
    );
  }

  root.set<SpeedPadComponent>(
    {.direction = yaw_forward(info.yaw),
     .velocity_multiplier = info.velocity_multiplier,
     .trigger_half_extents = glm::vec3(info.size.x * 0.5f, 0.8f, info.size.y * 0.5f)}
  );
  return root;
}

auto spawn_item_spawner(Scene& scene, AssetLibrary& assets, const ItemSpawnerInfo& info) -> flecs::entity {
  ZoneScoped;

  auto root = spawn_pivot(scene, flecs::entity{}, "item_spawner", info.position);
  const auto glow = item_glow(info.kind);
  spawn_shape(
    scene,
    assets,
    root,
    "item_pedestal",
    ShapeKind::Cylinder,
    {0.55f, 0.07f, 0.55f},
    0.0f,
    MaterialKind::GunMetal,
    {0.0f, 0.035f, 0.0f}
  );
  spawn_shape(
    scene,
    assets,
    root,
    "item_pedestal_ring",
    ShapeKind::Ring,
    {1.0f, 0.012f, 1.0f},
    0.8f,
    glow,
    {0.0f, 0.08f, 0.0f}
  );

  const auto is_heavy = info.kind == ItemKind::MegaHealth || info.kind == ItemKind::HeavyArmor;
  const auto visual = build_item_visual(scene, assets, root, info.kind);
  if (auto* animation = visual.try_get_mut<ItemAnimationComponent>()) {
    animation->phase = info.position.x * 0.7f + info.position.z * 1.3f;
  }

  root.set<ItemSpawnerComponent>(
    {.kind = info.kind,
     .respawn_time = item_respawn_time(info.kind),
     .trigger_radius = is_heavy ? 1.3f : 1.1f,
     .trigger_half_height = 1.3f,
     .visual = visual}
  );
  return root;
}

auto update_map_entities(Scene& scene, std::span<const MapActor> actors, f32 dt, ItemAuthority authority) -> MapEvents {
  ZoneScoped;

  auto events = MapEvents{};

  for (auto entity : collect_entities<JumpPadComponent>(scene)) {
    const auto* pad = entity.try_get<JumpPadComponent>();
    const auto* transform = entity.try_get<TransformComponent>();
    if (pad == nullptr || transform == nullptr) {
      continue;
    }

    for (const auto& actor : actors) {
      if (!actor.is_alive) {
        continue;
      }

      // feet resting on the pad sit a few millimetres under its floor, so the volume reaches below it
      const auto offset = character_position(actor.entity) - transform->position;
      if (std::abs(offset.x) > pad->trigger_half_extents.x || std::abs(offset.z) > pad->trigger_half_extents.z ||
          offset.y < -JUMP_PAD_REACH_BELOW || offset.y > pad->trigger_half_extents.y * 2.0f) {
        continue;
      }

      const auto velocity = character_velocity(actor.entity);
      if (velocity.y > pad->launch_velocity.y * JUMP_PAD_RETRIGGER_FRACTION) {
        continue;
      }

      const auto carried = glm::vec3(velocity.x, 0.0f, velocity.z) * JUMP_PAD_MOMENTUM_KEPT;
      set_character_velocity(actor.entity, pad->launch_velocity + carried);
      events.launched.push_back(actor.entity);
    }
  }

  for (auto entity : collect_entities<SpeedPadComponent>(scene)) {
    const auto* pad = entity.try_get<SpeedPadComponent>();
    const auto* transform = entity.try_get<TransformComponent>();
    if (pad == nullptr || transform == nullptr) {
      continue;
    }

    const auto inverse_rotation = glm::inverse(transform->rotation);
    for (const auto& actor : actors) {
      if (!actor.is_alive) {
        continue;
      }

      const auto offset = character_position(actor.entity) - transform->position;
      const auto local = inverse_rotation * offset;
      if (std::abs(local.x) > pad->trigger_half_extents.x || std::abs(local.z) > pad->trigger_half_extents.z ||
          local.y < -pad->trigger_half_extents.y || local.y > pad->trigger_half_extents.y * 2.0f) {
        continue;
      }

      const auto velocity = character_velocity(actor.entity);
      const auto horizontal = glm::vec2(velocity.x, velocity.z);
      const auto axis = glm::vec2(pad->direction.x, pad->direction.z);
      const auto signed_along = glm::dot(horizontal, axis);
      if (std::abs(signed_along) < SPEED_PAD_MIN_ENTRY_SPEED) {
        continue;
      }

      const auto direction = signed_along > 0.0f ? axis : -axis;
      const auto along = std::abs(signed_along);
      const auto exit_speed = glm::clamp(along * pad->velocity_multiplier, pad->min_exit_speed, pad->max_exit_speed);
      const auto lateral = horizontal - direction * along;
      const auto result = direction * exit_speed + lateral * SPEED_PAD_LATERAL_KEPT;
      set_character_velocity(actor.entity, glm::vec3(result.x, velocity.y, result.y));

      if (exit_speed - along > SPEED_PAD_MIN_GAIN) {
        events.boosted.push_back(actor.entity);
      }
    }
  }

  const auto spawners = collect_item_spawners(scene);
  for (usize spawner_index = 0; spawner_index < spawners.size(); spawner_index++) {
    auto entity = spawners[spawner_index];
    auto* item = entity.try_get_mut<ItemSpawnerComponent>();
    const auto* transform = entity.try_get<TransformComponent>();
    if (item == nullptr || transform == nullptr) {
      continue;
    }

    if (!item->is_available) {
      // the host tells a client when an item is back
      if (authority == ItemAuthority::Client) {
        continue;
      }

      item->respawn_remaining -= dt;
      if (item->respawn_remaining > 0.0f) {
        continue;
      }

      item->respawn_remaining = 0.0f;
      item->is_available = true;
      events.respawned.push_back(item->kind);
      events.respawned_spawners.push_back(static_cast<u16>(spawner_index));
    }

    place_item_visual(*item);

    for (const auto& actor : actors) {
      if (!actor.is_alive || actor.health == nullptr) {
        continue;
      }

      const auto offset = character_position(actor.entity) - transform->position;
      if (glm::length(glm::vec2(offset.x, offset.z)) > item->trigger_radius ||
          std::abs(offset.y) > item->trigger_half_height) {
        continue;
      }

      if (authority == ItemAuthority::Client) {
        if (!item->is_requested && is_item_useful(*item, actor)) {
          item->is_requested = true;
          events.item_requests.push_back(static_cast<u16>(spawner_index));
        }

        break;
      }

      const auto amount = apply_pickup(*item, actor);
      if (amount <= 0) {
        continue;
      }

      item->is_available = false;
      item->respawn_remaining = item->respawn_time;
      hide_item_visual(*item);
      events.pickups.push_back(
        PickupEvent{
          .kind = item->kind,
          .actor = actor.entity,
          .amount = amount,
          .spawner = static_cast<u16>(spawner_index),
        }
      );
      break;
    }
  }

  update_item_materials(scene);

  return events;
}

static auto item_component(Scene& scene, u16 index) -> ItemSpawnerComponent* {
  auto spawners = collect_item_spawners(scene);
  return index < spawners.size() ? spawners[index].try_get_mut<ItemSpawnerComponent>() : nullptr;
}

auto item_spawner_count(Scene& scene) -> usize { return collect_item_spawners(scene).size(); }

auto item_availability_mask(Scene& scene) -> u64 {
  auto mask = 0_u64;
  auto spawners = collect_item_spawners(scene);
  for (usize i = 0; i < spawners.size() && i < 64; i++) {
    const auto* item = spawners[i].try_get<ItemSpawnerComponent>();
    if (item != nullptr && item->is_available) {
      mask |= 1_u64 << i;
    }
  }

  return mask;
}

auto apply_item_availability_mask(Scene& scene, u64 mask) -> void {
  auto spawners = collect_item_spawners(scene);
  for (usize i = 0; i < spawners.size(); i++) {
    auto* item = spawners[i].try_get_mut<ItemSpawnerComponent>();
    if (item == nullptr) {
      continue;
    }

    item->is_requested = false;
    item->is_available = i >= 64 || ((mask >> i) & 1_u64) != 0;
    if (item->is_available) {
      place_item_visual(*item);
    } else {
      hide_item_visual(*item);
    }
  }
}

auto take_item_for_remote(Scene& scene, u16 index) -> bool {
  auto* item = item_component(scene, index);
  if (item == nullptr || !item->is_available) {
    return false;
  }

  item->is_available = false;
  item->respawn_remaining = item->respawn_time;
  hide_item_visual(*item);
  return true;
}

auto apply_item_taken(Scene& scene, u16 index, const MapActor* actor) -> option<PickupEvent> {
  auto* item = item_component(scene, index);
  if (item == nullptr) {
    return nullopt;
  }

  item->is_available = false;
  item->is_requested = false;
  hide_item_visual(*item);
  if (actor == nullptr || actor->health == nullptr) {
    return nullopt;
  }

  const auto amount = apply_pickup(*item, *actor);
  if (amount <= 0) {
    return nullopt;
  }

  return PickupEvent{.kind = item->kind, .actor = actor->entity, .amount = amount, .spawner = index};
}

auto apply_item_respawned(Scene& scene, u16 index) -> void {
  auto* item = item_component(scene, index);
  if (item == nullptr) {
    return;
  }

  item->is_available = true;
  item->is_requested = false;
  place_item_visual(*item);
}

auto reset_item_spawners(Scene& scene) -> void {
  ZoneScoped;

  for (auto entity : collect_entities<ItemSpawnerComponent>(scene)) {
    auto* item = entity.try_get_mut<ItemSpawnerComponent>();
    if (item == nullptr) {
      continue;
    }

    item->is_available = true;
    item->is_requested = false;
    item->respawn_remaining = 0.0f;
    place_item_visual(*item);
  }
}
} // namespace ox::shooter
