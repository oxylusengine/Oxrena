#include <algorithm>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec2.hpp>
#include <limits>
#include <string>
#include <string_view>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Arena.hpp"
#include "Shooter/Arsenal.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/Bot.hpp"
#include "Shooter/Combat.hpp"

namespace ox::shooter {
constexpr auto CAPSULE_CYLINDER_HEIGHT = 1.12f;
constexpr auto CAPSULE_RADIUS = 0.3f;
constexpr auto EYE_HEIGHT = 1.55f;
constexpr auto CHEST_HEIGHT = 1.2f;
constexpr auto PLAYER_EYE_HEIGHT = 1.62f;
constexpr auto HIDDEN_Y = -500.0f;

constexpr auto PATROL_SPEED = 3.8f;
constexpr auto SEARCH_SPEED = 4.8f;
constexpr auto RETREAT_SPEED = 6.0f;
constexpr auto STRAFE_SPEED = 3.2f;
constexpr auto APPROACH_SPEED = 4.2f;
constexpr auto ACCELERATION = 30.0f;
constexpr auto ENGAGE_TURN_RATE_DEGREES = 240.0f;
constexpr auto PATH_TURN_RATE_DEGREES = 360.0f;
constexpr auto WAYPOINT_RADIUS = 0.7f;
constexpr auto STUCK_INTERVAL = 1.0f;
constexpr auto STUCK_DISTANCE = 0.25f;
constexpr auto BLOCKED_SPEED = 0.8f;
constexpr auto BLOCKED_TIME = 0.25f;

constexpr auto SIGHT_RANGE = 70.0f;
constexpr auto HEARING_RANGE = 45.0f;
constexpr auto FOV_HALF_DEGREES = 75.0f;
constexpr auto ALERT_TIME = 3.0;
constexpr auto REACTION_DELAY = 0.35f;
constexpr auto LOST_SIGHT_TIME = 0.8f;
constexpr auto SEARCH_TIME = 7.0f;
constexpr auto LOW_HEALTH = 35.0f;
constexpr auto RETREAT_HOLD_TIME = 3.5f;
constexpr auto RETREAT_COOLDOWN = 12.0f;
constexpr auto RETREAT_RETRY_DELAY = 3.0f;
constexpr auto COVER_MIN_PLAYER_DISTANCE = 6.0f;
constexpr auto PATROL_MIN_LEG = 8.0f;
constexpr auto PATROL_ATTEMPTS = 8;

constexpr auto ENGAGE_MIN_RANGE = 8.0f;
constexpr auto ENGAGE_MAX_RANGE = 20.0f;
constexpr auto STRAFE_MIN_TIME = 0.8f;
constexpr auto STRAFE_MAX_TIME = 1.6f;
constexpr auto FIRE_INTERVAL = 0.1f;
constexpr auto ARENA_FIRE_SCALE = 1.3f;
constexpr auto ARENA_CONE_SCALE = 0.7f;
constexpr auto MAW_MAX_RANGE = 9.0f;
constexpr auto ROCKET_MIN_RANGE = 6.0f;
constexpr auto ROCKET_MAX_RANGE = 32.0f;
constexpr auto ROCKET_LEAD_SPEED = 30.0f;
constexpr auto ROCKET_AIM_HEIGHT = 0.3f;
constexpr auto TENDRIL_MAX_RANGE = 20.0f;
constexpr auto NEEDLE_MIN_RANGE = 14.0f;
constexpr auto MAGAZINE_SIZE = 30;
constexpr auto RELOAD_TIME = 2.4f;
constexpr auto BURST_MIN = 3;
constexpr auto BURST_MAX = 6;
constexpr auto BURST_PAUSE_MIN = 0.35f;
constexpr auto BURST_PAUSE_MAX = 0.8f;
constexpr auto ACCURACY_CONE_DEGREES = 2.2f;
constexpr auto ACCURACY_PER_SPEED_DEGREES = 0.25f;
constexpr auto MOVING_CONE_BONUS_DEGREES = 1.0f;
constexpr auto AIM_TOLERANCE_DEGREES = 6.0f;
constexpr auto FLASH_TIME = 0.045f;

constexpr auto REMOTE_INTERPOLATION_DELAY = 0.1;
constexpr auto REMOTE_MAX_EXTRAPOLATION = 0.25;
constexpr auto REMOTE_OFFSET_SMOOTHING = 0.1;

constexpr auto RESPAWN_DELAY = 3.0f;
constexpr auto TILT_TIME = 0.45f;
constexpr auto TILT_LIFT = 0.16f;

constexpr auto ACOLYTE_ACCENT_DECAY = 8.0f;
constexpr auto MONOLITH_ACCENT_DECAY = 3.0f;
constexpr auto MONOLITH_FLARE_WINDOW = 0.1;

static auto flat(glm::vec3 v) -> glm::vec3 { return glm::vec3(v.x, 0.0f, v.z); }

static auto yaw_toward(glm::vec3 direction) -> f32 { return std::atan2(-direction.x, -direction.z); }

static auto turn_toward(f32 current, f32 target, f32 max_delta) -> f32 {
  const auto difference = wrap_angle(target - current);
  return wrap_angle(current + glm::clamp(difference, -max_delta, max_delta));
}

static auto set_flash(Bot& bot, bool is_visible) -> void {
  if (is_visible == bot.is_flash_shown) {
    return;
  }

  bot.is_flash_shown = is_visible;
  const auto local = is_visible ? RIFLE_FLASH_POSITION : glm::vec3(0.0f, HIDDEN_Y, 0.0f);
  set_transform(bot.active_rig().flash, local, glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f));
}

