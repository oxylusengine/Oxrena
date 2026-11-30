#include <algorithm>
#include <array>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>
#include <string>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Arsenal.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/MapEntities.hpp"

namespace ox::shooter {
constexpr auto HIDDEN_Y = -500.0f;

constexpr auto SWITCH_TIME = 0.35f;
constexpr auto ARSENAL_FLASH_TIME = 0.05f;
constexpr auto ARSENAL_KICK_DECAY = 14.0f;

constexpr auto ROCKET_COUNT = 8_sz;
constexpr auto ROCKET_SPEED = 30.0f;
constexpr auto ROCKET_LIFE = 6.0f;
constexpr auto ROCKET_LIGHT_INTENSITY = 12.0f;
constexpr auto ROCKET_LIGHT_RADIUS = 6.0f;
constexpr auto ROCKET_HIT_LIFT = 0.05f;

constexpr auto BLAST_COUNT = 6_sz;
constexpr auto BLAST_TIME = 0.22f;
constexpr auto BLAST_START_RADIUS = 0.6f;
constexpr auto BLAST_END_RADIUS = 4.0f;
constexpr auto BLAST_LIGHT_INTENSITY = 80.0f;
constexpr auto BLAST_LIGHT_RADIUS = 12.0f;

constexpr auto GRENADE_COUNT = 6_sz;
constexpr auto GRENADE_SPEED = 22.0f;
constexpr auto GRENADE_UP_BIAS = 3.0f;
constexpr auto GRENADE_FUSE = 2.2f;
constexpr auto GRENADE_RESTITUTION = 0.45f;
constexpr auto GRENADE_BOUNCE_FRICTION = 0.25f;
constexpr auto GRENADE_ROLL_FRICTION = 4.0f;
constexpr auto GRENADE_SKIN = 0.1f;
constexpr auto GRENADE_DIAMETER = 0.22f;
constexpr auto GRENADE_OWNER_GRACE = 0.25f;
constexpr auto GRENADE_REST_SPEED = 1.5f;
constexpr auto GRENADE_BOUNCE_SOUND_SPEED = 2.5f;
constexpr auto GRENADE_BLAST_RADIUS = 3.5f;
constexpr auto GRENADE_LIGHT_INTENSITY = 5.0f;
constexpr auto GRENADE_LIGHT_RADIUS = 3.5f;

constexpr auto BOLT_COUNT = 24_sz;
constexpr auto BOLT_SPEED = 45.0f;
constexpr auto BOLT_LIFE = 3.0f;
constexpr auto PLASMA_BLAST_COUNT = 6_sz;
constexpr auto PLASMA_BLAST_TIME = 0.14f;
constexpr auto PLASMA_BLAST_START_RADIUS = 0.2f;
constexpr auto PLASMA_BLAST_RADIUS = 1.2f;
constexpr auto PLASMA_BLAST_LIGHT_INTENSITY = 14.0f;
constexpr auto PLASMA_BLAST_LIGHT_RADIUS = 4.0f;

constexpr auto RAIL_TRAIL_COUNT = 4_sz;
constexpr auto RAIL_TRAIL_TIME = 0.5f;
constexpr auto RAIL_TRAIL_THICKNESS = 0.05f;
constexpr auto LIGHTNING_THICKNESS = 0.035f;
constexpr auto LIGHTNING_JITTER = 0.35f;
constexpr auto LIGHTNING_JITTER_RATE = 90.0f;

constexpr auto PUFF_COUNT = 64_sz;
constexpr auto PUFF_INTERVAL = 0.025f;
constexpr auto PUFF_LIFE = 0.4f;
constexpr auto PUFF_DIAMETER = 0.22f;
constexpr auto PUFF_RISE_SPEED = 0.4f;

constexpr auto SPARKS_PER_COLOR = 40_sz;
constexpr auto SPARK_CONE_DEGREES = 65.0f;
constexpr auto SPARK_MIN_SPEED = 4.0f;
constexpr auto SPARK_MAX_SPEED = 9.0f;
constexpr auto SPARK_MIN_LIFE = 0.18f;
constexpr auto SPARK_MAX_LIFE = 0.32f;
constexpr auto SPARK_GRAVITY = 12.0f;
constexpr auto SPARK_SIZE = glm::vec3(0.012f, 0.012f, 0.09f);

constexpr auto MUZZLE_PUFF_TIME = 0.06f;
constexpr auto MUZZLE_PUFF_START_DIAMETER = 0.16f;
constexpr auto MUZZLE_PUFF_END_DIAMETER = 0.04f;

static auto identity_rotation() -> glm::quat { return glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f); }

