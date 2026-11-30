#pragma once

#include <ankerl/svector.h>
#include <array>
#include <flecs.h>
#include <glm/vec3.hpp>
#include <string_view>
#include <vector>

#include "Core/Types.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
struct AssetLibrary;
struct Rng;

enum class SparkColor : u8 { Amber, Red, Violet, Cyan };

constexpr auto SPARK_COLOR_COUNT = 4_sz;

enum class WeaponKind : u8 { Rifle, Shotgun, RocketLauncher, Railgun, LightningGun, GrenadeLauncher, PlasmaGun, Count };

constexpr auto WEAPON_COUNT = static_cast<usize>(WeaponKind::Count);

struct WeaponStats {
  std::string_view name = {};
  f32 fire_interval = 1.0f;
  f32 damage = 0.0f;
  i32 pellets = 1;
  f32 spread_degrees = 0.0f;
  f32 range = 100.0f;
  i32 pickup_ammo = 0;
  i32 max_ammo = 0;
  // viewmodel kick, 1.0 is the rifle's
  f32 kick = 1.0f;
};

// the rifle's entry only carries its name, its ammo and timing live in `Weapon`
auto weapon_stats(WeaponKind kind) -> const WeaponStats&;

struct Arsenal {
  WeaponKind current = WeaponKind::Rifle;
  std::array<bool, WEAPON_COUNT> is_owned = {true};
  std::array<i32, WEAPON_COUNT> ammo = {};
  f32 cooldown = 0.0f;
  f32 switch_remaining = 0.0f;
  f32 flash_remaining = 0.0f;
  f32 kick_back = 0.0f;

  auto reset(this Arsenal& self) -> void;
  // owns the weapon and tops its ammo up, selects it when it is new. Returns the ammo gained, at least 1 for a
  // newly owned weapon and 0 when nothing changed
  auto grant(this Arsenal& self, WeaponKind kind, i32 amount) -> i32;
  auto select(this Arsenal& self, WeaponKind kind) -> bool;
  // steps to the next or previous owned weapon
  auto cycle(this Arsenal& self, i32 direction) -> void;
  // drives every weapon but the rifle, true when the current one fired this update. `is_pool_fed` false means the
  // caller owns the weapon's magazine, a shot then takes nothing from the pool
  auto update(this Arsenal& self, f32 dt, bool is_trigger_held, bool is_pool_fed = true) -> bool;
  auto current_ammo(this const Arsenal& self) -> i32;
};

struct Explosion {
  WeaponKind kind = WeaponKind::RocketLauncher;
  glm::vec3 position = {};
  // the character the rocket hit directly, invalid when it hit the world
  flecs::entity direct_hit = {};
  flecs::entity owner = {};
};

struct RocketPool {
  struct Rocket {
    flecs::entity entity = {};
    flecs::entity light = {};
    glm::vec3 position = {};
    glm::vec3 velocity = {};
    flecs::entity owner = {};
    f32 life = 0.0f;
    f32 trail_timer = 0.0f;
    bool is_active = false;
  };

  struct Grenade {
    flecs::entity entity = {};
    flecs::entity light = {};
    glm::vec3 position = {};
    glm::vec3 velocity = {};
    flecs::entity owner = {};
    f32 age = 0.0f;
    f32 fuse = 0.0f;
    bool is_active = false;
  };

  struct Bolt {
    flecs::entity entity = {};
    glm::vec3 position = {};
    glm::vec3 velocity = {};
    flecs::entity owner = {};
    f32 life = 0.0f;
    bool is_active = false;
  };

  struct Blast {
    flecs::entity entity = {};
    flecs::entity light = {};
    f32 age = 0.0f;
    f32 end_radius = 0.0f;
    f32 duration = 0.0f;
    bool is_active = false;
  };

  struct Puff {
    flecs::entity entity = {};
    glm::vec3 position = {};
    f32 age = 0.0f;
    bool is_active = false;
  };

  std::vector<Rocket> rockets = {};
  std::vector<Grenade> grenades = {};
  std::vector<Bolt> bolts = {};
  std::vector<Blast> blasts = {};
  std::vector<Blast> plasma_blasts = {};
  std::vector<Puff> puffs = {};
  usize next_blast = 0;
  usize next_plasma_blast = 0;
  usize next_puff = 0;
  // where grenades bounced during the last update
  ankerl::svector<glm::vec3, 4> bounces = {};

  auto build(this RocketPool& self, Scene& scene, AssetLibrary& assets) -> void;
  auto fire(this RocketPool& self, glm::vec3 origin, glm::vec3 direction, flecs::entity owner) -> void;
  auto fire_grenade(this RocketPool& self, glm::vec3 origin, glm::vec3 direction, flecs::entity owner) -> void;
  auto fire_bolt(this RocketPool& self, glm::vec3 origin, glm::vec3 direction, flecs::entity owner) -> void;
  auto update(this RocketPool& self, const Scene& scene, f32 dt) -> ankerl::svector<Explosion, 4>;
  auto clear(this RocketPool& self) -> void;
};

constexpr auto SPLASH_RADIUS = 4.0f;

// 1.0 at the center, 0.0 at `radius` and beyond
auto splash_falloff(glm::vec3 center, glm::vec3 target, f32 radius = SPLASH_RADIUS) -> f32;

struct BeamPool {
  struct Trail {
    flecs::entity entity = {};
    f32 age = 0.0f;
    bool is_active = false;
  };

  std::vector<Trail> rail_trails = {};
  usize next_trail = 0;
  flecs::entity lightning = {};
  bool is_lightning_shown = false;
  f32 time = 0.0f;

  auto build(this BeamPool& self, Scene& scene, AssetLibrary& assets) -> void;
  auto add_rail_trail(this BeamPool& self, glm::vec3 from, glm::vec3 to) -> void;
  // call every frame, `is_active` false hides the bolt
  auto set_lightning(this BeamPool& self, bool is_active, glm::vec3 from, glm::vec3 to) -> void;
  auto update(this BeamPool& self, f32 dt) -> void;
};

struct SparkPool {
  struct Spark {
    flecs::entity entity = {};
    glm::vec3 position = {};
    glm::vec3 velocity = {};
    f32 age = 0.0f;
    f32 life = 0.0f;
    bool is_active = false;
  };

  std::array<std::vector<Spark>, SPARK_COLOR_COUNT> sparks = {};
  std::array<usize, SPARK_COLOR_COUNT> next_spark = {};

  auto build(this SparkPool& self, Scene& scene, AssetLibrary& assets) -> void;
  // `count` sparks flying out of `point` in the hemisphere around `normal`
  auto burst(this SparkPool& self, glm::vec3 point, glm::vec3 normal, u32 count, SparkColor color, Rng& rng) -> void;
  auto update(this SparkPool& self, f32 dt) -> void;
  auto clear(this SparkPool& self) -> void;
};

struct MuzzlePuff {
  std::array<flecs::entity, SPARK_COLOR_COUNT> entities = {};
  std::array<f32, SPARK_COLOR_COUNT> remaining = {};

  auto build(this MuzzlePuff& self, Scene& scene, AssetLibrary& assets) -> void;
  auto trigger(this MuzzlePuff& self, SparkColor color) -> void;
  // call every frame with the current muzzle position
  auto update(this MuzzlePuff& self, f32 dt, glm::vec3 position) -> void;
};
} // namespace ox::shooter