static auto drive_accent(Bot& bot, f64 now, f32 dt, bool is_firing) -> f32 {
  switch (bot.champion) {
    case ChampionKind::Acolyte: {
      bot.accent_drive = is_firing ? 1.0f : std::max(bot.accent_drive - ACOLYTE_ACCENT_DECAY * dt, 0.0f);
      break;
    }
    case ChampionKind::Monolith: {
      const auto is_damaged = now - bot.health.last_damage_time < MONOLITH_FLARE_WINDOW;
      const auto is_armor_gained = bot.health.armor > bot.last_armor + 1.0e-3f;
      bot.accent_drive = is_damaged || is_armor_gained ? 1.0f
                                                       : std::max(bot.accent_drive - MONOLITH_ACCENT_DECAY * dt, 0.0f);
      break;
    }
    case ChampionKind::Herald: {
      bot.accent_drive = 0.25f + 0.25f * std::sin(bot.active_rig().time * 2.0f);
      break;
    }
    case ChampionKind::Count: break;
  }

  bot.last_armor = bot.health.armor;
  return bot.accent_drive;
}

static auto animate_bot(Bot& bot, f64 now, f32 dt, bool is_firing) -> void {
  const auto velocity = bot.velocity();
  const auto planar = glm::length(flat(velocity));
  auto move_direction = glm::vec2(0.0f, 1.0f);
  if (planar > 0.1f) {
    move_direction = glm::vec2(
      glm::dot(velocity, yaw_right(bot.yaw)) / planar,
      glm::dot(velocity, yaw_forward(bot.yaw)) / planar
    );
  }

  animate_character(
    bot.active_rig(),
    CharacterPose{
      .planar_speed = planar,
      .move_direction = move_direction,
      .aim_pitch = bot.aim_pitch,
      .is_firing = is_firing,
      .is_dead = bot.state == BotState::Dead,
      .accent = drive_accent(bot, now, dt, is_firing),
    },
    dt
  );
}

static auto place_bodies(Bot& bot) -> void {
  const auto identity = glm::quat::wxyz(1.0f, 0.0f, 0.0f, 0.0f);
  for (usize i = 0; i < CHAMPION_COUNT; i++) {
    if (bot.is_visible && i == static_cast<usize>(bot.champion)) {
      set_transform(
        bot.bodies[i],
        glm::vec3(0.0f, TILT_LIFT * std::sin(bot.applied_tilt), 0.0f),
        glm::angleAxis(bot.applied_tilt, glm::vec3(1.0f, 0.0f, 0.0f))
      );
    } else {
      set_transform(bot.bodies[i], glm::vec3(0.0f, HIDDEN_Y, 0.0f), identity);
    }
  }
}

static auto apply_tilt(Bot& bot, f32 tilt) -> void {
  if (std::abs(tilt - bot.applied_tilt) < 1.0e-4f) {
    return;
  }

  bot.applied_tilt = tilt;
  place_bodies(bot);
}

static auto stop_moving(Bot& bot, f32 dt) -> void { drive_character(bot.entity, glm::vec2(0.0f), ACCELERATION, dt); }