static auto hide_entity(flecs::entity entity) -> void {
  set_transform(entity, glm::vec3(0.0f, HIDDEN_Y, 0.0f), identity_rotation());
}

static auto set_light(flecs::entity light, f32 intensity) -> void {
  if (auto* component = light.try_get_mut<LightComponent>()) {
    component->intensity = intensity;
  }
}

static auto build_light(
  Scene& scene, std::string_view name, f32 radius, glm::vec3 color = glm::vec3(1.0f, 0.62f, 0.2f)
) -> flecs::entity {
  const auto light = scene.create_entity(std::string(name), true);
  light.set<TransformComponent>({.position = glm::vec3(0.0f, HIDDEN_Y, 0.0f)});
  light.set<LightComponent>(
    {.type = LightComponent::LightType::Point,
     .color = color,
     .intensity = 0.0f,
     .radius = radius,
     .cast_shadows = false}
  );
  return light;
}

static auto place_beam(flecs::entity entity, glm::vec3 from, glm::vec3 to, f32 thickness) -> void {
  const auto delta = to - from;
  const auto length = glm::length(delta);
  if (length < 0.0001f) {
    hide_entity(entity);
    return;
  }

  auto* transform = entity.try_get_mut<TransformComponent>();
  if (transform == nullptr) {
    return;
  }

  transform->position = (from + to) * 0.5f;
  transform->rotation = rotation_between(glm::vec3(0.0f, 0.0f, 1.0f), delta / length);
  transform->scale = glm::vec3(thickness, thickness, length);
  entity.modified<TransformComponent>();
}

static auto spawn_beam(Scene& scene, AssetLibrary& assets, std::string_view name, MaterialKind material)
  -> flecs::entity {
  const auto model = assets.model(ShapeKey{.kind = ShapeKind::Box, .size = glm::vec3(1.0f), .tile_size = 1.0f});
  return assets.spawn_mesh(
    scene,
    MeshSpawnInfo{
      .name = name,
      .model_uuid = model,
      .material = material,
      .position = {0.0f, HIDDEN_Y, 0.0f},
      .half_extents = glm::vec3(0.5f),
      .cast_shadows = false,
    }
  );
}

static auto spawn_sphere(Scene& scene, AssetLibrary& assets, std::string_view name, MaterialKind material)
  -> flecs::entity {
  const auto model = assets.model(
    ShapeKey{.kind = ShapeKind::Capsule, .size = glm::vec3(0.5f, 1.0f, 0.5f), .tile_size = 1.0f}
  );
  return assets.spawn_mesh(
    scene,
    MeshSpawnInfo{
      .name = name,
      .model_uuid = model,
      .material = material,
      .position = {0.0f, HIDDEN_Y, 0.0f},
      .half_extents = glm::vec3(0.5f),
      .cast_shadows = false,
    }
  );
}

static auto place_sphere(flecs::entity entity, glm::vec3 position, f32 diameter) -> void {
  auto* transform = entity.try_get_mut<TransformComponent>();
  if (transform == nullptr) {
    return;
  }

  transform->position = position;
  transform->scale = glm::vec3(diameter);
  entity.modified<TransformComponent>();
}

static auto spark_material(SparkColor color) -> MaterialKind {
  switch (color) {
    case SparkColor::Red   : return MaterialKind::GlowRed;
    case SparkColor::Violet: return MaterialKind::GlowViolet;
    case SparkColor::Cyan  : return MaterialKind::GlowCyan;
    case SparkColor::Amber : break;
  }

  return MaterialKind::GlowAmber;
}

static auto start_blast(
  std::vector<RocketPool::Blast>& pool, usize& next, glm::vec3 position, f32 end_radius, f32 duration
) -> void {
  if (pool.empty()) {
    return;
  }

  auto& blast = pool[next];
  next = (next + 1) % pool.size();
  blast.age = 0.0f;
  blast.end_radius = end_radius;
  blast.duration = duration;
  blast.is_active = true;
  set_transform(blast.light, position, identity_rotation());
  set_transform(blast.entity, position, identity_rotation());
}

static auto step_blasts(std::vector<RocketPool::Blast>& pool, f32 dt, f32 start_radius, f32 light_intensity) -> void {
  for (auto& blast : pool) {
    if (!blast.is_active) {
      continue;
    }

    blast.age += dt;
    const auto t = blast.age / blast.duration;
    if (t >= 1.0f) {
      blast.is_active = false;
      hide_entity(blast.entity);
      hide_entity(blast.light);
      set_light(blast.light, 0.0f);
      continue;
    }

    const auto radius = glm::mix(start_radius, blast.end_radius, t);
    if (auto* transform = blast.entity.try_get_mut<TransformComponent>()) {
      transform->scale = glm::vec3(radius * 2.0f);
      blast.entity.modified<TransformComponent>();
    }

    set_light(blast.light, light_intensity * (1.0f - t));
  }
}

