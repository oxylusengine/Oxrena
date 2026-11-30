#pragma once

#include <ankerl/svector.h>
#include <flecs.h>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <span>
#include <string_view>

#include "Core/Option.hpp"
#include "Core/Types.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
struct AssetLibrary;
struct Health;
struct Arsenal;

// jump pad arcs are solved against this, the game sets it on the physics system once the scene runs
constexpr auto ARENA_GRAVITY = 20.0f;

enum class ItemKind : u8 {
  HealthSmall,
  HealthMedium,
  MegaHealth,
  ArmorShard,
  HeavyArmor,
  RocketLauncher,
  Railgun,
  Shotgun,
  LightningGun,
  GrenadeLauncher,
  PlasmaGun,
};

struct JumpPadComponent {
  glm::vec3 destination = {};
  f32 flight_time = 1.0f;
  // solved from `destination` and `flight_time` when the pad spawns
  glm::vec3 launch_velocity = {};
  glm::vec3 trigger_half_extents = {1.0f, 0.6f, 1.0f};
};

struct SpeedPadComponent {
  // unit length, horizontal
  glm::vec3 direction = {0.0f, 0.0f, -1.0f};
  f32 velocity_multiplier = 1.5f;
  f32 min_exit_speed = 12.0f;
  f32 max_exit_speed = 22.0f;
  // in the pad's local frame, z along `direction`
  glm::vec3 trigger_half_extents = {1.5f, 0.8f, 3.0f};
};

struct ItemSpawnerComponent {
  ItemKind kind = ItemKind::HealthSmall;
  f32 respawn_time = 15.0f;
  f32 respawn_remaining = 0.0f;
  f32 trigger_radius = 1.0f;
  f32 trigger_half_height = 1.2f;
  // floats and spins above the spawner, hidden while the item is taken
  flecs::entity visual = {};
  bool is_available = true;
  // client side: a request is in flight, cleared by the host's reply
  bool is_requested = false;
};

// who decides when an item is taken: everyone for themselves, or the host for both players of a LAN match
enum class ItemAuthority : u8 { Local, Host, Client };

struct JumpPadInfo {
  // center of the pad on the floor
  glm::vec3 position = {};
  glm::vec3 destination = {};
  f32 flight_time = 1.0f;
};

struct SpeedPadInfo {
  // center of the strip on the floor
  glm::vec3 position = {};
  // the strip pushes along `yaw_forward(yaw)`
  f32 yaw = 0.0f;
  // width across, length along the push
  glm::vec2 size = {3.0f, 6.0f};
  f32 velocity_multiplier = 1.5f;
};

struct ItemSpawnerInfo {
  ItemKind kind = ItemKind::HealthSmall;
  // on the floor under the item
  glm::vec3 position = {};
};

struct MapActor {
  flecs::entity entity = {};
  Health* health = nullptr;
  // null for actors that can't carry weapon pickups
  Arsenal* arsenal = nullptr;
  bool is_alive = true;
};

struct PickupEvent {
  ItemKind kind = ItemKind::HealthSmall;
  flecs::entity actor = {};
  // health, armor or reserve ammo actually gained
  i32 amount = 0;
  u16 spawner = 0;
};

struct MapEvents {
  ankerl::svector<PickupEvent, 4> pickups = {};
  ankerl::svector<flecs::entity, 4> launched = {};
  ankerl::svector<flecs::entity, 4> boosted = {};
  ankerl::svector<ItemKind, 4> respawned = {};
  ankerl::svector<u16, 4> respawned_spawners = {};
  // client authority only: useful available items the local actor overlaps and has not asked for yet
  ankerl::svector<u16, 4> item_requests = {};
};

auto item_name(ItemKind kind) -> std::string_view;
auto item_respawn_time(ItemKind kind) -> f32;
auto jump_pad_velocity(glm::vec3 from, glm::vec3 to, f32 flight_time, f32 gravity = ARENA_GRAVITY) -> glm::vec3;

auto spawn_jump_pad(Scene& scene, AssetLibrary& assets, const JumpPadInfo& info) -> flecs::entity;
auto spawn_speed_pad(Scene& scene, AssetLibrary& assets, const SpeedPadInfo& info) -> flecs::entity;
auto spawn_item_spawner(Scene& scene, AssetLibrary& assets, const ItemSpawnerInfo& info) -> flecs::entity;

// run before the scene's physics step so the new velocities take effect this frame
// `actors` are the characters this machine decides for, the host never passes the remote player
auto update_map_entities(
  Scene& scene, std::span<const MapActor> actors, f32 dt, ItemAuthority authority = ItemAuthority::Local
) -> MapEvents;
auto reset_item_spawners(Scene& scene) -> void;

// spawners in creation order, the index is what travels over the network
auto item_spawner_count(Scene& scene) -> usize;
// bit i set when spawner i is available
auto item_availability_mask(Scene& scene) -> u64;
auto apply_item_availability_mask(Scene& scene, u64 mask) -> void;
// host: marks an available spawner taken by the remote player and starts its respawn, false when it was not available
auto take_item_for_remote(Scene& scene, u16 index) -> bool;
// client: the host said the item is gone. `actor` receives the effect when it was the local player who took it
auto apply_item_taken(Scene& scene, u16 index, const MapActor* actor) -> option<PickupEvent>;
auto apply_item_respawned(Scene& scene, u16 index) -> void;
} // namespace ox::shooter