static auto reachable_nav_point(const Scene& scene, const Arena& arena, glm::vec3 position) -> u32 {
  auto best = nearest_nav_point(arena, position);
  auto best_distance = std::numeric_limits<f32>::max();
  const auto origin = position + glm::vec3(0.0f, 0.4f, 0.0f);
  for (usize i = 0; i < arena.nav_points.size(); i++) {
    const auto delta = arena.nav_points[i] - position;
    const auto distance = delta.x * delta.x + delta.y * delta.y * 4.0f + delta.z * delta.z;
    if (distance >= best_distance) {
      continue;
    }

    const auto to_point = arena.nav_points[i] + glm::vec3(0.0f, 0.4f, 0.0f) - origin;
    if (raycast_static(scene, origin, to_point, glm::length(to_point)).has_value()) {
      continue;
    }

    best = static_cast<u32>(i);
    best_distance = distance;
  }

  return best;
}

static auto plan_path_to(Bot& bot, const Scene& scene, const Arena& arena, glm::vec3 goal) -> bool {
  bot.path_index = 0;
  bot.stuck_time = 0.0f;
  bot.stuck_reference = bot.foot_position();
  if (arena.nav_points.empty()) {
    bot.path.clear();
    return false;
  }

  bot.path = find_path(
    arena,
    reachable_nav_point(scene, arena, bot.foot_position()),
    nearest_nav_point(arena, goal)
  );
  return !bot.path.empty();
}

static auto plan_patrol_leg(Bot& bot, const Scene& scene, const Arena& arena, Rng& rng) -> void {
  bot.path.clear();
  bot.path_index = 0;
  if (arena.nav_points.empty()) {
    return;
  }

  const auto foot = bot.foot_position();
  const auto start = reachable_nav_point(scene, arena, foot);
  for (i32 attempt = 0; attempt < PATROL_ATTEMPTS; attempt++) {
    const auto goal = static_cast<u32>(rng.range_int(0, static_cast<i32>(arena.nav_points.size()) - 1));
    if (glm::distance(arena.nav_points[goal], foot) < PATROL_MIN_LEG) {
      continue;
    }

    auto candidate = find_path(arena, start, goal);
    if (candidate.empty()) {
      continue;
    }

    bot.path = candidate;
    bot.stuck_time = 0.0f;
    bot.stuck_reference = foot;
    return;
  }
}

static auto follow_path(Bot& bot, const Arena& arena, f32 speed, f32 dt) -> bool {
  if (bot.path_index >= bot.path.size()) {
    return true;
  }

  const auto foot = bot.foot_position();
  const auto offset = flat(arena.nav_points[bot.path[bot.path_index]] - foot);
  const auto distance = glm::length(offset);
  if (distance < WAYPOINT_RADIUS) {
    bot.path_index += 1;
    return bot.path_index >= bot.path.size();
  }

  const auto direction = offset / distance;
  drive_character(bot.entity, glm::vec2(direction.x, direction.z) * speed, ACCELERATION, dt);
  bot.yaw = turn_toward(bot.yaw, yaw_toward(direction), glm::radians(PATH_TURN_RATE_DEGREES) * dt);

  bot.stuck_time += dt;
  if (bot.stuck_time >= STUCK_INTERVAL) {
    if (glm::distance(flat(foot), flat(bot.stuck_reference)) < STUCK_DISTANCE) {
      bot.path.clear();
      bot.path_index = 0;
      return true;
    }

    bot.stuck_reference = foot;
    bot.stuck_time = 0.0f;
  }

  return false;
}

static auto can_see_target(const Bot& bot, const Scene& scene, const BotTarget& target, f64 now) -> bool {
  if (!target.is_alive) {
    return false;
  }

  const auto eye = bot.eye_position();
  const auto to_chest = target.position + glm::vec3(0.0f, CHEST_HEIGHT, 0.0f) - eye;
  const auto distance = glm::length(to_chest);
  if (distance > SIGHT_RANGE || distance < 1.0e-3f) {
    return false;
  }

  const auto is_alert = bot.state == BotState::Engage || (target.is_noisy && distance < HEARING_RANGE) ||
                        now - bot.health.last_damage_time < ALERT_TIME;
  if (!is_alert) {
    const auto flat_direction = glm::normalize(flat(to_chest));
    if (glm::dot(yaw_forward(bot.yaw), flat_direction) < std::cos(glm::radians(FOV_HALF_DEGREES))) {
      return false;
    }
  }

  const auto hit = raycast(scene, eye, to_chest, distance + 1.0f, character_body(bot.entity));
  return hit.has_value() && hit->entity == target.entity;
}