static auto clear_blasts(std::vector<RocketPool::Blast>& pool) -> void {
  for (auto& blast : pool) {
    blast.is_active = false;
    hide_entity(blast.entity);
    hide_entity(blast.light);
    set_light(blast.light, 0.0f);
  }
}

auto weapon_stats(WeaponKind kind) -> const WeaponStats& {
  static const auto table = std::array<WeaponStats, WEAPON_COUNT>{
    WeaponStats{.name = "VOID REPEATER", .fire_interval = 0.1f, .kick = 1.0f},
    WeaponStats{
      .name = "THE MAW",
      .fire_interval = 0.9f,
      .damage = 8.0f,
      .pellets = 11,
      .spread_degrees = 4.5f,
      .range = 60.0f,
      .pickup_ammo = 10,
      .max_ammo = 30,
      .kick = 2.2f,
    },
    WeaponStats{
      .name = "ABYSSAL LAUNCHER",
      .fire_interval = 0.8f,
      .damage = 100.0f,
      .range = 200.0f,
      .pickup_ammo = 10,
      .max_ammo = 30,
      .kick = 1.8f,
    },
    WeaponStats{
      .name = "SINGULARITY NEEDLE",
      .fire_interval = 1.5f,
      .damage = 90.0f,
      .range = 300.0f,
      .pickup_ammo = 10,
      .max_ammo = 25,
      .kick = 2.6f,
    },
    WeaponStats{
      .name = "STORM TENDRIL",
      .fire_interval = 0.05f,
      .damage = 7.0f,
      .range = 24.0f,
      .pickup_ammo = 100,
      .max_ammo = 200,
      .kick = 0.25f,
    },
    WeaponStats{
      .name = "GRAVE MORTAR",
      .fire_interval = 0.8f,
      .damage = 100.0f,
      .range = 60.0f,
      .pickup_ammo = 10,
      .max_ammo = 30,
      .kick = 1.7f,
    },
    WeaponStats{
      .name = "NOVA CASTER",
      .fire_interval = 0.1f,
      .damage = 20.0f,
      .range = 135.0f,
      .pickup_ammo = 50,
      .max_ammo = 200,
      .kick = 0.35f,
    },
  };
  return table[static_cast<usize>(kind)];
}

auto Arsenal::reset(this Arsenal& self) -> void { self = Arsenal{}; }

auto Arsenal::grant(this Arsenal& self, WeaponKind kind, i32 amount) -> i32 {
  if (kind == WeaponKind::Rifle || kind >= WeaponKind::Count) {
    return 0;
  }

  const auto index = static_cast<usize>(kind);
  const auto gained = std::clamp(weapon_stats(kind).max_ammo - self.ammo[index], 0, std::max(amount, 0));
  self.ammo[index] += gained;
  if (self.is_owned[index]) {
    return gained;
  }

  self.is_owned[index] = true;
  self.select(kind);
  return std::max(gained, 1);
}

auto Arsenal::select(this Arsenal& self, WeaponKind kind) -> bool {
  if (kind >= WeaponKind::Count || !self.is_owned[static_cast<usize>(kind)] || kind == self.current) {
    return false;
  }

  self.current = kind;
  self.switch_remaining = SWITCH_TIME;
  return true;
}

auto Arsenal::cycle(this Arsenal& self, i32 direction) -> void {
  if (direction == 0) {
    return;
  }

  const auto count = static_cast<i32>(WEAPON_COUNT);
  const auto step = direction > 0 ? 1 : -1;
  auto index = static_cast<i32>(self.current);
  for (i32 i = 0; i < count; i++) {
    index = (index + step + count) % count;
    if (self.select(static_cast<WeaponKind>(index))) {
      return;
    }
  }
}

auto Arsenal::update(this Arsenal& self, f32 dt, bool is_trigger_held, bool is_pool_fed) -> bool {
  self.cooldown = std::max(self.cooldown - dt, -dt);
  self.switch_remaining = std::max(self.switch_remaining - dt, 0.0f);
  self.flash_remaining = std::max(self.flash_remaining - dt, 0.0f);
  self.kick_back *= std::exp(-ARSENAL_KICK_DECAY * dt);

  if (self.current == WeaponKind::Rifle || !is_trigger_held) {
    return false;
  }

  const auto index = static_cast<usize>(self.current);
  if (is_pool_fed && self.ammo[index] <= 0) {
    self.select(WeaponKind::Rifle);
    return false;
  }

  if (self.cooldown > 0.0f || self.switch_remaining > 0.0f) {
    return false;
  }

  const auto& stats = weapon_stats(self.current);
  if (is_pool_fed) {
    self.ammo[index] -= 1;
  }

  self.cooldown += stats.fire_interval;
  self.kick_back = stats.kick;
  self.flash_remaining = ARSENAL_FLASH_TIME;
  return true;
}

auto Arsenal::current_ammo(this const Arsenal& self) -> i32 {
  return self.current == WeaponKind::Rifle ? 0 : self.ammo[static_cast<usize>(self.current)];
}

auto splash_falloff(glm::vec3 center, glm::vec3 target, f32 radius) -> f32 {
  return glm::clamp(1.0f - glm::distance(center, target) / radius, 0.0f, 1.0f);
}

auto RocketPool::build(this RocketPool& self, Scene& scene, AssetLibrary& assets) -> void {
  ZoneScoped;

  const auto rocket_size = glm::vec3(0.14f, 0.14f, 0.4f);
  const auto rocket_model = assets.model(
    ShapeKey{.kind = ShapeKind::Crystal, .size = rocket_size, .tile_size = 0.2f}
  );
  for (usize i = 0; i < ROCKET_COUNT; i++) {
    const auto suffix = std::to_string(i);
    self.rockets.push_back(
      Rocket{
        .entity = assets.spawn_mesh(
          scene,
          MeshSpawnInfo{
            .name = "rocket_" + suffix,
            .model_uuid = rocket_model,
            .material = MaterialKind::GlowAmber,
            .position = {0.0f, HIDDEN_Y, 0.0f},
            .half_extents = rocket_size * 0.5f,
            .cast_shadows = false,
          }
        ),
        .light = build_light(scene, "rocket_light_" + suffix, ROCKET_LIGHT_RADIUS),
      }
    );
  }

  const auto blast_size = glm::vec3(0.5f, 1.0f, 0.5f);
  const auto blast_model = assets.model(ShapeKey{.kind = ShapeKind::Capsule, .size = blast_size, .tile_size = 1.0f});
  for (usize i = 0; i < BLAST_COUNT; i++) {
    const auto suffix = std::to_string(i);
    self.blasts.push_back(
      Blast{
        .entity = assets.spawn_mesh(
          scene,
          MeshSpawnInfo{
            .name = "blast_" + suffix,
            .model_uuid = blast_model,
            .material = MaterialKind::GlowAmber,
            .position = {0.0f, HIDDEN_Y, 0.0f},
            .half_extents = glm::vec3(0.5f),
            .cast_shadows = false,
          }
        ),
        .light = build_light(scene, "blast_light_" + suffix, BLAST_LIGHT_RADIUS),
      }
    );
  }

  for (usize i = 0; i < PUFF_COUNT; i++) {
    self.puffs.push_back(
      Puff{.entity = spawn_sphere(scene, assets, "rocket_puff_" + std::to_string(i), MaterialKind::GlowAmber)}
    );
  }

  for (usize i = 0; i < GRENADE_COUNT; i++) {
    const auto suffix = std::to_string(i);
    self.grenades.push_back(
      Grenade{
        .entity = spawn_sphere(scene, assets, "grenade_" + suffix, MaterialKind::GlowRed),
        .light = build_light(scene, "grenade_light_" + suffix, GRENADE_LIGHT_RADIUS, glm::vec3(1.0f, 0.25f, 0.15f)),
      }
    );
  }

  const auto bolt_size = glm::vec3(0.045f, 0.045f, 0.24f);
  const auto bolt_model = assets.model(ShapeKey{.kind = ShapeKind::Crystal, .size = bolt_size, .tile_size = 0.2f});
  for (usize i = 0; i < BOLT_COUNT; i++) {
    self.bolts.push_back(
      Bolt{
        .entity = assets.spawn_mesh(
          scene,
          MeshSpawnInfo{
            .name = "plasma_bolt_" + std::to_string(i),
            .model_uuid = bolt_model,
            .material = MaterialKind::GlowCyan,
            .position = {0.0f, HIDDEN_Y, 0.0f},
            .half_extents = bolt_size * 0.5f,
            .cast_shadows = false,
          }
        ),
      }
    );
  }

  for (usize i = 0; i < PLASMA_BLAST_COUNT; i++) {
    const auto suffix = std::to_string(i);
    self.plasma_blasts.push_back(
      Blast{
        .entity = spawn_sphere(scene, assets, "plasma_blast_" + suffix, MaterialKind::GlowCyan),
        .light = build_light(
          scene, "plasma_blast_light_" + suffix, PLASMA_BLAST_LIGHT_RADIUS, glm::vec3(0.55f, 0.4f, 1.0f)
        ),
      }
    );
  }
}