static auto pick_cover(const Bot& bot, const Scene& scene, const Arena& arena, const BotTarget& target)
  -> option<glm::vec3> {
  const auto foot = bot.foot_position();
  const auto player_eye = target.position + glm::vec3(0.0f, PLAYER_EYE_HEIGHT, 0.0f);
  auto best = option<glm::vec3>(nullopt);
  auto best_distance = std::numeric_limits<f32>::max();
  for (const auto& cover : arena.cover_points) {
    const auto distance = glm::distance(cover, foot);
    if (distance >= best_distance || glm::distance(cover, target.position) < COVER_MIN_PLAYER_DISTANCE) {
      continue;
    }

    const auto to_cover = cover + glm::vec3(0.0f, 1.0f, 0.0f) - player_eye;
    if (!raycast_static(scene, player_eye, to_cover, glm::length(to_cover)).has_value()) {
      continue;
    }

    best = cover;
    best_distance = distance;
  }

  return best;
}

static auto enter_engage(Bot& bot) -> void {
  bot.state = BotState::Engage;
  bot.reaction_remaining = REACTION_DELAY;
  bot.lost_sight_time = 0.0f;
  bot.burst_remaining = 0;
  bot.burst_pause = 0.1f;
  bot.strafe_remaining = 0.2f;
  bot.path.clear();
  bot.path_index = 0;
}

static auto begin_search(Bot& bot, const Scene& scene, const Arena& arena) -> void {
  bot.state = BotState::Search;
  bot.search_remaining = SEARCH_TIME;
  plan_path_to(bot, scene, arena, bot.last_known_position);
}

static auto begin_retreat(Bot& bot, const Scene& scene, const Arena& arena, const BotTarget& target) -> void {
  const auto cover = pick_cover(bot, scene, arena, target);
  if (!cover.has_value() || !plan_path_to(bot, scene, arena, *cover)) {
    bot.retreat_cooldown = RETREAT_RETRY_DELAY;
    return;
  }

  bot.state = BotState::Retreat;
  bot.retreat_hold = RETREAT_HOLD_TIME;
  bot.burst_remaining = 0;
}

static auto run_patrol(Bot& bot, const Scene& scene, const Arena& arena, Rng& rng, f32 dt) -> void {
  if (bot.path_index < bot.path.size()) {
    if (follow_path(bot, arena, PATROL_SPEED, dt)) {
      bot.idle_remaining = rng.range(0.4f, 1.2f);
    }

    return;
  }

  stop_moving(bot, dt);
  bot.idle_remaining -= dt;
  if (bot.idle_remaining > 0.0f) {
    return;
  }

  plan_patrol_leg(bot, scene, arena, rng);
  if (bot.path.empty()) {
    bot.idle_remaining = 0.5f;
  }
}

static auto run_search(Bot& bot, const Scene& scene, const Arena& arena, Rng& rng, f32 dt) -> void {
  bot.search_remaining -= dt;
  if (bot.search_remaining <= 0.0f) {
    bot.state = BotState::Patrol;
    bot.path.clear();
    bot.path_index = 0;
    bot.idle_remaining = 0.0f;
    return;
  }

  if (bot.path_index < bot.path.size()) {
    follow_path(bot, arena, SEARCH_SPEED, dt);
    return;
  }

  plan_patrol_leg(bot, scene, arena, rng);
  if (bot.path.empty()) {
    stop_moving(bot, dt);
  }
}

static auto run_retreat(Bot& bot, const Scene& scene, const Arena& arena, bool is_visible, f32 dt) -> void {
  if (bot.path_index < bot.path.size()) {
    follow_path(bot, arena, RETREAT_SPEED, dt);
    return;
  }

  stop_moving(bot, dt);
  if (is_visible) {
    enter_engage(bot);
    return;
  }

  bot.retreat_hold -= dt;
  if (bot.retreat_hold <= 0.0f) {
    bot.retreat_cooldown = RETREAT_COOLDOWN;
    begin_search(bot, scene, arena);
  }
}

static auto pick_arena_weapon(const Arsenal& arsenal, f32 distance) -> WeaponKind {
  const auto is_usable = [&arsenal](WeaponKind kind) -> bool {
    const auto index = static_cast<usize>(kind);
    return arsenal.is_owned[index] && arsenal.ammo[index] > 0;
  };

  if (distance < MAW_MAX_RANGE && is_usable(WeaponKind::Shotgun)) {
    return WeaponKind::Shotgun;
  }

  if (distance > ROCKET_MIN_RANGE && distance < ROCKET_MAX_RANGE && is_usable(WeaponKind::RocketLauncher)) {
    return WeaponKind::RocketLauncher;
  }

  if (distance < TENDRIL_MAX_RANGE && is_usable(WeaponKind::LightningGun)) {
    return WeaponKind::LightningGun;
  }

  if (distance > NEEDLE_MIN_RANGE && is_usable(WeaponKind::Railgun)) {
    return WeaponKind::Railgun;
  }

  return WeaponKind::Rifle;
}