auto RocketPool::fire(this RocketPool& self, glm::vec3 origin, glm::vec3 direction, flecs::entity owner) -> void {
  if (self.rockets.empty()) {
    return;
  }

  auto* slot = &self.rockets.front();
  for (auto& rocket : self.rockets) {
    if (!rocket.is_active) {
      slot = &rocket;
      break;
    }

    if (rocket.life < slot->life) {
      slot = &rocket;
    }
  }

  slot->position = origin;
  slot->velocity = direction * ROCKET_SPEED;
  slot->owner = owner;
  slot->life = ROCKET_LIFE;
  slot->trail_timer = 0.0f;
  slot->is_active = true;
  set_transform(slot->entity, origin, rotation_between(glm::vec3(0.0f, 0.0f, 1.0f), direction));
  set_transform(slot->light, origin, identity_rotation());
  set_light(slot->light, ROCKET_LIGHT_INTENSITY);
}

auto RocketPool::fire_grenade(this RocketPool& self, glm::vec3 origin, glm::vec3 direction, flecs::entity owner)
  -> void {
  if (self.grenades.empty()) {
    return;
  }

  auto* slot = &self.grenades.front();
  for (auto& grenade : self.grenades) {
    if (!grenade.is_active) {
      slot = &grenade;
      break;
    }

    if (grenade.fuse < slot->fuse) {
      slot = &grenade;
    }
  }

  slot->position = origin;
  slot->velocity = direction * GRENADE_SPEED + glm::vec3(0.0f, GRENADE_UP_BIAS, 0.0f);
  slot->owner = owner;
  slot->age = 0.0f;
  slot->fuse = GRENADE_FUSE;
  slot->is_active = true;
  place_sphere(slot->entity, origin, GRENADE_DIAMETER);
  set_transform(slot->light, origin, identity_rotation());
  set_light(slot->light, GRENADE_LIGHT_INTENSITY);
}

auto RocketPool::fire_bolt(this RocketPool& self, glm::vec3 origin, glm::vec3 direction, flecs::entity owner) -> void {
  if (self.bolts.empty()) {
    return;
  }

  auto* slot = &self.bolts.front();
  for (auto& bolt : self.bolts) {
    if (!bolt.is_active) {
      slot = &bolt;
      break;
    }

    if (bolt.life < slot->life) {
      slot = &bolt;
    }
  }

  slot->position = origin;
  slot->velocity = direction * BOLT_SPEED;
  slot->owner = owner;
  slot->life = BOLT_LIFE;
  slot->is_active = true;
  set_transform(slot->entity, origin, rotation_between(glm::vec3(0.0f, 0.0f, 1.0f), direction));
}

auto RocketPool::update(this RocketPool& self, const Scene& scene, f32 dt) -> ankerl::svector<Explosion, 4> {
  ZoneScoped;

  auto explosions = ankerl::svector<Explosion, 4>{};
  self.bounces.clear();

  const auto start_puff = [&self](glm::vec3 position) -> void {
    if (self.puffs.empty()) {
      return;
    }

    auto& puff = self.puffs[self.next_puff];
    self.next_puff = (self.next_puff + 1) % self.puffs.size();
    puff.position = position;
    puff.age = 0.0f;
    puff.is_active = true;
    place_sphere(puff.entity, position, PUFF_DIAMETER);
  };

  for (auto& rocket : self.rockets) {
    if (!rocket.is_active) {
      continue;
    }

    const auto step = rocket.velocity * dt;
    const auto distance = glm::length(step);
    auto explosion_point = rocket.position + step;
    auto is_exploded = false;
    auto direct_hit = flecs::entity{};

    if (distance > 0.0f) {
      const auto hit = raycast(scene, rocket.position, step / distance, distance, character_body(rocket.owner));
      if (hit.has_value()) {
        explosion_point = hit->point + hit->normal * ROCKET_HIT_LIFT;
        is_exploded = true;
        if (hit->entity.is_valid() && hit->entity.has<CharacterControllerComponent>()) {
          direct_hit = hit->entity;
        }
      }
    }

    rocket.life -= dt;
    if (!is_exploded && rocket.life <= 0.0f) {
      is_exploded = true;
    }

    if (is_exploded) {
      rocket.is_active = false;
      hide_entity(rocket.entity);
      hide_entity(rocket.light);
      set_light(rocket.light, 0.0f);
      start_blast(self.blasts, self.next_blast, explosion_point, BLAST_END_RADIUS, BLAST_TIME);
      explosions.push_back(
        Explosion{
          .kind = WeaponKind::RocketLauncher,
          .position = explosion_point,
          .direct_hit = direct_hit,
          .owner = rocket.owner,
        }
      );
      continue;
    }

    rocket.position = explosion_point;
    const auto direction = glm::normalize(rocket.velocity);
    set_transform(rocket.entity, rocket.position, rotation_between(glm::vec3(0.0f, 0.0f, 1.0f), direction));
    set_transform(rocket.light, rocket.position, identity_rotation());

    rocket.trail_timer += dt;
    while (rocket.trail_timer >= PUFF_INTERVAL) {
      rocket.trail_timer -= PUFF_INTERVAL;
      start_puff(rocket.position);
    }
  }

  for (auto& grenade : self.grenades) {
    if (!grenade.is_active) {
      continue;
    }

    grenade.age += dt;
    grenade.fuse -= dt;
    grenade.velocity.y -= ARENA_GRAVITY * dt;

    const auto step = grenade.velocity * dt;
    const auto distance = glm::length(step);
    auto explosion_point = grenade.position + step;
    auto is_exploded = grenade.fuse <= 0.0f;
    auto direct_hit = flecs::entity{};

    if (!is_exploded && distance > 0.0f) {
      const auto ignore = grenade.age < GRENADE_OWNER_GRACE ? character_body(grenade.owner) : JPH::BodyID();
      const auto hit = raycast(scene, grenade.position, step / distance, distance + GRENADE_SKIN, ignore);
      if (hit.has_value() && hit->entity.is_valid() && hit->entity.has<CharacterControllerComponent>()) {
        explosion_point = hit->point + hit->normal * ROCKET_HIT_LIFT;
        direct_hit = hit->entity;
        is_exploded = true;
      } else if (hit.has_value()) {
        const auto normal_speed = glm::dot(grenade.velocity, hit->normal);
        const auto tangent = grenade.velocity - hit->normal * normal_speed;
        const auto rebound = std::max(-normal_speed, 0.0f) * GRENADE_RESTITUTION;
        const auto is_resting = rebound < GRENADE_REST_SPEED;
        const auto tangent_scale = is_resting ? std::exp(-GRENADE_ROLL_FRICTION * dt) : 1.0f - GRENADE_BOUNCE_FRICTION;
        grenade.velocity = tangent * tangent_scale + hit->normal * (is_resting ? 0.0f : rebound);
        explosion_point = hit->point + hit->normal * GRENADE_SKIN;
        if (-normal_speed > GRENADE_BOUNCE_SOUND_SPEED) {
          self.bounces.push_back(explosion_point);
        }
      }
    }

    if (is_exploded) {
      grenade.is_active = false;
      hide_entity(grenade.entity);
      hide_entity(grenade.light);
      set_light(grenade.light, 0.0f);
      start_blast(self.blasts, self.next_blast, explosion_point, GRENADE_BLAST_RADIUS, BLAST_TIME);
      explosions.push_back(
        Explosion{
          .kind = WeaponKind::GrenadeLauncher,
          .position = explosion_point,
          .direct_hit = direct_hit,
          .owner = grenade.owner,
        }
      );
      continue;
    }

    grenade.position = explosion_point;
    const auto blink_rate = 6.0f + 18.0f * grenade.age / GRENADE_FUSE;
    const auto blink = 0.5f + 0.5f * std::sin(grenade.age * blink_rate);
    place_sphere(grenade.entity, grenade.position, GRENADE_DIAMETER * (0.85f + 0.3f * blink));
    set_transform(grenade.light, grenade.position, identity_rotation());
    set_light(grenade.light, GRENADE_LIGHT_INTENSITY * (0.3f + 0.7f * blink));
  }

  for (auto& bolt : self.bolts) {
    if (!bolt.is_active) {
      continue;
    }

    bolt.life -= dt;
    const auto step = bolt.velocity * dt;
    const auto distance = glm::length(step);
    auto point = bolt.position + step;
    auto is_hit = false;
    auto direct_hit = flecs::entity{};
    if (distance > 0.0f) {
      const auto hit = raycast(scene, bolt.position, step / distance, distance, character_body(bolt.owner));
      if (hit.has_value()) {
        point = hit->point + hit->normal * ROCKET_HIT_LIFT;
        is_hit = true;
        if (hit->entity.is_valid() && hit->entity.has<CharacterControllerComponent>()) {
          direct_hit = hit->entity;
        }
      }
    }

    if (is_hit || bolt.life <= 0.0f) {
      bolt.is_active = false;
      hide_entity(bolt.entity);
    }

    if (is_hit) {
      start_blast(self.plasma_blasts, self.next_plasma_blast, point, PLASMA_BLAST_RADIUS, PLASMA_BLAST_TIME);
      explosions.push_back(
        Explosion{.kind = WeaponKind::PlasmaGun, .position = point, .direct_hit = direct_hit, .owner = bolt.owner}
      );
      continue;
    }

    if (bolt.is_active) {
      bolt.position = point;
      const auto direction = glm::normalize(bolt.velocity);
      set_transform(bolt.entity, bolt.position, rotation_between(glm::vec3(0.0f, 0.0f, 1.0f), direction));
    }
  }

  for (auto& puff : self.puffs) {
    if (!puff.is_active) {
      continue;
    }

    puff.age += dt;
    const auto t = puff.age / PUFF_LIFE;
    if (t >= 1.0f) {
      puff.is_active = false;
      hide_entity(puff.entity);
      continue;
    }

    puff.position.y += PUFF_RISE_SPEED * dt;
    place_sphere(puff.entity, puff.position, PUFF_DIAMETER * (1.0f - t));
  }

  step_blasts(self.blasts, dt, BLAST_START_RADIUS, BLAST_LIGHT_INTENSITY);
  step_blasts(self.plasma_blasts, dt, PLASMA_BLAST_START_RADIUS, PLASMA_BLAST_LIGHT_INTENSITY);

  return explosions;
}