static auto run_engage(
  Bot& bot, const Scene& scene, const Arena& arena, const BotTarget& target, Rng& rng, bool is_visible, f32 dt
) -> option<BotShot> {
  if (!target.is_alive) {
    bot.state = BotState::Patrol;
    bot.path.clear();
    bot.path_index = 0;
    bot.idle_remaining = 0.5f;
    stop_moving(bot, dt);
    return nullopt;
  }

  bot.lost_sight_time = is_visible ? 0.0f : bot.lost_sight_time + dt;
  if (bot.lost_sight_time > LOST_SIGHT_TIME) {
    begin_search(bot, scene, arena);
    return nullopt;
  }

  const auto eye = bot.eye_position();
  const auto aim_point = (is_visible ? target.position : bot.last_known_position) + glm::vec3(0.0f, CHEST_HEIGHT, 0.0f);
  const auto to_aim = aim_point - eye;
  const auto distance = glm::length(to_aim);
  const auto flat_offset = flat(to_aim);
  const auto flat_distance = glm::length(flat_offset);
  const auto facing = flat_distance > 1.0e-3f ? flat_offset / flat_distance : yaw_forward(bot.yaw);
  const auto desired_yaw = yaw_toward(facing);
  bot.yaw = turn_toward(bot.yaw, desired_yaw, glm::radians(ENGAGE_TURN_RATE_DEGREES) * dt);
  const auto aim_error = std::abs(wrap_angle(desired_yaw - bot.yaw));
  bot.aim_pitch = std::atan2(to_aim.y, std::max(flat_distance, 0.1f));

  bot.strafe_remaining -= dt;
  const auto current_speed = glm::length(flat(character_velocity(bot.entity)));
  bot.blocked_time = current_speed < BLOCKED_SPEED ? bot.blocked_time + dt : 0.0f;
  const auto is_blocked = bot.blocked_time > BLOCKED_TIME;
  if (bot.strafe_remaining <= 0.0f || is_blocked) {
    bot.strafe_sign = is_blocked ? -bot.strafe_sign : (rng.range(0.0f, 1.0f) < 0.5f ? -1.0f : 1.0f);
    bot.strafe_remaining = rng.range(STRAFE_MIN_TIME, STRAFE_MAX_TIME);
    bot.blocked_time = 0.0f;
  }

  auto wish = glm::vec3(-facing.z, 0.0f, facing.x) * (bot.strafe_sign * STRAFE_SPEED);
  if (flat_distance > ENGAGE_MAX_RANGE) {
    wish += facing * APPROACH_SPEED;
  } else if (flat_distance < ENGAGE_MIN_RANGE) {
    wish -= facing * APPROACH_SPEED;
  }

  drive_character(bot.entity, glm::vec2(wish.x, wish.z), ACCELERATION, dt);

  bot.reaction_remaining = std::max(bot.reaction_remaining - dt, 0.0f);
  if (!is_visible || bot.reaction_remaining > 0.0f || bot.reload_remaining > 0.0f || distance < 0.1f) {
    return nullopt;
  }

  auto cone = ACCURACY_CONE_DEGREES + ACCURACY_PER_SPEED_DEGREES * glm::length(flat(target.velocity));
  if (current_speed > 1.0f) {
    cone += MOVING_CONE_BONUS_DEGREES;
  }

  const auto is_on_target = aim_error <= glm::radians(AIM_TOLERANCE_DEGREES);
  const auto arena_weapon = pick_arena_weapon(bot.arsenal, distance);
  if (arena_weapon != WeaponKind::Rifle) {
    if (bot.fire_cooldown > 0.0f || !is_on_target) {
      return nullopt;
    }

    bot.arsenal.ammo[static_cast<usize>(arena_weapon)] -= 1;
    bot.fire_cooldown += weapon_stats(arena_weapon).fire_interval * ARENA_FIRE_SCALE;
    bot.flash_remaining = FLASH_TIME;
    set_flash(bot, true);
    end_protection(bot.health);

    auto aim = to_aim;
    if (arena_weapon == WeaponKind::RocketLauncher) {
      const auto lead = target.velocity * (distance / ROCKET_LEAD_SPEED);
      aim = target.position + glm::vec3(0.0f, ROCKET_AIM_HEIGHT, 0.0f) + lead - eye;
    }

    return BotShot{
      .origin = eye,
      .direction = spread_direction(glm::normalize(aim), cone * ARENA_CONE_SCALE, rng),
      .kind = arena_weapon,
    };
  }

  if (bot.ammo <= 0) {
    bot.reload_remaining = RELOAD_TIME;
    bot.burst_remaining = 0;
    return nullopt;
  }

  bot.burst_pause = std::max(bot.burst_pause - dt, 0.0f);
  if (bot.burst_remaining <= 0 && bot.burst_pause <= 0.0f) {
    bot.burst_remaining = rng.range_int(BURST_MIN, BURST_MAX);
  }

  if (bot.burst_remaining <= 0 || bot.fire_cooldown > 0.0f || !is_on_target) {
    return nullopt;
  }

  bot.ammo -= 1;
  bot.burst_remaining -= 1;
  bot.fire_cooldown += FIRE_INTERVAL;
  bot.flash_remaining = FLASH_TIME;
  set_flash(bot, true);
  end_protection(bot.health);
  if (bot.burst_remaining <= 0) {
    bot.burst_pause = rng.range(BURST_PAUSE_MIN, BURST_PAUSE_MAX);
  }

  return BotShot{.origin = eye, .direction = spread_direction(to_aim / distance, cone, rng)};
}