auto RocketPool::clear(this RocketPool& self) -> void {
  for (auto& rocket : self.rockets) {
    rocket.is_active = false;
    hide_entity(rocket.entity);
    hide_entity(rocket.light);
    set_light(rocket.light, 0.0f);
  }

  for (auto& grenade : self.grenades) {
    grenade.is_active = false;
    hide_entity(grenade.entity);
    hide_entity(grenade.light);
    set_light(grenade.light, 0.0f);
  }

  for (auto& bolt : self.bolts) {
    bolt.is_active = false;
    hide_entity(bolt.entity);
  }

  clear_blasts(self.blasts);
  clear_blasts(self.plasma_blasts);

  for (auto& puff : self.puffs) {
    puff.is_active = false;
    hide_entity(puff.entity);
  }
}

auto BeamPool::build(this BeamPool& self, Scene& scene, AssetLibrary& assets) -> void {
  ZoneScoped;

  for (usize i = 0; i < RAIL_TRAIL_COUNT; i++) {
    self.rail_trails.push_back(
      Trail{.entity = spawn_beam(scene, assets, "rail_trail_" + std::to_string(i), MaterialKind::GlowViolet)}
    );
  }

  self.lightning = spawn_beam(scene, assets, "lightning_beam", MaterialKind::GlowCyan);
}

auto BeamPool::add_rail_trail(this BeamPool& self, glm::vec3 from, glm::vec3 to) -> void {
  if (self.rail_trails.empty()) {
    return;
  }

  auto& trail = self.rail_trails[self.next_trail];
  self.next_trail = (self.next_trail + 1) % self.rail_trails.size();
  trail.age = 0.0f;
  trail.is_active = true;
  place_beam(trail.entity, from, to, RAIL_TRAIL_THICKNESS);
}

auto BeamPool::set_lightning(this BeamPool& self, bool is_active, glm::vec3 from, glm::vec3 to) -> void {
  if (!is_active) {
    if (self.is_lightning_shown) {
      self.is_lightning_shown = false;
      hide_entity(self.lightning);
    }

    return;
  }

  self.is_lightning_shown = true;
  const auto jitter = 1.0f + LIGHTNING_JITTER * std::sin(self.time * LIGHTNING_JITTER_RATE) *
                               std::sin(self.time * LIGHTNING_JITTER_RATE * 0.37f + 1.3f);
  place_beam(self.lightning, from, to, LIGHTNING_THICKNESS * jitter);
}