static auto update_dead(
  Bot& bot, const Scene& scene, const Arena& arena, const BotTarget& target, Rng& rng, f64 now, f32 dt
) -> void {
  bot.dead_time += dt;
  stop_moving(bot, dt);
  apply_tilt(bot, glm::smoothstep(0.0f, TILT_TIME, bot.dead_time) * glm::half_pi<f32>());
  if (bot.dead_time >= RESPAWN_DELAY) {
    const auto enemy_eye = target.position + glm::vec3(0.0f, PLAYER_EYE_HEIGHT, 0.0f);
    bot.respawn(scene, choose_spawn(scene, arena.bot_spawns, enemy_eye, target.is_alive, rng), rng, now);
  }
}

auto Bot::spawn(this Bot& self, Scene& scene, AssetLibrary& assets, glm::vec3 position, f32 facing) -> void {
  self.yaw = facing;

  self.entity = scene.create_entity("bot", true);
  self.entity.set<TransformComponent>({.position = position, .rotation = yaw_rotation(facing)});
  auto controller = CharacterControllerComponent{};
  controller.character_height_standing = CAPSULE_CYLINDER_HEIGHT;
  controller.character_radius_standing = CAPSULE_RADIUS;
  controller.interpolation = true;
  self.entity.set<CharacterControllerComponent>(controller);

  for (usize i = 0; i < CHAMPION_COUNT; i++) {
    const auto kind = static_cast<ChampionKind>(i);
    self.bodies[i] = scene.create_entity("bot_body_" + std::to_string(i), true);
    self.bodies[i].child_of(self.entity);
    self.bodies[i].modified<TransformComponent>();
    self.rigs[i] = build_character(scene, assets, self.bodies[i], kind);
  }

  self.champion = ChampionKind::Acolyte;
  place_bodies(self);
  self.light.build(scene, "bot_muzzle_light");
}

auto Bot::active_rig(this Bot& self) -> CharacterRig& { return self.rigs[static_cast<usize>(self.champion)]; }

auto Bot::set_champion(this Bot& self, ChampionKind kind) -> void {
  if (kind == self.champion) {
    return;
  }

  set_flash(self, false);
  if (auto* light = self.active_rig().accent_light.try_get_mut<LightComponent>()) {
    light->intensity = 0.0f;
  }

  self.champion = kind;
  self.accent_drive = 0.0f;
  place_bodies(self);
}

auto Bot::respawn(this Bot& self, const Scene& scene, const SpawnPoint& spawn_point, Rng& rng, f64 now) -> void {
  self.set_champion(static_cast<ChampionKind>(rng.range_int(0, static_cast<i32>(CHAMPION_COUNT) - 1)));
  teleport_character(scene, self.entity, spawn_point.position, spawn_point.yaw);
  reset_health(self.health);
  self.arsenal.reset();
  grant_protection(self.health, now);
  self.state = BotState::Patrol;
  self.yaw = spawn_point.yaw;
  self.path.clear();
  self.path_index = 0;
  self.ammo = MAGAZINE_SIZE;
  self.burst_remaining = 0;
  self.fire_cooldown = 0.0f;
  self.burst_pause = 0.0f;
  self.reload_remaining = 0.0f;
  self.reaction_remaining = 0.0f;
  self.lost_sight_time = 0.0f;
  self.idle_remaining = 1.0f;
  self.retreat_cooldown = 0.0f;
  self.dead_time = 0.0f;
  self.flash_remaining = 0.0f;
  apply_tilt(self, 0.0f);
  set_flash(self, false);
}

auto Bot::kill(this Bot& self) -> void {
  self.state = BotState::Dead;
  self.dead_time = 0.0f;
  self.burst_remaining = 0;
  self.flash_remaining = 0.0f;
  self.path.clear();
  self.path_index = 0;
  set_flash(self, false);
}

auto Bot::update(
  this Bot& self, Scene& scene, const Arena& arena, const BotTarget& target, Rng& rng, f64 now, f32 dt
) -> option<BotShot> {
  ZoneScoped;

  self.flash_remaining = std::max(self.flash_remaining - dt, 0.0f);
  set_flash(self, self.flash_remaining > 0.0f);
  self.light.update(dt, rifle_muzzle_world(self.active_rig().rifle));

  if (self.state == BotState::Dead) {
    update_dead(self, scene, arena, target, rng, now, dt);
    animate_bot(self, now, dt, false);
    return nullopt;
  }

  update_regen(self.health, dt, now);
  self.retreat_cooldown = std::max(self.retreat_cooldown - dt, 0.0f);
  self.fire_cooldown = std::max(self.fire_cooldown - dt, -dt);

  if (self.reload_remaining > 0.0f) {
    self.reload_remaining -= dt;
    if (self.reload_remaining <= 0.0f) {
      self.ammo = MAGAZINE_SIZE;
    }
  } else if (self.state != BotState::Engage && self.ammo < MAGAZINE_SIZE) {
    self.reload_remaining = RELOAD_TIME;
  }

  const auto is_visible = can_see_target(self, scene, target, now);
  if (is_visible) {
    self.last_known_position = target.position;
  }

  const auto is_low_health = self.health.current < LOW_HEALTH;
  if (self.state != BotState::Retreat && is_low_health && self.retreat_cooldown <= 0.0f && target.is_alive) {
    begin_retreat(self, scene, arena, target);
  }

  const auto is_calm = self.state == BotState::Patrol || self.state == BotState::Search;
  if (is_calm && is_visible) {
    enter_engage(self);
  }

  auto shot = option<BotShot>(nullopt);
  switch (self.state) {
    case BotState::Patrol : run_patrol(self, scene, arena, rng, dt); break;
    case BotState::Engage : shot = run_engage(self, scene, arena, target, rng, is_visible, dt); break;
    case BotState::Search : run_search(self, scene, arena, rng, dt); break;
    case BotState::Retreat: run_retreat(self, scene, arena, is_visible, dt); break;
    case BotState::Dead   : break;
  }

  if (shot.has_value()) {
    self.light.trigger();
  }

  if (self.state != BotState::Engage) {
    self.aim_pitch = move_toward(self.aim_pitch, 0.0f, dt * 2.0f);
  }

  animate_bot(self, now, dt, shot.has_value());
  set_character_yaw(scene, self.entity, self.yaw);
  return shot;
}

auto Bot::velocity(this const Bot& self) -> glm::vec3 {
  return self.is_remote ? self.remote_velocity : character_velocity(self.entity);
}

auto Bot::is_grounded(this const Bot& self) -> bool {
  return self.is_remote ? self.is_remote_grounded : character_is_grounded(self.entity);
}

auto Bot::set_hidden(this Bot& self, const Scene& scene, bool is_hidden) -> void {
  self.is_visible = !is_hidden;
  place_bodies(self);
  if (is_hidden) {
    set_flash(self, false);
    teleport_character(scene, self.entity, glm::vec3(0.0f, HIDDEN_Y, 0.0f), self.yaw);
  }
}

auto Bot::destroy(this Bot& self) -> void {
  // the rigs, bodies, lights on the rig and the weapon parts hang under the root
  if (self.entity.is_alive()) {
    self.entity.destruct();
  }

  if (self.light.entity.is_alive()) {
    self.light.entity.destruct();
  }
}

auto Bot::clear_samples(this Bot& self) -> void {
  self.sample_count = 0;
  self.has_sequence = false;
  self.has_clock_offset = false;
}