auto BeamPool::update(this BeamPool& self, f32 dt) -> void {
  self.time += dt;
  for (auto& trail : self.rail_trails) {
    if (!trail.is_active) {
      continue;
    }

    trail.age += dt;
    const auto t = trail.age / RAIL_TRAIL_TIME;
    if (t >= 1.0f) {
      trail.is_active = false;
      hide_entity(trail.entity);
      continue;
    }

    if (auto* transform = trail.entity.try_get_mut<TransformComponent>()) {
      const auto thickness = RAIL_TRAIL_THICKNESS * (1.0f - t);
      transform->scale.x = thickness;
      transform->scale.y = thickness;
      trail.entity.modified<TransformComponent>();
    }
  }
}

auto SparkPool::build(this SparkPool& self, Scene& scene, AssetLibrary& assets) -> void {
  ZoneScoped;

  for (usize color = 0; color < SPARK_COLOR_COUNT; color++) {
    const auto material = spark_material(static_cast<SparkColor>(color));
    for (usize i = 0; i < SPARKS_PER_COLOR; i++) {
      const auto name = "spark_" + std::to_string(color) + "_" + std::to_string(i);
      self.sparks[color].push_back(Spark{.entity = spawn_beam(scene, assets, name, material)});
    }
  }
}

auto SparkPool::burst(
  this SparkPool& self, glm::vec3 point, glm::vec3 normal, u32 count, SparkColor color, Rng& rng
) -> void {
  const auto color_index = static_cast<usize>(color);
  if (color_index >= SPARK_COLOR_COUNT || self.sparks[color_index].empty()) {
    return;
  }

  auto& pool = self.sparks[color_index];
  for (u32 i = 0; i < count; i++) {
    auto& spark = pool[self.next_spark[color_index]];
    self.next_spark[color_index] = (self.next_spark[color_index] + 1) % pool.size();
    spark.position = point;
    spark.velocity = spread_direction(normal, SPARK_CONE_DEGREES, rng) * rng.range(SPARK_MIN_SPEED, SPARK_MAX_SPEED);
    spark.age = 0.0f;
    spark.life = rng.range(SPARK_MIN_LIFE, SPARK_MAX_LIFE);
    spark.is_active = true;
  }
}

auto SparkPool::update(this SparkPool& self, f32 dt) -> void {
  ZoneScoped;

  for (auto& pool : self.sparks) {
    for (auto& spark : pool) {
      if (!spark.is_active) {
        continue;
      }

      spark.age += dt;
      const auto t = spark.age / spark.life;
      if (t >= 1.0f) {
        spark.is_active = false;
        hide_entity(spark.entity);
        continue;
      }

      spark.velocity.y -= SPARK_GRAVITY * dt;
      spark.position += spark.velocity * dt;

      auto* transform = spark.entity.try_get_mut<TransformComponent>();
      if (transform == nullptr) {
        continue;
      }

      transform->position = spark.position;
      transform->rotation = rotation_between(glm::vec3(0.0f, 0.0f, 1.0f), glm::normalize(spark.velocity));
      transform->scale = SPARK_SIZE * (1.0f - t);
      spark.entity.modified<TransformComponent>();
    }
  }
}

auto SparkPool::clear(this SparkPool& self) -> void {
  for (auto& pool : self.sparks) {
    for (auto& spark : pool) {
      spark.is_active = false;
      hide_entity(spark.entity);
    }
  }
}

auto MuzzlePuff::build(this MuzzlePuff& self, Scene& scene, AssetLibrary& assets) -> void {
  ZoneScoped;

  for (usize i = 0; i < SPARK_COLOR_COUNT; i++) {
    self.entities[i] = spawn_sphere(
      scene, assets, "muzzle_puff_" + std::to_string(i), spark_material(static_cast<SparkColor>(i))
    );
  }
}

auto MuzzlePuff::trigger(this MuzzlePuff& self, SparkColor color) -> void {
  const auto index = static_cast<usize>(color);
  if (index >= SPARK_COLOR_COUNT) {
    return;
  }

  self.remaining[index] = MUZZLE_PUFF_TIME;
}

auto MuzzlePuff::update(this MuzzlePuff& self, f32 dt, glm::vec3 position) -> void {
  for (usize i = 0; i < SPARK_COLOR_COUNT; i++) {
    if (self.remaining[i] <= 0.0f) {
      continue;
    }

    self.remaining[i] = std::max(self.remaining[i] - dt, 0.0f);
    if (self.remaining[i] <= 0.0f) {
      hide_entity(self.entities[i]);
      continue;
    }

    const auto t = 1.0f - self.remaining[i] / MUZZLE_PUFF_TIME;
    place_sphere(self.entities[i], position, glm::mix(MUZZLE_PUFF_START_DIAMETER, MUZZLE_PUFF_END_DIAMETER, t));
  }
}
} // namespace ox::shooter