auto Bot::push_sample(this Bot& self, const StateMsg& message, f64 now) -> void {
  // unreliable packets can arrive out of order
  if (self.has_sequence && static_cast<i32>(message.sequence - self.last_sequence) <= 0) {
    return;
  }

  self.has_sequence = true;
  self.last_sequence = message.sequence;

  const auto offset = now - message.time;
  self.clock_offset = self.has_clock_offset ? self.clock_offset + (offset - self.clock_offset) * REMOTE_OFFSET_SMOOTHING
                                            : offset;
  self.has_clock_offset = true;

  if (message.champion < CHAMPION_COUNT) {
    self.set_champion(static_cast<ChampionKind>(message.champion));
  }

  const auto flags = message.flags;
  self.is_remote_protected = (flags & static_cast<u8>(StateFlag::Protected)) != 0;
  self.is_remote_grounded = (flags & static_cast<u8>(StateFlag::Grounded)) != 0;
  self.is_remote_firing = (flags & static_cast<u8>(StateFlag::Firing)) != 0;

  if (self.sample_count == REMOTE_SAMPLE_CAPACITY) {
    std::copy(self.samples.begin() + 1, self.samples.end(), self.samples.begin());
    self.sample_count -= 1;
  }

  self.samples[self.sample_count] = RemoteSample{
    .time = message.time,
    .position = message.position,
    .velocity = message.velocity,
    .yaw = message.yaw,
    .pitch = message.pitch,
  };
  self.sample_count += 1;
}

auto Bot::remote_respawn(this Bot& self, const Scene& scene, glm::vec3 position, f32 facing, f64 now) -> void {
  self.clear_samples();
  self.is_visible = true;
  self.state = BotState::Patrol;
  self.yaw = facing;
  self.aim_pitch = 0.0f;
  self.remote_velocity = glm::vec3(0.0f);
  self.dead_time = 0.0f;
  self.flash_remaining = 0.0f;
  reset_health(self.health);
  grant_protection(self.health, now);
  apply_tilt(self, 0.0f);
  place_bodies(self);
  set_flash(self, false);
  teleport_character(scene, self.entity, position, facing);
}

auto Bot::show_fire(this Bot& self) -> void {
  self.flash_remaining = FLASH_TIME;
  set_flash(self, true);
  self.light.trigger();
}

auto Bot::update_remote(this Bot& self, const Scene& scene, f64 now, f32 dt) -> void {
  ZoneScoped;

  self.flash_remaining = std::max(self.flash_remaining - dt, 0.0f);
  set_flash(self, self.flash_remaining > 0.0f);
  self.light.update(dt, rifle_muzzle_world(self.active_rig().rifle));

  if (!self.is_visible) {
    set_character_velocity(self.entity, glm::vec3(0.0f));
    return;
  }

  if (self.state == BotState::Dead) {
    self.dead_time += dt;
    apply_tilt(self, glm::smoothstep(0.0f, TILT_TIME, self.dead_time) * glm::half_pi<f32>());
    animate_bot(self, now, dt, false);
    return;
  }

  if (self.sample_count == 0) {
    animate_bot(self, now, dt, false);
    return;
  }

  const auto target_time = now - self.clock_offset - REMOTE_INTERPOLATION_DELAY;
  const auto& newest = self.samples[self.sample_count - 1];
  auto pose = self.samples[0];
  if (target_time >= newest.time) {
    const auto lead = static_cast<f32>(std::min(target_time - newest.time, REMOTE_MAX_EXTRAPOLATION));
    pose = newest;
    pose.position += glm::vec3(newest.velocity.x, 0.0f, newest.velocity.z) * lead;
  } else if (target_time > self.samples[0].time) {
    for (usize i = 0; i + 1 < self.sample_count; i++) {
      const auto& from = self.samples[i];
      const auto& to = self.samples[i + 1];
      if (target_time < from.time || target_time > to.time) {
        continue;
      }

      const auto span = to.time - from.time;
      const auto t = span > 1.0e-6 ? static_cast<f32>((target_time - from.time) / span) : 1.0f;
      pose.time = target_time;
      pose.position = glm::mix(from.position, to.position, t);
      pose.velocity = glm::mix(from.velocity, to.velocity, t);
      pose.yaw = wrap_angle(from.yaw + wrap_angle(to.yaw - from.yaw) * t);
      pose.pitch = glm::mix(from.pitch, to.pitch, t);
      break;
    }
  }

  // keep one sample behind the render time, the rest is history
  while (self.sample_count > 2 && self.samples[1].time <= target_time) {
    std::copy(self.samples.begin() + 1, self.samples.begin() + static_cast<std::ptrdiff_t>(self.sample_count), self.samples.begin());
    self.sample_count -= 1;
  }

  self.yaw = pose.yaw;
  self.aim_pitch = pose.pitch;
  self.remote_velocity = pose.velocity;
  teleport_character(scene, self.entity, pose.position, pose.yaw);
  animate_bot(self, now, dt, self.is_remote_firing);
}

auto Bot::foot_position(this const Bot& self) -> glm::vec3 { return character_position(self.entity); }

auto Bot::eye_position(this const Bot& self) -> glm::vec3 {
  return self.foot_position() + glm::vec3(0.0f, EYE_HEIGHT, 0.0f);
}
} // namespace ox::shooter
