// clang-format off
#include <Jolt/Jolt.h>
#include <Jolt/Physics/PhysicsSystem.h>
// clang-format on

#include <SDL3/SDL_filesystem.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <fmt/format.h>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/trigonometric.hpp>
#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>
#include <imgui.h>
#include <span>
#include <utility>

#include "Core/App.hpp"
#include "Render/Camera.hpp"
#include "Render/RenderContext.hpp"
#include "Render/RendererInstance.hpp"
#include "Scene/Components.hpp"
#include "Shooter/MapEntities.hpp"
#include "Shooter/ProceduralTexture.hpp"
#include "Shooter/ShooterGame.hpp"
#include "Utils/Log.hpp"

namespace ox::shooter {
// vertical, 110 degrees horizontal at 16:9
constexpr auto CAMERA_NEAR = 0.03f;
constexpr auto CAMERA_FAR = 700.0f;
constexpr auto SKY_RADIUS = 250.0f;
constexpr auto MAX_FRAME_TIME = 0.05f;
constexpr auto MAX_MOUSE_DELTA = 200.0f;
constexpr auto PITCH_LIMIT_DEGREES = 89.0f;

constexpr auto SCORE_LIMIT = 10;
constexpr auto SCAVENGE_AMOUNT = 30;
constexpr auto RESPAWN_DELAY = 3.0f;
constexpr auto PLAYER_NOISE_TIME = 0.8;
constexpr auto KILL_FEED_MAX = 8_sz;
constexpr auto ATTACKER_MEMORY = 2.0;
constexpr auto DAMAGE_FLASH_DECAY = 1.4f;
constexpr auto DAMAGE_FLASH_SCALE = 45.0f;
constexpr auto LOW_HEALTH_VIGNETTE = 30.0f;
constexpr auto LOW_HEALTH_VIGNETTE_STRENGTH = 0.35f;

constexpr auto SUN_INTENSITY = 14.0f;
constexpr auto SUN_ELEVATION_DEGREES = 16.0f;
constexpr auto DEATH_FADE_AMOUNT = 0.65f;
constexpr auto DEATH_FADE_RATE = 1.5f;

constexpr auto TRAUMA_DECAY = 0.9f;
constexpr auto TRAUMA_PER_SHOT = 0.12f;
constexpr auto TRAUMA_PER_DAMAGE = 0.3f;
constexpr auto TRAUMA_PER_LANDING = 0.4f;
constexpr auto TRAUMA_PER_LAUNCH = 0.15f;
constexpr auto TRAUMA_PER_BOOST = 0.08f;
constexpr auto SHAKE_FREQUENCY = 14.0f;
constexpr auto SHAKE_ANGLE_DEGREES = 1.6f;
constexpr auto SHAKE_ROLL_DEGREES = 2.2f;

constexpr auto BLOOM_INTENSITY = 0.35f;
constexpr auto BLOOM_THRESHOLD = 0.9f;
constexpr auto AO_RADIUS = 1.0f;
constexpr auto AO_QUALITY = 2;

constexpr auto SWITCH_TIME = 0.35f;
constexpr auto TRAUMA_SHOT_CAP = 0.4f;
constexpr auto MUZZLE_RIGHT = 0.17f;
constexpr auto MUZZLE_DOWN = 0.16f;
constexpr auto MUZZLE_FORWARD = 0.78f;
constexpr auto ROCKET_SPAWN_FORWARD = 0.6f;
constexpr auto ROCKET_SELF_DAMAGE_SCALE = 0.5f;
constexpr auto ROCKET_BOT_KNOCKBACK = 11.0f;
constexpr auto ROCKET_SELF_KNOCKBACK = 13.0f;
constexpr auto ROCKET_KNOCKBACK_LIFT = 0.35f;
constexpr auto SELF_KNOCKBACK_LAUNCH_SPEED = 3.0f;
constexpr auto ROCKET_SELF_TRAUMA = 0.5f;
constexpr auto CHARACTER_CENTER_HEIGHT = 0.9f;
constexpr auto STEP_DISTANCE = 2.2f;
constexpr auto STEP_MIN_SPEED = 2.0f;
constexpr auto REPEATER_KNOCKBACK = 0.5f;
constexpr auto MAW_PELLET_KNOCKBACK = 0.5f;
constexpr auto NEEDLE_KNOCKBACK = 6.0f;
constexpr auto TENDRIL_KNOCKBACK = 0.25f;
constexpr auto MORTAR_BOT_KNOCKBACK = 11.0f;
constexpr auto MORTAR_SELF_KNOCKBACK = 13.0f;
constexpr auto MORTAR_SPAWN_FORWARD = 0.6f;
constexpr auto MORTAR_BLAST_RADIUS = 3.5f;
constexpr auto NOVA_BOT_KNOCKBACK = 1.5f;
constexpr auto NOVA_SELF_KNOCKBACK = 2.0f;
constexpr auto NOVA_SPAWN_FORWARD = 1.1f;
constexpr auto NOVA_SPLASH_DAMAGE = 15.0f;
constexpr auto NOVA_SPLASH_RADIUS = 1.2f;
constexpr auto NOVA_SELF_TRAUMA = 0.05f;
constexpr auto BOT_BULLET_KNOCKBACK = 0.6f;
constexpr auto BOT_ARENA_DAMAGE_SCALE = 0.6f;

constexpr auto HELL_SUN_ELEVATION_DEGREES = 40.0f;
// the shader's yaw of 60 degrees, mirrored on z because quake's y axis points to -z in game space
constexpr auto HELL_SUN_AZIMUTH_DEGREES = -60.0f;
constexpr auto HELL_SUN_INTENSITY = 14.4f;
// the original is dark with bright red accents, so exposure stays low instead of adapting to middle grey
constexpr auto HELL_EV_BIAS = 2.4f;
constexpr auto HELL_FALL_MARGIN = 5.0f;
constexpr auto HELL_BLOOM_INTENSITY = 0.5f;
constexpr auto HELL_BLOOM_THRESHOLD = 0.7f;

constexpr auto LAN_SCOREBOARD_INTERVAL = 2.0f;
constexpr auto LAN_PUPPET_HEIGHT = 2.05f;
constexpr auto LAN_NAME_TAG_RANGE = 70.0f;
constexpr auto LAN_FIRING_FLAG_TIME = 0.15;
constexpr auto LAN_LEAVE_DELAY = 0.5;
constexpr auto LAN_LIGHTNING_HOLD = 0.12f;

// the free for all map shares one spawn list, the bot starts on the last one so it does not stand on the player
static auto opponent_start(const Arena& arena, GameMap map) -> const SpawnPoint& {
  return map == GameMap::HellsGate ? arena.bot_spawns.back() : arena.bot_spawns.front();
}

static auto to_player_name(std::string_view text) -> PlayerName {
  auto name = PlayerName{};
  const auto length = std::min(text.size(), name.size() - 1);
  std::copy_n(text.begin(), length, name.begin());
  return name;
}

static auto from_player_name(const PlayerName& name) -> std::string {
  const auto end = std::ranges::find(name, '\0');
  auto text = std::string(name.begin(), end);
  const auto first = text.find_first_not_of(' ');
  const auto last = text.find_last_not_of(' ');
  text = first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
  return text.empty() ? std::string("Player") : text;
}

// most frags, a tie goes to whoever reached the count first
static auto leading_entry(const std::vector<RosterEntry>& roster) -> const RosterEntry* {
  const RosterEntry* leader = nullptr;
  for (const auto& entry : roster) {
    if (leader == nullptr || entry.frags > leader->frags ||
        (entry.frags == leader->frags && entry.frag_time < leader->frag_time)) {
      leader = &entry;
    }
  }

  return leader;
}

// the first two spawns are the farthest apart so a duel starts with the players far from each other
static auto order_free_for_all_spawns(std::vector<SpawnPoint> spawns) -> std::vector<SpawnPoint> {
  if (spawns.size() < 3) {
    return spawns;
  }

  auto farthest = 1_sz;
  for (usize i = 2; i < spawns.size(); i++) {
    if (glm::distance(spawns[i].position, spawns[0].position) > glm::distance(spawns[farthest].position, spawns[0].position)) {
      farthest = i;
    }
  }

  std::swap(spawns[1], spawns[farthest]);
  return spawns;
}

static auto smooth_noise(f32 t, f32 seed) -> f32 {
  return std::sin(t * 1.7f + seed) * 0.5f + std::sin(t * 2.9f + seed * 1.3f) * 0.3f +
         std::sin(t * 4.1f + seed * 0.7f) * 0.2f;
}

static auto fire_sound(WeaponKind kind) -> GameSound {
  switch (kind) {
    case WeaponKind::Shotgun        : return GameSound::FireMaw;
    case WeaponKind::RocketLauncher : return GameSound::FireLauncher;
    case WeaponKind::Railgun        : return GameSound::FireNeedle;
    case WeaponKind::LightningGun   : return GameSound::FireTendril;
    case WeaponKind::GrenadeLauncher: return GameSound::FireMortar;
    case WeaponKind::PlasmaGun      : return GameSound::FireNova;
    case WeaponKind::Rifle          :
    case WeaponKind::Count          : break;
  }

  return GameSound::FireRepeater;
}

static auto arena_muzzle_point(const TransformComponent& transform) -> glm::vec3 {
  const auto right = transform.rotation * glm::vec3(1.0f, 0.0f, 0.0f);
  const auto up = transform.rotation * glm::vec3(0.0f, 1.0f, 0.0f);
  const auto forward = transform.rotation * glm::vec3(0.0f, 0.0f, -1.0f);
  return transform.position + right * MUZZLE_RIGHT - up * MUZZLE_DOWN + forward * MUZZLE_FORWARD;
}

struct BlastProfile {
  f32 damage = 0.0f;
  f32 radius = SPLASH_RADIUS;
  f32 bot_knockback = 0.0f;
  f32 self_knockback = 0.0f;
  f32 self_damage_scale = 1.0f;
  f32 self_trauma = 0.0f;
};

static auto blast_profile(WeaponKind kind) -> BlastProfile {
  switch (kind) {
    case WeaponKind::GrenadeLauncher:
      return {
        .damage = weapon_stats(kind).damage,
        .radius = MORTAR_BLAST_RADIUS,
        .bot_knockback = MORTAR_BOT_KNOCKBACK,
        .self_knockback = MORTAR_SELF_KNOCKBACK,
        .self_damage_scale = ROCKET_SELF_DAMAGE_SCALE,
        .self_trauma = ROCKET_SELF_TRAUMA,
      };
    case WeaponKind::PlasmaGun:
      return {
        .damage = NOVA_SPLASH_DAMAGE,
        .radius = NOVA_SPLASH_RADIUS,
        .bot_knockback = NOVA_BOT_KNOCKBACK,
        .self_knockback = NOVA_SELF_KNOCKBACK,
        .self_damage_scale = ROCKET_SELF_DAMAGE_SCALE,
        .self_trauma = NOVA_SELF_TRAUMA,
      };
    default:
      return {
        .damage = weapon_stats(WeaponKind::RocketLauncher).damage,
        .radius = SPLASH_RADIUS,
        .bot_knockback = ROCKET_BOT_KNOCKBACK,
        .self_knockback = ROCKET_SELF_KNOCKBACK,
        .self_damage_scale = ROCKET_SELF_DAMAGE_SCALE,
        .self_trauma = ROCKET_SELF_TRAUMA,
      };
  }
}

static auto knock_impulse(glm::vec3 center, glm::vec3 blast, f32 strength) -> glm::vec3 {
  auto direction = center - blast;
  direction = glm::dot(direction, direction) > 0.0001f ? glm::normalize(direction) : glm::vec3(0.0f, 1.0f, 0.0f);
  direction.y += ROCKET_KNOCKBACK_LIFT;
  return glm::normalize(direction) * strength;
}

static auto knock_character(flecs::entity entity, glm::vec3 center, glm::vec3 blast, f32 strength) -> glm::vec3 {
  const auto impulse = knock_impulse(center, blast, strength);
  set_character_velocity(entity, character_velocity(entity) + impulse);
  return impulse;
}

static auto parse_port(std::string_view text) -> option<u16> {
  auto value = 0_u32;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || value == 0 || value > 65535) {
    return nullopt;
  }

  return static_cast<u16>(value);
}

static auto is_splash_blocked(const Scene& scene, glm::vec3 from, glm::vec3 to) -> bool {
  const auto offset = to - from;
  const auto distance = glm::length(offset);
  return distance > 1.0e-4f && raycast_static(scene, from, offset, distance).has_value();
}

static auto advance_step(f32& travelled, bool is_grounded, f32 horizontal_speed, f32 dt) -> bool {
  if (!is_grounded || horizontal_speed <= STEP_MIN_SPEED) {
    return false;
  }

  travelled += horizontal_speed * dt;
  if (travelled < STEP_DISTANCE) {
    return false;
  }

  travelled -= STEP_DISTANCE;
  return true;
}

static auto horizontal_speed_of(flecs::entity entity) -> f32 {
  const auto velocity = character_velocity(entity);
  return glm::length(glm::vec2(velocity.x, velocity.z));
}

static auto pickup_sound(ItemKind kind) -> GameSound {
  switch (kind) {
    case ItemKind::HealthSmall:
    case ItemKind::HealthMedium: return GameSound::PickupHealth;
    case ItemKind::ArmorShard:
    case ItemKind::HeavyArmor: return GameSound::PickupArmor;
    case ItemKind::MegaHealth: return GameSound::PickupMega;
    default: return GameSound::PickupWeapon;
  }
}

auto ShooterGame::setup_environment(this ShooterGame& self, Scene& game_scene) -> void {
  const auto elevation = glm::radians(SUN_ELEVATION_DEGREES);
  // points toward the star, the renderer lights with this vector as L
  const auto sun_direction = glm::vec3(
    std::cos(SKY_STAR_AZIMUTH) * std::cos(elevation),
    std::sin(elevation),
    std::sin(SKY_STAR_AZIMUTH) * std::cos(elevation)
  );

  const auto sun = game_scene.create_entity("sun", true);
  sun.set<TransformComponent>({.rotation = glm::quatLookAt(sun_direction, glm::vec3(0.0f, 1.0f, 0.0f))});
  sun.set<LightComponent>(
    {.type = LightComponent::LightType::Directional,
     .color = glm::vec3(1.0f, 0.42f, 0.24f),
     .intensity = SUN_INTENSITY,
     .cast_shadows = true}
  );
  sun.set<AutoExposureComponent>(
    {.min_exposure = -8.0f, .max_exposure = 14.0f, .adaptation_speed = 1.5f, .ev100_bias = 1.0f}
  );

  const auto sky = game_scene.create_entity("sky", true);
  sky.set<TransformComponent>({});
  sky.set<SkyComponent>(
    {.solid_color = glm::vec4(0.012f, 0.017f, 0.03f, 1.0f), .ambient_color = glm::vec3(0.107f, 0.156f, 0.254f) * 1.1f}
  );

  self.assets.spawn_mesh(
    game_scene,
    MeshSpawnInfo{
      .name = "sky_dome",
      .model_uuid = self.assets.model(
        ShapeKey{.kind = ShapeKind::SkyDome, .size = glm::vec3(SKY_RADIUS), .tile_size = 1.0f}
      ),
      .material = MaterialKind::SkyDome,
      .position = glm::vec3(0.0f, 0.0f, 1.5f),
      .half_extents = glm::vec3(SKY_RADIUS),
      .cast_shadows = false,
    }
  );

  // the post components are read from entities that also carry a transform
  self.post = game_scene.create_entity("post_process", true);
  self.post.set<TonemappingComponent>({.tonemap_type = GPU::TonemapType::ACES});
  self.post.set<ColorGradingComponent>(
    {.temperature = 6500.0f,
     .saturation = 1.12f,
     .contrast = 1.1f,
     .lift = glm::vec3(0.008f, 0.0f, 0.006f),
     .gain = glm::vec3(1.02f, 0.97f, 0.96f)}
  );
  self.post.set<VignetteComponent>({.amount = 0.42f});
  self.post.set<FilmGrainComponent>({.amount = 0.12f, .scale = 0.6f});
  self.post.set<ScreenFadeComponent>({.color = glm::vec3(0.08f, 0.0f, 0.0f), .amount = 0.0f});

  auto& cvar = game_scene.renderer_cvar;
  cvar.cvar_tonemapper.set(static_cast<i32>(GPU::TonemapType::ACES));
  cvar.cvar_bloom_enable.set(1);
  cvar.cvar_bloom_intensity.set(BLOOM_INTENSITY);
  cvar.cvar_bloom_threshold.set(BLOOM_THRESHOLD);
  cvar.cvar_vbgtao_enable.set(1);
  cvar.cvar_vbgtao_quality_level.set(AO_QUALITY);
  cvar.cvar_vbgtao_radius.set(AO_RADIUS);
  cvar.cvar_contact_shadows_enabled.set(1);
  cvar.cvar_fxaa_enable.set(1);

  if (App::get_rendercontext().use_ray_tracing_pipeline()) {
    const auto probes = game_scene.create_entity("probe_volume", true);
    probes.set<TransformComponent>({.position = glm::vec3(0.0f, 5.0f, 1.5f)});
    probes.set<ProbeVolumeComponent>(
      {.probe_counts = glm::uvec3(24, 7, 16),
       .probe_range = glm::vec3(58.0f, 14.0f, 38.0f),
       .cascade_count = 1,
       .follow_camera = false}
    );
  } else {
    OX_LOG_INFO("Ray tracing pipelines are unavailable, skipping the DDGI probe volume");
  }
}

auto ShooterGame::setup_hell_environment(this ShooterGame& self, Scene& game_scene, const ImportedMap& map) -> void {
  const auto elevation = glm::radians(HELL_SUN_ELEVATION_DEGREES);
  const auto azimuth = glm::radians(HELL_SUN_AZIMUTH_DEGREES);
  // points toward the sun, like Solar Crypt's
  const auto sun_direction = glm::vec3(
    std::cos(azimuth) * std::cos(elevation),
    std::sin(elevation),
    std::sin(azimuth) * std::cos(elevation)
  );

  const auto sun = game_scene.create_entity("sun", true);
  sun.set<TransformComponent>({.rotation = glm::quatLookAt(sun_direction, glm::vec3(0.0f, 1.0f, 0.0f))});
  sun.set<LightComponent>(
    {.type = LightComponent::LightType::Directional,
     .color = glm::vec3(1.0f, 0.74f, 0.38f),
     .intensity = HELL_SUN_INTENSITY,
     .cast_shadows = true}
  );
  sun.set<AutoExposureComponent>(
    {.min_exposure = -8.0f,
     .max_exposure = 14.0f,
     .adaptation_speed = 1.5f,
     .ev100_bias = HELL_EV_BIAS}
  );

  // TODO: the sky dome has no crimson variant yet (generate_sky_texture), a plain red sky stands in for it
  const auto sky = game_scene.create_entity("sky", true);
  sky.set<TransformComponent>({});
  sky.set<SkyComponent>(
    {.solid_color = glm::vec4(0.143f, 0.02f, 0.016f, 1.0f),
     .ambient_color = glm::vec3(0.43f, 0.144f, 0.12f)}
  );

  // the post components are read from entities that also carry a transform
  self.post = game_scene.create_entity("post_process", true);
  self.post.set<TonemappingComponent>({.tonemap_type = GPU::TonemapType::ACES});
  self.post.set<ColorGradingComponent>(
    {.temperature = 8200.0f,
     .saturation = 1.1f,
     .contrast = 1.22f,
     .lift = glm::vec3(0.012f, 0.0f, 0.002f),
     .gain = glm::vec3(1.1f, 0.92f, 0.88f)}
  );
  self.post.set<VignetteComponent>({.amount = 0.55f});
  self.post.set<FilmGrainComponent>({.amount = 0.12f, .scale = 0.6f});
  self.post.set<ScreenFadeComponent>({.color = glm::vec3(0.08f, 0.0f, 0.0f), .amount = 0.0f});

  auto& cvar = game_scene.renderer_cvar;
  cvar.cvar_tonemapper.set(static_cast<i32>(GPU::TonemapType::ACES));
  cvar.cvar_bloom_enable.set(1);
  cvar.cvar_bloom_intensity.set(HELL_BLOOM_INTENSITY);
  cvar.cvar_bloom_threshold.set(HELL_BLOOM_THRESHOLD);
  cvar.cvar_vbgtao_enable.set(1);
  cvar.cvar_vbgtao_quality_level.set(AO_QUALITY);
  cvar.cvar_vbgtao_radius.set(AO_RADIUS);
  cvar.cvar_contact_shadows_enabled.set(1);
  cvar.cvar_fxaa_enable.set(1);

  if (App::get_rendercontext().use_ray_tracing_pipeline()) {
    const auto size = glm::clamp(map.bounds_max - map.bounds_min, glm::vec3(8.0f), glm::vec3(120.0f));
    const auto center = (map.bounds_min + map.bounds_max) * 0.5f;
    const auto probes = game_scene.create_entity("probe_volume", true);
    probes.set<TransformComponent>({.position = center});
    probes.set<ProbeVolumeComponent>(
      {.probe_counts = glm::uvec3(32, 10, 32), .probe_range = size, .cascade_count = 1, .follow_camera = false}
    );
  } else {
    OX_LOG_INFO("Ray tracing pipelines are unavailable, skipping the DDGI probe volume");
  }
}

auto ShooterGame::add_trauma(this ShooterGame& self, f32 amount) -> void {
  self.trauma = std::min(self.trauma + amount, 1.0f);
}

auto ShooterGame::init(this ShooterGame& self) -> std::expected<void, std::string> {
  ZoneScoped;

  if (const auto result = self.assets.init(); !result) {
    return std::unexpected(fmt::format("Couldn't build the procedural assets: {}", result.error()));
  }

  if (ImGui::GetIO().Fonts->Fonts.Size == 0) {
    App::mod<ImGuiRenderer>().load_default_font();
  }

  const auto* base_path = SDL_GetBasePath();
  self.base_directory = base_path != nullptr ? base_path : "";
  self.menu.load(self.base_directory + "lan_settings.txt");
  self.menu.local_addresses = local_ipv4_addresses();
  self.menu.is_hells_gate_available = self.is_map_available(GameMap::HellsGate);
  self.menu.is_open = true;

  const auto& args = App::get()->get_command_line_args();
  if (const auto index = args.get_index("--map"); index.has_value()) {
    const auto value = args.get(*index + 1);
    if (value.has_value() && value->arg_str == "hellsgate") {
      self.menu.map = GameMap::HellsGate;
    } else if (value.has_value() && value->arg_str == "solarcrypt") {
      self.menu.map = GameMap::SolarCrypt;
    }
  }

  if (self.menu.map == GameMap::HellsGate && !self.menu.is_hells_gate_available) {
    OX_LOG_WARN("Hell's Gate was requested but {} is missing, starting Solar Crypt", hell_map_file(self.base_directory).string());
    self.menu.map = GameMap::SolarCrypt;
  }

  auto built = self.build_scene(self.menu.map);
  if (!built && self.menu.map != GameMap::SolarCrypt) {
    OX_LOG_ERROR("Couldn't build {}: {}, starting Solar Crypt", game_map_name(self.menu.map), built.error());
    self.menu.map = GameMap::SolarCrypt;
    built = self.build_scene(GameMap::SolarCrypt);
  }

  if (!built) {
    return std::unexpected(built.error());
  }

  self.hit_audio.init();
  self.settings.load(self.base_directory + "settings.cfg");
  self.menu.settings = &self.settings;
  self.apply_settings();

  self.set_capture(App::mod<Input>(), false);
  self.parse_command_line();
  return {};
}

auto ShooterGame::is_map_available(this const ShooterGame& self, GameMap map) -> bool {
  return map == GameMap::SolarCrypt || std::filesystem::exists(hell_map_file(self.base_directory));
}

auto ShooterGame::load_hell_map(this ShooterGame& self) -> std::expected<void, std::string> {
  ZoneScoped;

  if (self.hell_map.has_value()) {
    return {};
  }

  const auto path = hell_map_file(self.base_directory);
  if (!std::filesystem::exists(path)) {
    return std::unexpected(fmt::format("Missing map: {}", game_map_name(GameMap::HellsGate)));
  }

  auto loaded = load_q3_map(path);
  if (!loaded) {
    return std::unexpected(fmt::format("Couldn't load Hell's Gate: {}", loaded.error()));
  }

  self.hell_map = std::move(*loaded);
  self.hell_models = cook_hell_models(self.assets, *self.hell_map);
  OX_LOG_INFO(
    "Hell's Gate loaded: {} mesh chunks, {} hulls, {} spawns, {} items, {} jump pads, {} lights",
    self.hell_map->meshes.size(),
    self.hell_map->hulls.size(),
    self.hell_map->spawns.size(),
    self.hell_map->items.size(),
    self.hell_map->jump_pads.size(),
    self.hell_map->lights.size()
  );
  return {};
}

auto ShooterGame::build_scene(this ShooterGame& self, GameMap map) -> std::expected<void, std::string> {
  ZoneScoped;

  const auto is_hell = map == GameMap::HellsGate;
  if (is_hell) {
    if (const auto loaded = self.load_hell_map(); !loaded) {
      return loaded;
    }
  }

  // nothing of the old world may still be in flight on the gpu when its scene goes
  if (self.scene != nullptr) {
    App::get_rendercontext().wait();
  }

  self.menu.release();
  self.hud.release();
  self.scene.reset();
  self.viewmodel = Viewmodel{};
  self.impacts = ImpactPool{};
  self.rockets = RocketPool{};
  self.beams = BeamPool{};
  self.roster.clear();
  self.ffa_spawns.clear();
  self.sparks = SparkPool{};
  self.muzzle_puff = MuzzlePuff{};
  self.player_light = MuzzleLight{};
  self.player = PlayerController{};
  self.bot = Bot{};
  self.post = flecs::entity{};
  self.camera = flecs::entity{};

  self.scene = std::make_unique<Scene>(is_hell ? "HellsGate" : "SolarCrypt");
  auto& game_scene = *self.scene;

  if (is_hell) {
    self.setup_hell_environment(game_scene, *self.hell_map);
    self.arena = make_hell_arena(*self.hell_map);
    spawn_hell_meshes(game_scene, self.assets, *self.hell_map, self.hell_models);
    self.hurt_volumes = self.hell_map->hurt_volumes;
    self.fall_limit = self.hell_map->bounds_min.y - HELL_FALL_MARGIN;
  } else {
    self.setup_environment(game_scene);
    self.arena = build_arena(game_scene, self.assets);
    self.hurt_volumes.clear();
    self.fall_limit = -1000.0f;
  }

  self.camera = game_scene.create_entity("camera", true);
  self.camera.set<TransformComponent>(
    {.position = self.arena.player_spawns.front().position + glm::vec3(0.0f, 1.62f, 0.0f),
     .rotation = view_rotation(self.arena.player_spawns.front().yaw, 0.0f)}
  );
  self.camera.set<CameraComponent>({.fov = self.camera_fov(), .far_clip = CAMERA_FAR, .near_clip = CAMERA_NEAR});

  const auto& player_start = self.arena.player_spawns.front();
  const auto& bot_start = opponent_start(self.arena, map);
  self.player.spawn(game_scene, player_start.position, player_start.yaw);
  self.bot.spawn(game_scene, self.assets, bot_start.position, bot_start.yaw);
  grant_protection(self.player_health, self.clock);
  grant_protection(self.bot.health, self.clock);
  self.viewmodel.build(game_scene, self.assets);
  self.player_light.build(game_scene, "player_muzzle_light");
  self.impacts.build(game_scene, self.assets);
  self.rockets.build(game_scene, self.assets);
  self.beams.build(game_scene, self.assets);
  self.sparks.build(game_scene, self.assets);
  self.muzzle_puff.build(game_scene, self.assets);
  if (self.player_champion != ChampionKind::Acolyte) {
    self.viewmodel.set_champion(game_scene, self.assets, self.player_champion);
  }

  game_scene.runtime_start();
  if (auto* physics = game_scene.get_physics_system()) {
    physics->SetGravity(JPH::Vec3(0.0f, -ARENA_GRAVITY, 0.0f));
  }

  if (is_hell) {
    // the body has to exist before the items are snapped to the floor and the nav graph is linked
    if (!add_hell_collision(game_scene, *self.hell_map)) {
      return std::unexpected(std::string("Hell's Gate has no usable collision"));
    }

    spawn_hell_entities(game_scene, self.assets, *self.hell_map, self.arena);
  }

  link_nav_points(self.arena, game_scene);
  self.ffa_spawns = order_free_for_all_spawns(self.arena.player_spawns);
  self.loaded_map = map;
  return {};
}

auto ShooterGame::ensure_map(this ShooterGame& self, GameMap map) -> bool {
  if (self.scene != nullptr && self.loaded_map == map) {
    return true;
  }

  const auto previous = self.loaded_map;
  const auto result = self.build_scene(map);
  if (result) {
    self.reset_world(self.arena.player_spawns.front(), opponent_start(self.arena, self.loaded_map));
    return true;
  }

  OX_LOG_ERROR("Couldn't build {}: {}", game_map_name(map), result.error());
  self.menu_error = result.error();
  self.menu.map = previous;
  self.menu.screen = MenuScreen::Error;
  self.menu.is_open = true;

  // the failed build may have torn the old world down already
  std::ignore = self.build_scene(previous);
  self.reset_world(self.arena.player_spawns.front(), opponent_start(self.arena, self.loaded_map));
  return false;
}

auto ShooterGame::parse_command_line(this ShooterGame& self) -> void {
  const auto& args = App::get()->get_command_line_args();
  const auto value_after = [&args](std::string_view flag) -> option<std::string> {
    const auto index = args.get_index(flag);
    if (!index.has_value()) {
      return nullopt;
    }

    const auto next = args.get(*index + 1);
    if (!next.has_value() || next->arg_str.starts_with("--")) {
      return std::string();
    }

    return next->arg_str;
  };

  if (const auto name = value_after("--name"); name.has_value() && !name->empty()) {
    self.menu.name = to_player_name(*name);
  }

  if (args.get_index("--ffa").has_value()) {
    self.menu.game_type = GameType::FreeForAll;
  }

  if (args.get_index("--settings").has_value()) {
    self.menu.settings_return = self.menu.screen;
    self.menu.screen = MenuScreen::Settings;
  }

  if (args.get_index("--bot").has_value() && self.ensure_map(self.menu.map)) {
    self.clear_roster();
    self.begin_match(GameMode::VersusBot, self.arena.player_spawns.front(), opponent_start(self.arena, self.loaded_map));
    // dev: every weapon in hand from the start, for testing the heat sinks
    if (args.get_index("--all-weapons").has_value()) {
      for (usize i = 1; i < WEAPON_COUNT; i++) {
        const auto kind = static_cast<WeaponKind>(i);
        self.arsenal.grant(kind, weapon_stats(kind).max_ammo);
      }

      self.arsenal.select(WeaponKind::LightningGun);
    }

    return;
  }

  if (const auto host = value_after("--host"); host.has_value()) {
    const auto port = parse_port(*host);
    self.menu.screen = MenuScreen::Hosting;
    self.start_host(port.value_or(self.menu.port > 0 ? static_cast<u16>(self.menu.port) : LAN_DEFAULT_PORT));
    return;
  }

  if (const auto join = value_after("--join"); join.has_value()) {
    self.menu.screen = MenuScreen::Connecting;
    self.start_join(*join, self.menu.port > 0 ? static_cast<u16>(self.menu.port) : LAN_DEFAULT_PORT);
  }
}

auto ShooterGame::deinit(this ShooterGame& self) -> std::expected<void, std::string> {
  ZoneScoped;

  self.lan.shutdown();
  self.hit_audio.shutdown();
  self.menu.release();
  self.hud.release();

  if (App::has_mod<Input>() && App::has_window()) {
    App::mod<Input>().set_relative_mouse_mode_window(App::get_window(), false);
  }

  self.scene.reset();
  self.assets.shutdown();
  return {};
}

auto ShooterGame::update(this ShooterGame& self, const Timestep& timestep) -> void {
  ZoneScoped;

  auto& input = App::mod<Input>();
  const auto dt = std::min(static_cast<f32>(timestep.get_seconds()), MAX_FRAME_TIME);

  if (self.is_lan()) {
    self.lan.tick(timestep);
    self.process_roster_changes();
    self.process_lan();
    self.check_lan_link();
  }

  if (self.leave_deadline > 0.0 && timestep.get_elapsed_seconds() >= self.leave_deadline) {
    self.leave_deadline = 0.0;
    self.enter_menu(self.leave_error);
  }

  const auto menu_action = self.scene != nullptr ? self.menu.update(*self.scene, input, self.make_menu_view())
                                                  : MenuAction::None;
  self.handle_menu_action(menu_action);
  self.player.sensitivity_multiplier = self.settings.sensitivity;

  const auto is_escape_free = !self.menu.has_consumed_escape() && !self.menu.is_settings_open();
  if (self.is_match_running && is_escape_free && input.get_key_pressed(ScanCode::Escape)) {
    self.menu.screen = MenuScreen::Pause;
    self.menu.is_open = !self.menu.is_open;
  }

  const auto wants_capture = self.is_match_running && !self.menu.is_open;
  if (wants_capture != self.is_mouse_captured) {
    self.set_capture(input, wants_capture);
    self.is_fire_blocked = wants_capture;
  }

  if (!self.is_match_running) {
    if (self.is_lan()) {
      self.update_lan_hud();
    }

    self.tick_menu_world(timestep, dt);
  } else if (self.mode != GameMode::VersusBot || !self.menu.is_open) {
    self.tick(timestep, dt, input, wants_capture && !self.menu.is_capturing_key());
  } else {
    self.tick_paused_world(timestep);
  }

  self.render();
}

auto ShooterGame::tick_menu_world(this ShooterGame& self, const Timestep& timestep, f32 dt) -> void {
  if (!self.bot.is_visible) {
    set_character_velocity(self.bot.entity, glm::vec3(0.0f));
  }

  self.scene->runtime_update(timestep);
  self.place_camera();
  self.place_viewmodel(dt);
}

auto ShooterGame::is_lan(this const ShooterGame& self) -> bool {
  return self.mode == GameMode::LanHost || self.mode == GameMode::LanClient;
}

auto ShooterGame::is_host(this const ShooterGame& self) -> bool { return self.mode == GameMode::LanHost; }

auto ShooterGame::opponent_name(this const ShooterGame& self) -> std::string_view {
  if (!self.is_lan()) {
    return "BOT";
  }

  for (const auto& entry : self.roster) {
    if (entry.slot != self.local_slot) {
      return entry.name;
    }
  }

  return "OPPONENT";
}

auto ShooterGame::set_capture(this ShooterGame& self, Input& input, bool is_captured) -> void {
  input.set_relative_mouse_mode_window(App::get_window(), is_captured);
  self.is_mouse_captured = is_captured;
}

auto ShooterGame::tick(this ShooterGame& self, const Timestep& timestep, f32 dt, Input& input, bool is_input_enabled)
  -> void {
  ZoneScoped;

  self.clock += dt;

  const auto is_playing = self.phase == MatchPhase::Playing;
  const auto is_alive = is_playing && !self.is_player_dead;
  const auto can_act = is_alive && is_input_enabled;
  const auto is_trigger_down = is_input_enabled && input.get_mouse_held(MouseCode::Left);
  self.is_scoreboard_held = is_input_enabled && input.get_key_held(self.key(KeyAction::Scoreboard));
  if (!is_trigger_down) {
    self.is_fire_blocked = false;
  }

  const auto is_trigger_held = can_act && is_trigger_down && !self.is_fire_blocked;
  const auto previous_weapon = self.arsenal.current;

  if (can_act) {
    const auto weapon_keys = std::array{
      self.key(KeyAction::Weapon1),
      self.key(KeyAction::Weapon2),
      self.key(KeyAction::Weapon3),
      self.key(KeyAction::Weapon4),
      self.key(KeyAction::Weapon5),
      self.key(KeyAction::Weapon6),
      self.key(KeyAction::Weapon7),
    };
    for (usize i = 0; i < weapon_keys.size(); i++) {
      if (input.get_key_pressed(weapon_keys[i])) {
        self.arsenal.select(static_cast<WeaponKind>(i));
      }
    }

    if (input.get_key_pressed(self.key(KeyAction::CycleChampion))) {
      self.player_champion = static_cast<ChampionKind>((static_cast<usize>(self.player_champion) + 1) % CHAMPION_COUNT);
      self.viewmodel.set_champion(*self.scene, self.assets, self.player_champion);
      self.pickup_text = champion_name(self.player_champion);
      self.pickup_time = self.clock;
    }

    // wheel down is the classic bhop jump bind, so only wheel up cycles weapons
    const auto scroll = input.get_mouse_scroll_offset_y();
    if (scroll > 0.0f) {
      self.arsenal.cycle(1);
    }

    const auto look = glm::clamp(
      input.get_mouse_position_rel(),
      glm::vec2(-MAX_MOUSE_DELTA),
      glm::vec2(MAX_MOUSE_DELTA)
    );
    self.player.turn(look);

    auto player_input = PlayerInput{};
    const auto axis = [&input, &self](KeyAction positive, KeyAction negative) -> f32 {
      return (input.get_key_held(self.key(positive)) ? 1.0f : 0.0f) -
             (input.get_key_held(self.key(negative)) ? 1.0f : 0.0f);
    };
    player_input.move = glm::vec2(
      axis(KeyAction::MoveRight, KeyAction::MoveLeft),
      axis(KeyAction::MoveForward, KeyAction::MoveBack)
    );
    player_input.is_jump_held = input.get_key_held(self.key(KeyAction::Jump));
    player_input.is_jump_tapped = scroll < 0.0f;
    self.player.move(*self.scene, player_input, dt);
  } else {
    self.player.hold_still(*self.scene, dt);
  }

  self.trauma = std::max(self.trauma - TRAUMA_DECAY * dt, 0.0f);
  self.shake_time += dt;
  if (self.player.landing_impact > 0.0f) {
    self.add_trauma(self.player.landing_impact * TRAUMA_PER_LANDING);
    self.hit_audio.play(GameSound::Land, glm::mix(0.4f, 1.0f, self.player.landing_impact));
  }

  if (self.player.has_jumped) {
    self.hit_audio.play(GameSound::Jump);
  }

  if (can_act && advance_step(
                   self.player_step_distance,
                   self.player.is_grounded,
                   horizontal_speed_of(self.player.entity),
                   dt
                 )) {
    self.hit_audio.play(GameSound::Footstep, 0.35f, self.rng.range(0.92f, 1.08f));
  }

  const auto is_rifle_current = self.arsenal.current == WeaponKind::Rifle;
  const auto is_reload_key = can_act && input.get_key_pressed(self.key(KeyAction::Reload));
  const auto is_mortar_current = self.arsenal.current == WeaponKind::GrenadeLauncher;
  const auto reload_result = is_reload_key ? self.weapon_system.request_reload(
                                               self.arsenal.current,
                                               self.arsenal.current_ammo()
                                             )
                                           : ReloadResult::Ignored;
  if (reload_result == ReloadResult::Vent) {
    self.hit_audio.play(GameSound::RocketFlight, 0.45f, 0.55f);
  }

  if (reload_result == ReloadResult::Reload && is_mortar_current) {
    self.hit_audio.play(GameSound::WeaponSwitch, 0.8f, 0.6f);
  }

  const auto is_drum_empty = is_mortar_current && self.weapon_system.drum.rounds <= 0 &&
                             !self.weapon_system.drum.is_reloading();
  if (is_trigger_held && is_drum_empty && self.arsenal.switch_remaining <= 0.0f) {
    const auto is_reload_started = self.weapon_system.request_reload(
                                     WeaponKind::GrenadeLauncher,
                                     self.arsenal.current_ammo()
                                   ) == ReloadResult::Reload;
    if (is_reload_started) {
      self.hit_audio.play(GameSound::WeaponSwitch, 0.8f, 0.6f);
    } else if (self.arsenal.current_ammo() <= 0) {
      self.arsenal.select(WeaponKind::Rifle);
    }
  }

  const auto is_fired = self.weapon.update(
    dt,
    WeaponInput{
      .is_trigger_held = is_trigger_held && is_rifle_current,
      .is_reload_pressed = is_rifle_current && reload_result == ReloadResult::Reload,
      .is_airborne = !self.player.is_grounded,
    }
  );
  const auto can_fire_arena = self.weapon_system.can_fire(self.arsenal.current);
  const auto is_pool_fed = weapon_class(self.arsenal.current) == WeaponClass::HeatSink;
  const auto is_arena_fired = self.arsenal.update(
    dt, is_trigger_held && !is_rifle_current && can_fire_arena, is_pool_fed
  );
  if (is_arena_fired && self.weapon_system.on_fired(self.arsenal.current)) {
    self.hit_audio.play(GameSound::RocketFlight, 0.7f, 0.4f);
    self.pickup_text = "OVERHEATED";
    self.pickup_time = self.clock;
  }

  self.weapon_system.update(dt, self.arsenal.current);
  self.weapon_system.update_drum(dt, self.arsenal);

  const auto is_out_of_ammo = is_rifle_current ? self.weapon.ammo <= 0 && self.weapon.reserve <= 0
                              : is_mortar_current
                                ? self.arsenal.current_ammo() <= 0 && self.weapon_system.drum.rounds <= 0
                                : self.arsenal.current_ammo() <= 0;
  if (is_trigger_held && !self.is_trigger_previously_held && is_out_of_ammo) {
    self.hit_audio.play(GameSound::EmptyClick);
  }

  self.is_trigger_previously_held = is_trigger_held;

  auto bot_shot = option<BotShot>(nullopt);
  if (self.is_lan()) {
    for (auto& entry : self.roster) {
      if (entry.remote == nullptr) {
        continue;
      }

      auto& puppet = entry.remote->puppet;
      puppet.update_remote(*self.scene, self.clock, dt);

      const auto puppet_velocity = puppet.velocity();
      if (!puppet.health.is_dead && puppet.is_visible &&
          advance_step(
            puppet.step_distance,
            puppet.is_grounded(),
            glm::length(glm::vec2(puppet_velocity.x, puppet_velocity.z)),
            dt
          )) {
        self.hit_audio.play_at(GameSound::Footstep, puppet.foot_position(), 0.8f);
      }
    }
  } else if (is_playing) {
    bot_shot = self.bot.update(
      *self.scene,
      self.arena,
      BotTarget{
        .entity = self.player.entity,
        .position = character_position(self.player.entity),
        .velocity = character_velocity(self.player.entity),
        .is_alive = !self.is_player_dead,
        .is_noisy = self.clock - self.last_player_shot_time < PLAYER_NOISE_TIME,
      },
      self.rng,
      self.clock,
      dt
    );
  } else {
    drive_character(self.bot.entity, glm::vec2(0.0f), 30.0f, dt);
  }

  const auto bot_velocity = self.bot.velocity();
  if (!self.is_lan() && is_playing && !self.bot.health.is_dead && self.bot.is_visible &&
      advance_step(
        self.bot_step_distance,
        self.bot.is_grounded(),
        glm::length(glm::vec2(bot_velocity.x, bot_velocity.z)),
        dt
      )) {
    self.hit_audio.play_at(GameSound::Footstep, self.bot.foot_position(), 0.8f);
  }

  // the remote puppet is not a map actor, the host decides for it
  const auto map_actors = std::array{
    MapActor{
      .entity = self.player.entity,
      .health = &self.player_health,
      .arsenal = &self.arsenal,
      .is_alive = is_alive,
    },
    MapActor{
      .entity = self.bot.entity,
      .health = &self.bot.health,
      .arsenal = &self.bot.arsenal,
      .is_alive = !self.bot.health.is_dead,
    },
  };
  const auto authority = self.mode == GameMode::LanHost     ? ItemAuthority::Host
                         : self.mode == GameMode::LanClient ? ItemAuthority::Client
                                                            : ItemAuthority::Local;
  const auto map_events = update_map_entities(
    *self.scene,
    std::span<const MapActor>(map_actors).first(self.is_lan() ? 1 : 2),
    dt,
    authority
  );

  for (const auto spawner : map_events.item_requests) {
    self.lan.send_message(LanMessage::ItemRequest, ItemRequestMsg{.source = self.local_slot, .spawner = spawner}, true);
  }

  for (const auto spawner : map_events.respawned_spawners) {
    if (authority == ItemAuthority::Host) {
      self.lan.send_message(LanMessage::ItemRespawned, ItemRespawnedMsg{.spawner = spawner}, true);
    }
  }

  for (const auto& pickup : map_events.pickups) {
    if (authority == ItemAuthority::Host) {
      self.lan.send_message(
        LanMessage::ItemTaken,
        ItemTakenMsg{.spawner = pickup.spawner, .taker = self.local_slot},
        true
      );
    }

    if (pickup.actor == self.player.entity) {
      self.pickup_text = item_name(pickup.kind);
      self.pickup_time = self.clock;
      self.hit_audio.play(pickup_sound(pickup.kind));
    } else {
      self.hit_audio.play_at(pickup_sound(pickup.kind), self.bot.foot_position(), 0.8f);
    }
  }

  for (const auto launched : map_events.launched) {
    if (launched == self.player.entity) {
      self.player.notify_launched();
      self.add_trauma(TRAUMA_PER_LAUNCH);
      self.hit_audio.play(GameSound::JumpPad);
    } else {
      self.hit_audio.play_at(GameSound::JumpPad, self.bot.foot_position());
    }
  }

  for (const auto boosted : map_events.boosted) {
    if (boosted == self.player.entity) {
      self.add_trauma(TRAUMA_PER_BOOST);
      self.hit_audio.play(GameSound::SpeedPad);
    } else {
      self.hit_audio.play_at(GameSound::SpeedPad, self.bot.foot_position());
    }
  }

  for (const auto kind : map_events.respawned) {
    if (kind == ItemKind::MegaHealth || kind == ItemKind::HeavyArmor) {
      self.hit_audio.play(GameSound::PowerupSpawn, 0.8f);
    }
  }

  if (self.arsenal.current != previous_weapon) {
    self.hit_audio.play(GameSound::WeaponSwitch);
    self.weapon_system.cancel_drum_reload();
  }

  self.scene->runtime_update(timestep);
  self.check_hazards();

  self.place_camera();
  if (const auto* listener = self.camera.try_get<CameraComponent>()) {
    self.hit_audio.set_listener(listener->position, listener->forward);
  }

  if (is_fired) {
    self.shot_count++;
    self.last_fire_time = self.clock;
    end_protection(self.player_health);
    self.hit_audio.play(GameSound::FireRepeater, 1.0f, self.rng.range(0.96f, 1.04f));
    self.add_trauma(TRAUMA_PER_SHOT);
    self.player_light.trigger();
    self.resolve_player_shot();
  }

  if (is_arena_fired) {
    self.shot_count++;
    self.last_fire_time = self.clock;
    self.last_player_shot_time = self.clock;
    end_protection(self.player_health);
    self.add_trauma(std::min(TRAUMA_PER_SHOT * weapon_stats(self.arsenal.current).kick, TRAUMA_SHOT_CAP));
    self.player_light.trigger();
    self.resolve_arena_shot();
  }

  const auto is_lightning_beam = can_act && is_trigger_held && self.arsenal.current == WeaponKind::LightningGun &&
                                 self.arsenal.current_ammo() > 0 && self.arsenal.switch_remaining <= 0.0f;
  const auto* beam_camera = self.camera.try_get<CameraComponent>();
  const auto* beam_transform = self.camera.try_get<TransformComponent>();
  if (is_lightning_beam && beam_camera != nullptr && beam_transform != nullptr) {
    const auto range = weapon_stats(WeaponKind::LightningGun).range;
    const auto hit = raycast(
      *self.scene,
      beam_camera->position,
      beam_camera->forward,
      range,
      character_body(self.player.entity)
    );
    const auto end = hit.has_value() ? hit->point : beam_camera->position + beam_camera->forward * range;
    self.beams.set_lightning(true, arena_muzzle_point(*beam_transform), end);
  } else {
    self.beams.set_lightning(false, glm::vec3(0.0f), glm::vec3(0.0f));
  }

  for (const auto& explosion : self.rockets.update(*self.scene, dt)) {
    self.apply_explosion(explosion);
  }

  for (const auto bounce : self.rockets.bounces) {
    self.hit_audio.play_at(GameSound::GrenadeBounce, bounce, 0.8f, self.rng.range(0.9f, 1.1f));
  }

  for (auto& entry : self.roster) {
    if (entry.remote == nullptr || !entry.remote->is_beams_built) {
      continue;
    }

    auto& remote = *entry.remote;
    remote.lightning_remaining = std::max(remote.lightning_remaining - dt, 0.0f);
    remote.beams.set_lightning(
      remote.lightning_remaining > 0.0f,
      rifle_muzzle_world(remote.puppet.active_rig().rifle),
      remote.lightning_end
    );
    remote.beams.update(dt);
  }

  self.beams.update(dt);
  self.sparks.update(dt);

  if (bot_shot.has_value()) {
    self.hit_audio.play_at(fire_sound(bot_shot->kind), bot_shot->origin, 0.9f);
    self.resolve_bot_shot(*bot_shot);
  }

  self.place_viewmodel(dt);
  self.update_hud_effects(dt);

  if (is_playing && !self.is_player_dead) {
    update_regen(self.player_health, dt, self.clock);
  }

  if (is_playing && self.is_player_dead) {
    self.player_respawn_remaining -= dt;
    if (self.player_respawn_remaining <= 0.0f) {
      const auto spawn_point = self.is_lan() ? self.choose_lan_spawn()
                                             : choose_spawn(
                                                 *self.scene,
                                                 self.arena.player_spawns,
                                                 self.bot.eye_position(),
                                                 !self.bot.health.is_dead,
                                                 self.rng
                                               );
      self.respawn_player(spawn_point);
      self.send_respawned(spawn_point);
    }
  }

  if (self.phase == MatchPhase::RoundOver && is_input_enabled && input.get_key_pressed(ScanCode::Return)) {
    if (!self.is_lan()) {
      self.reset_match();
    } else if (self.is_host()) {
      // the clients reset themselves when the message arrives
      self.lan.send_message(LanMessage::Rematch, RematchMsg{}, true);
      self.reset_lan_round();
    }
  }

  if (self.is_lan()) {
    self.update_lan_hud();
    self.send_state(dt);
    if (self.is_host()) {
      self.check_match_end();
      self.scoreboard_timer += dt;
      if (self.scoreboard_timer >= LAN_SCOREBOARD_INTERVAL) {
        self.scoreboard_timer = 0.0f;
        self.send_scoreboard();
      }
    }
  }
}

auto ShooterGame::place_camera(this ShooterGame& self) -> void {
  if (self.is_player_dead) {
    return;
  }

  const auto limit = glm::radians(PITCH_LIMIT_DEGREES);
  const auto shake = self.trauma * self.trauma;
  const auto noise_time = self.shake_time * SHAKE_FREQUENCY;
  const auto shake_angle = glm::radians(SHAKE_ANGLE_DEGREES) * shake;
  const auto yaw = self.player.yaw + self.weapon.recoil_offset.y + shake_angle * smooth_noise(noise_time, 1.0f);
  const auto pitch = glm::clamp(
    self.player.pitch + self.weapon.recoil_offset.x + shake_angle * smooth_noise(noise_time, 2.7f),
    -limit,
    limit
  );
  const auto bob = self.player.bob_offset();
  const auto position = self.player.eye_position() + yaw_right(yaw) * bob.x +
                        glm::vec3(0.0f, bob.y - self.player.landing_dip, 0.0f);
  set_transform(self.camera, position, view_rotation(yaw, pitch));

  auto* component = self.camera.try_get_mut<CameraComponent>();
  const auto* transform = self.camera.try_get<TransformComponent>();
  if (component == nullptr || transform == nullptr) {
    return;
  }

  component->fov = self.camera_fov();
  component->tilt = glm::radians(SHAKE_ROLL_DEGREES) * shake * smooth_noise(noise_time, 4.3f);

  auto viewport = glm::vec2(0.0f);
  if (const auto* instance = self.scene->get_renderer_instance()) {
    viewport = glm::vec2(instance->get_viewport_size());
  }

  if (viewport.x < 1.0f || viewport.y < 1.0f) {
    viewport = glm::vec2(App::get_window().get_real_size());
  }

  Camera::update(*component, *transform, viewport);
}

auto ShooterGame::place_viewmodel(this ShooterGame& self, f32 dt) -> void {
  const auto* component = self.camera.try_get<CameraComponent>();
  const auto* transform = self.camera.try_get<TransformComponent>();
  if (component == nullptr || transform == nullptr) {
    return;
  }

  const auto is_rifle_current = self.arsenal.current == WeaponKind::Rifle;
  const auto is_mortar_current = self.arsenal.current == WeaponKind::GrenadeLauncher;
  self.viewmodel.place(
    ViewmodelPose{
      .camera_position = transform->position,
      .camera_rotation = transform->rotation,
      .bob = self.player.bob_offset(),
      .kick_back = is_rifle_current ? self.weapon.kick_back : self.arsenal.kick_back,
      .reload_progress = is_mortar_current ? self.weapon_system.drum.reload_progress()
                                           : self.weapon.reload_progress(),
      .time = static_cast<f32>(self.clock),
      .kind = self.arsenal.current,
      .switch_blend = self.arsenal.switch_remaining / SWITCH_TIME,
      .is_reloading = is_rifle_current ? self.weapon.state == WeaponState::Reloading
                                       : is_mortar_current && self.weapon_system.drum.is_reloading(),
      .is_flash_visible = is_rifle_current && self.weapon.flash_remaining > 0.0f,
      .is_visible = !self.is_player_dead,
      .dt = dt,
      .velocity = character_velocity(self.player.entity),
      .shot_count = self.shot_count,
      .reload_duration = is_mortar_current ? DRUM_RELOAD_TIME : RIFLE_RELOAD_TIME,
      .is_grounded = self.player.is_grounded,
      .vent_progress = self.weapon_system.sink(self.arsenal.current).vent_progress(),
      .vent_style = heat_profile(self.arsenal.current).style,
      .is_venting = self.weapon_system.sink(self.arsenal.current).is_venting(),
    }
  );
  const auto light_position = is_rifle_current ? rifle_muzzle_world(self.viewmodel.root)
                                               : arena_muzzle_point(*transform);
  self.player_light.update(dt, light_position);
  self.muzzle_puff.update(dt, arena_muzzle_point(*transform));

  // a venting heat sink breathes smoke out of the muzzle in the colour of its glow
  const auto& sink = self.weapon_system.sink(self.arsenal.current);
  self.vent_puff_timer -= dt;
  if (sink.is_venting() && !self.is_player_dead && self.vent_puff_timer <= 0.0f) {
    self.vent_puff_timer = sink.state == HeatState::Overheated ? 0.06f : 0.1f;
    switch (heat_profile(self.arsenal.current).style) {
      case VentStyle::JawPurge    : self.muzzle_puff.trigger(SparkColor::Amber); break;
      case VentStyle::CorePurge   : self.muzzle_puff.trigger(SparkColor::Red); break;
      case VentStyle::CoilSpinDown: self.muzzle_puff.trigger(SparkColor::Violet); break;
      case VentStyle::ThermalVent : self.muzzle_puff.trigger(SparkColor::Cyan); break;
      case VentStyle::PlasmaBleed : self.muzzle_puff.trigger(SparkColor::Violet); break;
      case VentStyle::None        : break;
    }
  }
}

auto ShooterGame::resolve_player_shot(this ShooterGame& self) -> void {
  const auto* component = self.camera.try_get<CameraComponent>();
  if (component != nullptr) {
    self.last_player_shot_time = self.clock;
    const auto direction = spread_direction(component->forward, self.weapon.shot_spread_degrees, self.rng);
    const auto hit = raycast(
      *self.scene,
      component->position,
      direction,
      self.weapon.range,
      character_body(self.player.entity)
    );

    self.send_fire(
      WeaponKind::Rifle,
      component->position,
      direction,
      hit.has_value() ? hit->point : component->position + direction * self.weapon.range
    );

    auto* victim = hit.has_value() ? self.find_target(hit->entity) : nullptr;
    if (victim != nullptr) {
      const auto height = hit->point.y - victim->foot_position().y;
      self.sparks.burst(hit->point, -direction, 5, SparkColor::Red, self.rng);
      self.hit_opponent(
        *victim,
        hit_damage(self.weapon.damage, height),
        direction,
        REPEATER_KNOCKBACK,
        is_headshot(height),
        WeaponKind::Rifle
      );
    } else if (hit.has_value()) {
      self.impacts.place(hit->point, hit->normal);
      self.sparks.burst(hit->point, hit->normal, 4, SparkColor::Red, self.rng);
    }
  }

  const auto kick = self.weapon.apply_recoil(self.rng);
  const auto limit = glm::radians(PITCH_LIMIT_DEGREES);
  self.player.pitch = glm::clamp(self.player.pitch + kick.x, -limit, limit);
  self.player.yaw = wrap_angle(self.player.yaw + kick.y);
}

auto ShooterGame::damage_bot(this ShooterGame& self, f32 amount, bool is_headshot_hit) -> void {
  if (self.bot.health.is_dead) {
    return;
  }

  const auto is_blocked = is_protected(self.bot.health, self.clock);
  const auto is_kill = apply_damage(self.bot.health, amount, self.clock);
  self.hit_marker_time = self.clock;
  self.hit_kind = is_blocked ? HitKind::Blocked : (is_kill ? HitKind::Kill : HitKind::Hit);
  if (!is_blocked) {
    self.hit_audio.on_damage_dealt(amount, is_headshot_hit, self.clock);
  }

  if (is_kill) {
    self.hit_audio.on_player_kill(self.clock);
    self.hit_audio.play_at(GameSound::Death, self.bot.foot_position(), 0.9f, 1.15f);
    self.bot.kill();
    self.score_kill(true, is_headshot_hit);
    self.show_ammo_toast(self.weapon.add_reserve(SCAVENGE_AMOUNT));
  }
}

auto ShooterGame::resolve_arena_shot(this ShooterGame& self) -> void {
  ZoneScoped;

  const auto* component = self.camera.try_get<CameraComponent>();
  const auto* transform = self.camera.try_get<TransformComponent>();
  if (component == nullptr || transform == nullptr) {
    return;
  }

  const auto kind = self.arsenal.current;
  const auto& stats = weapon_stats(kind);
  const auto origin = component->position;
  const auto forward = component->forward;
  const auto muzzle = arena_muzzle_point(*transform);
  const auto ignore = character_body(self.player.entity);

  switch (kind) {
    case WeaponKind::Shotgun: {
      self.hit_audio.play(GameSound::FireMaw);
      self.muzzle_puff.trigger(SparkColor::Amber);

      if (self.is_lan()) {
        const auto center = raycast(*self.scene, origin, forward, stats.range, ignore);
        self.send_fire(kind, origin, forward, center.has_value() ? center->point : origin + forward * stats.range);
      }

      // pellets add up per victim, a free for all spread can hit several players
      struct PelletTally {
        Bot* victim = nullptr;
        f32 damage = 0.0f;
        i32 hits = 0;
        i32 headshots = 0;
      };
      auto tallies = ankerl::svector<PelletTally, 4>();
      for (i32 i = 0; i < stats.pellets; i++) {
        const auto direction = spread_direction(forward, stats.spread_degrees, self.rng);
        const auto hit = raycast(*self.scene, origin, direction, stats.range, ignore);
        if (!hit.has_value()) {
          continue;
        }

        auto* victim = self.find_target(hit->entity);
        if (victim == nullptr) {
          self.impacts.place(hit->point, hit->normal);
          self.sparks.burst(hit->point, hit->normal, 2, SparkColor::Amber, self.rng);
          continue;
        }

        auto tally = std::ranges::find_if(tallies, [victim](const PelletTally& entry) -> bool {
          return entry.victim == victim;
        });
        if (tally == tallies.end()) {
          tallies.push_back(PelletTally{.victim = victim});
          tally = tallies.end() - 1;
        }

        const auto height = hit->point.y - victim->foot_position().y;
        tally->damage += hit_damage(stats.damage, height);
        tally->hits += 1;
        tally->headshots += is_headshot(height) ? 1 : 0;
        self.sparks.burst(hit->point, -direction, 2, SparkColor::Red, self.rng);
      }

      for (const auto& tally : tallies) {
        self.hit_opponent(
          *tally.victim,
          tally.damage,
          forward,
          MAW_PELLET_KNOCKBACK * static_cast<f32>(tally.hits),
          tally.headshots * 2 >= tally.hits,
          kind
        );
      }

      break;
    }
    case WeaponKind::RocketLauncher: {
      self.hit_audio.play(GameSound::FireLauncher);
      self.muzzle_puff.trigger(SparkColor::Red);
      self.rockets.fire(origin + forward * ROCKET_SPAWN_FORWARD, forward, self.player.entity);
      self.send_fire(kind, origin, forward, origin);
      break;
    }
    case WeaponKind::Railgun: {
      self.hit_audio.play(GameSound::FireNeedle);
      self.muzzle_puff.trigger(SparkColor::Violet);

      const auto hit = raycast(*self.scene, origin, forward, stats.range, ignore);
      const auto rail_end = hit.has_value() ? hit->point : origin + forward * stats.range;
      self.beams.add_rail_trail(muzzle, rail_end);
      self.send_fire(kind, origin, forward, rail_end);
      if (!hit.has_value()) {
        break;
      }

      if (auto* victim = self.find_target(hit->entity)) {
        const auto height = hit->point.y - victim->foot_position().y;
        self.sparks.burst(hit->point, -forward, 5, SparkColor::Red, self.rng);
        self.hit_opponent(*victim, hit_damage(stats.damage, height), forward, NEEDLE_KNOCKBACK, is_headshot(height), kind);
      } else {
        self.impacts.place(hit->point, hit->normal);
        self.sparks.burst(hit->point, hit->normal, 10, SparkColor::Violet, self.rng);
      }

      break;
    }
    case WeaponKind::LightningGun: {
      self.hit_audio.play(GameSound::FireTendril);
      self.muzzle_puff.trigger(SparkColor::Cyan);

      const auto hit = raycast(*self.scene, origin, forward, stats.range, ignore);
      self.send_fire(kind, origin, forward, hit.has_value() ? hit->point : origin + forward * stats.range);
      if (!hit.has_value()) {
        self.sparks.burst(origin + forward * stats.range, -forward, 2, SparkColor::Cyan, self.rng);
        break;
      }

      auto* victim = self.find_target(hit->entity);
      self.sparks.burst(hit->point, victim != nullptr ? -forward : hit->normal, 2, SparkColor::Cyan, self.rng);
      if (victim != nullptr) {
        self.hit_opponent(*victim, stats.damage, forward, TENDRIL_KNOCKBACK, false, kind);
      }

      break;
    }
    case WeaponKind::GrenadeLauncher: {
      self.hit_audio.play(GameSound::FireMortar);
      self.muzzle_puff.trigger(SparkColor::Amber);
      self.rockets.fire_grenade(origin + forward * MORTAR_SPAWN_FORWARD, forward, self.player.entity);
      self.send_fire(kind, origin, forward, origin);
      break;
    }
    case WeaponKind::PlasmaGun: {
      self.hit_audio.play(GameSound::FireNova, 1.0f, self.rng.range(0.96f, 1.06f));
      self.muzzle_puff.trigger(SparkColor::Cyan);
      self.rockets.fire_bolt(origin + forward * NOVA_SPAWN_FORWARD, forward, self.player.entity);
      self.send_fire(kind, origin, forward, origin);
      break;
    }
    default: break;
  }
}

auto ShooterGame::apply_explosion(this ShooterGame& self, const Explosion& explosion) -> void {
  ZoneScoped;

  const auto center_offset = glm::vec3(0.0f, CHARACTER_CENTER_HEIGHT, 0.0f);
  const auto profile = blast_profile(explosion.kind);
  const auto blast_damage = profile.damage;
  const auto is_plasma = explosion.kind == WeaponKind::PlasmaGun;

  if (is_plasma) {
    self.hit_audio.play_at(GameSound::Explosion, explosion.position, 0.2f, 2.2f);
    self.sparks.burst(explosion.position, glm::vec3(0.0f, 1.0f, 0.0f), 4, SparkColor::Cyan, self.rng);
  } else {
    self.hit_audio.play_at(GameSound::Explosion, explosion.position);
    self.sparks.burst(explosion.position, glm::vec3(0.0f, 1.0f, 0.0f), 24, SparkColor::Amber, self.rng);
  }

  // the opponents' rockets are only a picture here, their owner's machine sends the hit
  if (self.is_lan() && explosion.owner != self.player.entity) {
    return;
  }

  const auto hit_victim = [&](Bot& victim) -> void {
    if (victim.health.is_dead || !victim.is_visible) {
      return;
    }

    const auto center = victim.foot_position() + center_offset;
    const auto is_direct = explosion.direct_hit == victim.entity;
    if (!is_direct && is_splash_blocked(*self.scene, explosion.position, center)) {
      return;
    }

    const auto falloff = splash_falloff(explosion.position, center, profile.radius);
    const auto direct_damage = is_plasma ? weapon_stats(explosion.kind).damage : blast_damage;
    const auto damage = is_direct ? direct_damage : blast_damage * falloff;
    if (self.is_lan()) {
      // the puppet is not pushed, the victim applies the knockback from the hit
      if (damage > 0.0f && explosion.owner == self.player.entity) {
        const auto impulse = knock_impulse(center, explosion.position, profile.bot_knockback * falloff);
        self.hit_opponent(victim, damage, impulse, glm::length(impulse), false, explosion.kind);
      }

      return;
    }

    if (falloff > 0.0f) {
      knock_character(victim.entity, center, explosion.position, profile.bot_knockback * falloff);
    }

    if (damage > 0.0f && explosion.owner == self.player.entity) {
      self.damage_bot(damage, false);
    }
  };

  if (self.is_lan()) {
    for (auto& entry : self.roster) {
      if (entry.remote != nullptr) {
        hit_victim(entry.remote->puppet);
      }
    }
  } else {
    hit_victim(self.bot);
  }

  if (!self.is_player_dead) {
    const auto center = self.player.foot_position() + center_offset;
    const auto falloff = splash_falloff(explosion.position, center, profile.radius);
    const auto is_direct = explosion.direct_hit == self.player.entity;
    if (falloff <= 0.0f || (!is_direct && is_splash_blocked(*self.scene, explosion.position, center))) {
      return;
    }

    const auto amount = blast_damage * falloff;
    if (amount >= 1.0f) {
      const auto is_self = explosion.owner == self.player.entity;
      self.damage_weapon = static_cast<u8>(explosion.kind);
      self.damage_player(
        amount * (is_self ? profile.self_damage_scale : 1.0f),
        explosion.position,
        false,
        is_self ? DamageSource::Self : DamageSource::Bot
      );
    }

    const auto impulse = knock_character(
      self.player.entity, center, explosion.position, profile.self_knockback * falloff
    );
    if (impulse.y > SELF_KNOCKBACK_LAUNCH_SPEED) {
      self.player.notify_launched();
    }

    self.add_trauma(profile.self_trauma * falloff);
  }
}

auto ShooterGame::resolve_bot_shot(this ShooterGame& self, const BotShot& shot) -> void {
  if (self.is_player_dead || self.phase != MatchPhase::Playing || self.bot.health.is_dead) {
    return;
  }

  if (shot.kind == WeaponKind::RocketLauncher) {
    self.rockets.fire(shot.origin + shot.direction * ROCKET_SPAWN_FORWARD, shot.direction, self.bot.entity);
    return;
  }

  const auto is_rifle = shot.kind == WeaponKind::Rifle;
  const auto is_tendril = shot.kind == WeaponKind::LightningGun;
  const auto& stats = weapon_stats(shot.kind);
  const auto pellets = is_rifle ? 1 : stats.pellets;
  const auto range = is_rifle ? self.bot.range : stats.range;
  const auto base_damage = is_rifle ? self.bot.damage : stats.damage * BOT_ARENA_DAMAGE_SCALE;

  auto total_damage = 0.0f;
  auto is_headshot_hit = false;
  for (i32 i = 0; i < pellets; i++) {
    const auto direction = pellets > 1 ? spread_direction(shot.direction, stats.spread_degrees, self.rng)
                                       : shot.direction;
    const auto hit = raycast(*self.scene, shot.origin, direction, range, character_body(self.bot.entity));
    if (shot.kind == WeaponKind::Railgun) {
      self.beams.add_rail_trail(shot.origin, hit.has_value() ? hit->point : shot.origin + direction * range);
    }

    if (!hit.has_value()) {
      continue;
    }

    if (hit->entity != self.player.entity) {
      if (!is_tendril) {
        self.impacts.place(hit->point, hit->normal);
      }

      self.sparks.burst(hit->point, hit->normal, 3, is_tendril ? SparkColor::Cyan : SparkColor::Amber, self.rng);
      continue;
    }

    const auto height = hit->point.y - character_position(self.player.entity).y;
    total_damage += is_tendril ? base_damage : hit_damage(base_damage, height);
    is_headshot_hit = is_headshot_hit || (!is_tendril && is_headshot(height));
  }

  if (total_damage <= 0.0f) {
    return;
  }

  self.push_player(shot.direction, BOT_BULLET_KNOCKBACK);
  self.damage_player(total_damage, self.bot.foot_position(), is_headshot_hit, DamageSource::Bot);
}

auto ShooterGame::push_player(this ShooterGame& self, glm::vec3 direction, f32 speed) -> void {
  if (glm::dot(direction, direction) < 1.0e-8f) {
    return;
  }

  push_character(self.player.entity, direction, speed);
  if (glm::normalize(direction).y * speed > SELF_KNOCKBACK_LAUNCH_SPEED) {
    self.player.notify_launched();
  }
}

auto ShooterGame::damage_player(
  this ShooterGame& self, f32 amount, glm::vec3 attacker_position, bool is_headshot_hit, DamageSource source
) -> void {
  if (is_protected(self.player_health, self.clock)) {
    return;
  }

  self.add_trauma(TRAUMA_PER_DAMAGE);
  const auto is_kill = apply_damage(self.player_health, amount, self.clock);
  self.damage_flash = std::min(self.damage_flash + amount / DAMAGE_FLASH_SCALE, 1.0f);
  if (source == DamageSource::Bot) {
    self.attackers.push_back(AttackerRecord{.position = attacker_position, .time = self.clock});
  }

  if (!is_kill) {
    self.hit_audio.play(GameSound::Hurt, glm::mix(0.5f, 1.0f, glm::clamp(amount / 50.0f, 0.0f, 1.0f)));
    return;
  }

  self.hit_audio.play(GameSound::Death);
  self.is_player_dead = true;
  self.player_respawn_remaining = RESPAWN_DELAY;
  if (self.is_lan()) {
    const auto killer = source == DamageSource::Self ? PlayerSlot::Invalid : self.damage_attacker;
    const auto weapon = self.damage_weapon;
    // every machine applies a death once, the others when the message reaches them. It goes out before the host's
    // scoreboard so no one counts it twice
    self.lan.send_message(
      LanMessage::Died,
      DiedMsg{
        .victim = self.local_slot,
        .killer = killer,
        .is_headshot = is_headshot_hit ? 1_u8 : 0_u8,
        .weapon = weapon,
      },
      true
    );
    self.apply_death(self.local_slot, killer, is_headshot_hit, weapon);
    return;
  }

  if (source == DamageSource::Self) {
    self.score_suicide();
  } else {
    self.score_kill(false, is_headshot_hit);
  }
}

auto ShooterGame::score_kill(this ShooterGame& self, bool is_player_kill, bool is_headshot_hit) -> void {
  if (is_player_kill) {
    self.player_score += 1;
  } else {
    self.bot_score += 1;
  }

  auto text = is_player_kill ? fmt::format("YOU killed {}", self.opponent_name())
                             : fmt::format("{} killed YOU", self.opponent_name());
  if (is_headshot_hit) {
    text += " (HEADSHOT)";
  }

  self.kill_feed.push_back(KillFeedEntry{.text = text, .time = self.clock, .is_player_kill = is_player_kill});
  if (self.kill_feed.size() > KILL_FEED_MAX) {
    self.kill_feed.erase(self.kill_feed.begin());
  }

  if (self.player_score >= SCORE_LIMIT || self.bot_score >= SCORE_LIMIT) {
    self.phase = MatchPhase::RoundOver;
    self.is_victory = self.player_score >= SCORE_LIMIT;
  }
}

auto ShooterGame::score_suicide(this ShooterGame& self) -> void {
  self.player_score -= 1;
  self.kill_feed.push_back(KillFeedEntry{.text = "YOU killed YOURSELF", .time = self.clock, .is_player_kill = false});
  if (self.kill_feed.size() > KILL_FEED_MAX) {
    self.kill_feed.erase(self.kill_feed.begin());
  }
}

auto ShooterGame::score_opponent_suicide(this ShooterGame& self) -> void {
  self.bot_score -= 1;
  self.kill_feed.push_back(
    KillFeedEntry{.text = fmt::format("{} killed THEMSELVES", self.opponent_name()), .time = self.clock, .is_player_kill = true}
  );
  if (self.kill_feed.size() > KILL_FEED_MAX) {
    self.kill_feed.erase(self.kill_feed.begin());
  }
}

auto ShooterGame::update_hud_effects(this ShooterGame& self, f32 dt) -> void {
  self.damage_flash = std::max(self.damage_flash - DAMAGE_FLASH_DECAY * dt, 0.0f);

  const auto fade_target = self.is_player_dead ? DEATH_FADE_AMOUNT : 0.0f;
  self.fade_amount = move_toward(self.fade_amount, fade_target, DEATH_FADE_RATE * dt);
  if (auto* fade = self.post.try_get_mut<ScreenFadeComponent>()) {
    fade->amount = self.fade_amount;
  }

  std::erase_if(self.attackers, [&self](const AttackerRecord& attacker) {
    return self.clock - attacker.time > ATTACKER_MEMORY;
  });

  self.indicators.clear();
  const auto foot = self.player.foot_position();
  const auto forward = yaw_forward(self.player.yaw);
  const auto right = yaw_right(self.player.yaw);
  for (const auto& attacker : self.attackers) {
    auto offset = attacker.position - foot;
    offset.y = 0.0f;
    if (glm::dot(offset, offset) < 0.01f) {
      continue;
    }

    self.indicators.push_back(
      DamageIndicator{
        .angle = std::atan2(glm::dot(offset, right), glm::dot(offset, forward)),
        .age = static_cast<f32>(self.clock - attacker.time),
      }
    );
  }
}

auto ShooterGame::show_ammo_toast(this ShooterGame& self, i32 amount) -> void {
  if (amount <= 0) {
    return;
  }

  self.ammo_toast_amount = amount;
  self.ammo_toast_time = self.clock;
}

auto ShooterGame::respawn_player(this ShooterGame& self, const SpawnPoint& spawn_point) -> void {
  self.player.respawn(*self.scene, spawn_point.position, spawn_point.yaw);
  reset_health(self.player_health);
  grant_protection(self.player_health, self.clock);
  self.weapon.reset();
  self.arsenal.reset();
  self.weapon_system.reset();
  self.is_player_dead = false;
  self.player_respawn_remaining = 0.0f;
  self.damage_flash = 0.0f;
  self.attackers.clear();
  self.hit_audio.play(GameSound::Respawn);
}

auto ShooterGame::reset_match(this ShooterGame& self) -> void {
  self.player_score = 0;
  self.bot_score = 0;
  self.is_victory = false;
  self.phase = MatchPhase::Playing;
  self.kill_feed.clear();
  self.rockets.clear();
  self.sparks.clear();
  self.hit_marker_time = -100.0;
  reset_item_spawners(*self.scene);
  self.pickup_time = -100.0;
  self.ammo_toast_time = -100.0;

  const auto player_spawn = choose_spawn(
    *self.scene,
    self.arena.player_spawns,
    self.bot.eye_position(),
    false,
    self.rng
  );
  self.respawn_player(player_spawn);
  const auto bot_spawn = choose_spawn(
    *self.scene,
    self.arena.bot_spawns,
    self.player.eye_position(),
    true,
    self.rng
  );
  self.bot.respawn(*self.scene, bot_spawn, self.rng, self.clock);
}

auto ShooterGame::reset_world(
  this ShooterGame& self, const SpawnPoint& own_spawn, const SpawnPoint& opponent_spawn
) -> void {
  self.player_score = 0;
  self.bot_score = 0;
  self.is_victory = false;
  self.phase = MatchPhase::Playing;
  self.kill_feed.clear();
  self.rockets.clear();
  self.sparks.clear();
  self.hit_marker_time = -100.0;
  reset_item_spawners(*self.scene);
  self.pickup_time = -100.0;
  self.ammo_toast_time = -100.0;
  self.is_fire_blocked = true;

  self.respawn_player(own_spawn);
  self.bot.is_remote = false;
  self.bot.set_hidden(*self.scene, false);
  self.bot.respawn(*self.scene, opponent_spawn, self.rng, self.clock);
}

auto ShooterGame::begin_match(
  this ShooterGame& self, GameMode new_mode, const SpawnPoint& own_spawn, const SpawnPoint& opponent_spawn
) -> void {
  self.mode = new_mode;
  self.reset_world(own_spawn, opponent_spawn);
  self.is_match_running = true;
  self.menu.is_open = false;
}

auto ShooterGame::enter_menu(this ShooterGame& self, std::string_view error) -> void {
  // `error` may point into the session or `leave_error`, both change below
  const auto message = std::string(error);
  self.lan.shutdown();
  self.mode = GameMode::Menu;
  self.is_match_running = false;
  self.is_handshake_done = false;
  self.is_hello_sent = false;
  self.leave_deadline = 0.0;
  self.clear_roster();
  self.is_lobby = false;
  self.local_slot = PlayerSlot::Invalid;
  self.winner = PlayerSlot::Invalid;

  // the world behind the menu follows the picked map, a LAN client may have been playing the host's
  const auto is_map_ready = self.ensure_map(self.menu.map);
  self.reset_world(self.arena.player_spawns.front(), opponent_start(self.arena, self.loaded_map));

  if (is_map_ready) {
    self.menu_error = message;
  } else {
    self.menu_error = message.empty() ? self.menu_error : message + "\n" + self.menu_error;
  }

  self.menu.is_open = true;
  if (!message.empty()) {
    self.menu.screen = MenuScreen::Error;
  }
}

auto ShooterGame::kill_player_by_hazard(this ShooterGame& self) -> void {
  end_protection(self.player_health);
  self.player_health.armor = 0.0f;
  // no weapon: the death feed says the player fell
  self.damage_weapon = static_cast<u8>(WeaponKind::Count);
  self.damage_player(self.player_health.current + 1000.0f, self.player.foot_position(), false, DamageSource::Self);
}

auto ShooterGame::kill_bot_by_hazard(this ShooterGame& self) -> void {
  self.bot.health.is_dead = true;
  self.hit_audio.play_at(GameSound::Death, self.bot.foot_position(), 0.9f, 1.15f);
  self.bot.kill();
  self.score_opponent_suicide();
}

auto ShooterGame::check_hazards(this ShooterGame& self) -> void {
  if (self.phase != MatchPhase::Playing) {
    return;
  }

  const auto is_hazard = [&self](glm::vec3 foot) -> bool {
    if (foot.y < self.fall_limit) {
      return true;
    }

    return std::ranges::any_of(self.hurt_volumes, [foot](const ImportedVolume& volume) -> bool {
      return foot.x >= volume.min.x && foot.x <= volume.max.x && foot.y >= volume.min.y && foot.y <= volume.max.y &&
             foot.z >= volume.min.z && foot.z <= volume.max.z;
    });
  };

  if (!self.is_player_dead && is_hazard(character_position(self.player.entity))) {
    self.kill_player_by_hazard();
  }

  if (self.mode == GameMode::VersusBot && self.bot.is_visible && !self.bot.health.is_dead &&
      is_hazard(self.bot.foot_position())) {
    self.kill_bot_by_hazard();
  }
}

auto ShooterGame::find_entry(this ShooterGame& self, PlayerSlot slot) -> RosterEntry* {
  const auto it = std::ranges::find(self.roster, slot, &RosterEntry::slot);
  return it != self.roster.end() ? &*it : nullptr;
}

auto ShooterGame::find_target(this ShooterGame& self, flecs::entity entity) -> Bot* {
  if (!self.is_lan()) {
    return self.bot.entity == entity ? &self.bot : nullptr;
  }

  for (auto& entry : self.roster) {
    if (entry.remote != nullptr && entry.remote->puppet.entity == entity) {
      return &entry.remote->puppet;
    }
  }

  return nullptr;
}

auto ShooterGame::name_of(this const ShooterGame& self, PlayerSlot slot) -> std::string {
  const auto it = std::ranges::find(self.roster, slot, &RosterEntry::slot);
  return it != self.roster.end() ? it->name : std::string("Player");
}

auto ShooterGame::add_player(this ShooterGame& self, PlayerSlot slot, std::string_view name, ChampionKind champion)
  -> RosterEntry* {
  if (auto* existing = self.find_entry(slot)) {
    return existing;
  }

  auto entry = RosterEntry{.slot = slot, .name = std::string(name), .champion = champion, .frag_time = self.clock};
  if (slot != self.local_slot) {
    auto remote = std::make_unique<RemotePlayer>();
    const auto spawn_point = self.spawn_for_slot(slot);
    remote->puppet.spawn(*self.scene, self.assets, spawn_point.position, spawn_point.yaw);
    remote->puppet.is_remote = true;
    remote->puppet.slot = slot;
    remote->puppet.set_champion(champion);
    remote->puppet.set_hidden(*self.scene, true);
    entry.remote = std::move(remote);
  }

  self.roster.push_back(std::move(entry));
  return &self.roster.back();
}

auto ShooterGame::remove_player(this ShooterGame& self, PlayerSlot slot) -> void {
  const auto it = std::ranges::find(self.roster, slot, &RosterEntry::slot);
  if (it == self.roster.end()) {
    return;
  }

  if (it->remote != nullptr) {
    it->remote->puppet.destroy();
    for (auto& trail : it->remote->beams.rail_trails) {
      if (trail.entity.is_alive()) {
        trail.entity.destruct();
      }
    }

    if (it->remote->beams.lightning.is_alive()) {
      it->remote->beams.lightning.destruct();
    }
  }

  self.roster.erase(it);
}

auto ShooterGame::clear_roster(this ShooterGame& self) -> void {
  while (!self.roster.empty()) {
    self.remove_player(self.roster.back().slot);
  }
}

auto ShooterGame::remote_eyes(this const ShooterGame& self) -> std::vector<glm::vec3> {
  auto eyes = std::vector<glm::vec3>();
  for (const auto& entry : self.roster) {
    if (entry.remote != nullptr && entry.remote->puppet.is_visible && !entry.remote->puppet.health.is_dead) {
      eyes.push_back(entry.remote->puppet.eye_position());
    }
  }

  return eyes;
}

auto ShooterGame::spawn_for_slot(this const ShooterGame& self, PlayerSlot slot) -> SpawnPoint {
  if (self.ffa_spawns.empty()) {
    return SpawnPoint{};
  }

  return self.ffa_spawns[static_cast<usize>(slot) % self.ffa_spawns.size()];
}

auto ShooterGame::choose_lan_spawn(this ShooterGame& self) -> SpawnPoint {
  const auto eyes = self.remote_eyes();
  return choose_spawn(*self.scene, self.ffa_spawns, eyes, self.rng);
}

auto ShooterGame::match_elapsed(this const ShooterGame& self) -> f32 {
  return static_cast<f32>(self.clock - self.match_start_clock);
}

auto ShooterGame::begin_lan_match(this ShooterGame& self) -> void {
  self.is_lobby = false;
  self.is_match_running = true;
  self.menu.is_open = false;
  self.reset_lan_round();
}

auto ShooterGame::reset_lan_round(this ShooterGame& self) -> void {
  for (auto& entry : self.roster) {
    entry.frags = 0;
    entry.deaths = 0;
    entry.frag_time = self.clock;
  }

  self.winner = PlayerSlot::Invalid;
  self.is_victory = false;
  self.phase = MatchPhase::Playing;
  self.kill_feed.clear();
  self.rockets.clear();
  self.sparks.clear();
  self.hit_marker_time = -100.0;
  reset_item_spawners(*self.scene);
  self.pickup_time = -100.0;
  self.ammo_toast_time = -100.0;
  self.is_fire_blocked = true;
  self.match_start_clock = self.clock;
  self.scoreboard_timer = 0.0f;
  self.damage_attacker = PlayerSlot::Invalid;

  self.bot.is_remote = true;
  self.bot.set_hidden(*self.scene, true);

  self.respawn_player(self.spawn_for_slot(self.local_slot));
  for (auto& entry : self.roster) {
    if (entry.remote == nullptr) {
      continue;
    }

    const auto spawn_point = self.spawn_for_slot(entry.slot);
    entry.remote->puppet.remote_respawn(*self.scene, spawn_point.position, spawn_point.yaw, self.clock);
    entry.remote->lightning_remaining = 0.0f;
  }
}

auto ShooterGame::push_feed(this ShooterGame& self, std::string text, bool is_player_kill) -> void {
  self.kill_feed.push_back(KillFeedEntry{.text = std::move(text), .time = self.clock, .is_player_kill = is_player_kill});
  if (self.kill_feed.size() > KILL_FEED_MAX) {
    self.kill_feed.erase(self.kill_feed.begin());
  }
}

auto ShooterGame::apply_death(
  this ShooterGame& self, PlayerSlot victim, PlayerSlot killer, bool is_headshot_hit, u8 weapon
) -> void {
  if (self.phase != MatchPhase::Playing) {
    return;
  }

  auto* victim_entry = self.find_entry(victim);
  if (victim_entry == nullptr) {
    return;
  }

  if (victim_entry->remote != nullptr) {
    auto& puppet = victim_entry->remote->puppet;
    if (puppet.health.is_dead) {
      return;
    }

    puppet.health.is_dead = true;
    puppet.kill();
    self.hit_audio.play_at(GameSound::Death, puppet.foot_position(), 0.9f, 1.15f);
  }

  victim_entry->deaths += 1;
  const auto victim_name = victim_entry->name;

  auto* killer_entry = killer != victim ? self.find_entry(killer) : nullptr;
  auto text = std::string();
  if (killer_entry != nullptr) {
    killer_entry->frags += 1;
    killer_entry->frag_time = self.clock;
    text = fmt::format("{} killed {}", killer_entry->name, victim_name);
    if (is_headshot_hit) {
      text += " (HEADSHOT)";
    }
  } else {
    victim_entry->frags -= 1;
    text = weapon < WEAPON_COUNT ? fmt::format("{} killed themselves", victim_name) : fmt::format("{} fell", victim_name);
  }

  const auto is_local_kill = killer_entry != nullptr && killer == self.local_slot;
  self.push_feed(std::move(text), is_local_kill);
  if (is_local_kill) {
    self.hit_marker_time = self.clock;
    self.hit_kind = HitKind::Kill;
    self.hit_audio.on_player_kill(self.clock);
    self.show_ammo_toast(self.weapon.add_reserve(SCAVENGE_AMOUNT));
  }

  if (self.is_host()) {
    self.send_scoreboard();
  }
}

auto ShooterGame::end_match(this ShooterGame& self, PlayerSlot match_winner) -> void {
  self.phase = MatchPhase::RoundOver;
  self.winner = match_winner;
  self.is_victory = match_winner == self.local_slot;
}

auto ShooterGame::check_match_end(this ShooterGame& self) -> void {
  if (!self.is_host() || self.is_lobby || !self.is_match_running || self.phase != MatchPhase::Playing) {
    return;
  }

  const auto* leader = leading_entry(self.roster);
  if (leader == nullptr) {
    return;
  }

  const auto is_frag_limit = self.frag_limit > 0 && leader->frags >= self.frag_limit;
  const auto is_time_up = self.time_limit_seconds > 0 &&
                          self.match_elapsed() >= static_cast<f32>(self.time_limit_seconds);
  if (!is_frag_limit && !is_time_up) {
    return;
  }

  const auto match_winner = leader->slot;
  self.send_scoreboard();
  self.lan.send_message(LanMessage::MatchEnd, MatchEndMsg{.winner = match_winner}, true);
  self.end_match(match_winner);
}

auto ShooterGame::make_scoreboard(this const ShooterGame& self) -> ScoreboardMsg {
  auto message = ScoreboardMsg{};
  message.match_elapsed = self.match_elapsed();
  for (const auto& entry : self.roster) {
    if (message.count >= message.entries.size()) {
      break;
    }

    const auto ping = entry.slot == self.local_slot ? 0.0f : self.lan.ping_ms(entry.slot);
    message.entries[message.count] = ScoreEntry{
      .slot = entry.slot,
      .frags = static_cast<i16>(entry.frags),
      .deaths = static_cast<i16>(entry.deaths),
      .ping_ms = static_cast<u16>(std::clamp(ping, 0.0f, 65535.0f)),
    };
    message.count += 1;
  }

  return message;
}

auto ShooterGame::send_scoreboard(this ShooterGame& self) -> void {
  self.lan.send_message(LanMessage::Scoreboard, self.make_scoreboard(), true);
}

auto ShooterGame::on_scoreboard(this ShooterGame& self, const ScoreboardMsg& message) -> void {
  const auto count = std::min<usize>(message.count, message.entries.size());
  for (usize i = 0; i < count; i++) {
    const auto& score = message.entries[i];
    auto* entry = self.find_entry(score.slot);
    if (entry == nullptr) {
      continue;
    }

    if (entry->frags != score.frags) {
      entry->frag_time = self.clock;
    }

    entry->frags = score.frags;
    entry->deaths = score.deaths;
    entry->ping_ms = static_cast<f32>(score.ping_ms);
  }

  self.match_start_clock = self.clock - static_cast<f64>(message.match_elapsed);

  if (self.phase == MatchPhase::RoundOver && self.winner == PlayerSlot::Invalid) {
    if (const auto* leader = leading_entry(self.roster)) {
      self.end_match(leader->slot);
    }
  }
}

auto ShooterGame::update_lan_hud(this ShooterGame& self) -> void {
  for (auto& entry : self.roster) {
    if (entry.slot == self.local_slot) {
      entry.ping_ms = self.is_host() ? 0.0f : self.lan.ping_ms();
    } else if (self.is_host()) {
      entry.ping_ms = self.lan.ping_ms(entry.slot);
    }
  }

  const auto* local_entry = self.find_entry(self.local_slot);
  self.player_score = local_entry != nullptr ? local_entry->frags : 0;
  self.bot_score = 0;
  for (const auto& entry : self.roster) {
    if (entry.slot != self.local_slot) {
      self.bot_score = entry.frags;
      break;
    }
  }

  auto sorted = std::vector<const RosterEntry*>();
  for (const auto& entry : self.roster) {
    sorted.push_back(&entry);
  }

  std::ranges::sort(sorted, [](const RosterEntry* a, const RosterEntry* b) -> bool {
    return a->frags != b->frags ? a->frags > b->frags : a->frag_time < b->frag_time;
  });

  self.scoreboard_rows.clear();
  for (const auto* entry : sorted) {
    self.scoreboard_rows.push_back(
      ScoreboardRow{
        .name = entry->name,
        .frags = entry->frags,
        .deaths = entry->deaths,
        .ping_ms = static_cast<i32>(entry->ping_ms),
        .is_local = entry->slot == self.local_slot,
      }
    );
  }

  self.lobby_players.clear();
  for (const auto& entry : self.roster) {
    self.lobby_players.push_back(
      LobbyPlayer{.name = entry.name, .ping_ms = entry.ping_ms, .is_host = entry.slot == PlayerSlot::Host}
    );
  }

  self.name_tags.clear();
  const auto* camera_component = self.camera.try_get<CameraComponent>();
  if (camera_component == nullptr || self.is_player_dead) {
    return;
  }

  const auto view_projection = camera_component->matrices.projection_matrix * camera_component->matrices.view_matrix;
  for (const auto& entry : self.roster) {
    if (entry.remote == nullptr || !entry.remote->puppet.is_visible || entry.remote->puppet.health.is_dead) {
      continue;
    }

    const auto anchor = entry.remote->puppet.foot_position() + glm::vec3(0.0f, LAN_PUPPET_HEIGHT, 0.0f);
    const auto distance = glm::distance(anchor, camera_component->position);
    if (distance > LAN_NAME_TAG_RANGE) {
      continue;
    }

    const auto clip = view_projection * glm::vec4(anchor, 1.0f);
    if (clip.w <= 0.05f) {
      continue;
    }

    const auto ndc = glm::vec2(clip.x, clip.y) / clip.w;
    if (std::abs(ndc.x) > 1.05f || std::abs(ndc.y) > 1.05f) {
      continue;
    }

    if (is_splash_blocked(*self.scene, camera_component->position, anchor)) {
      continue;
    }

    self.name_tags.push_back(
      NameTag{
        .text = entry.name,
        .x = ndc.x * 0.5f + 0.5f,
        .y = ndc.y * 0.5f + 0.5f,
        .alpha = std::clamp((LAN_NAME_TAG_RANGE - distance) / 20.0f, 0.0f, 1.0f),
      }
    );
  }
}

auto ShooterGame::start_host(this ShooterGame& self, u16 port) -> void {
  self.game_type = self.menu.game_type;
  if (self.game_type == GameType::Duel) {
    self.max_players = 2;
    self.frag_limit = 10;
    self.time_limit_seconds = 0;
  } else {
    self.max_players = static_cast<u8>(std::clamp<i32>(self.menu.max_players, 2, static_cast<i32>(LAN_MAX_PLAYERS)));
    self.frag_limit = std::max(self.menu.frag_limit, 1);
    self.time_limit_seconds = static_cast<u32>(std::max(self.menu.time_limit_minutes, 0) * 60);
  }

  if (!self.lan.host(port, self.max_players)) {
    self.enter_menu(self.lan.error);
    return;
  }

  self.clear_roster();
  self.mode = GameMode::LanHost;
  self.is_match_running = false;
  self.is_handshake_done = true;
  self.is_hello_sent = false;
  self.is_lobby = true;
  self.phase = MatchPhase::Playing;
  self.winner = PlayerSlot::Invalid;
  self.local_slot = PlayerSlot::Host;
  self.bot.is_remote = true;
  self.bot.set_hidden(*self.scene, true);
  self.add_player(self.local_slot, self.menu.player_name(), self.player_champion);
  self.menu.screen = MenuScreen::Hosting;
  self.menu.is_open = true;
}

auto ShooterGame::start_join(this ShooterGame& self, std::string_view address, u16 port) -> void {
  if (!self.lan.join(address, port)) {
    self.enter_menu(self.lan.error);
    return;
  }

  self.clear_roster();
  self.mode = GameMode::LanClient;
  self.is_match_running = false;
  self.is_handshake_done = false;
  self.is_hello_sent = false;
  self.is_lobby = false;
  self.local_slot = PlayerSlot::Invalid;
  self.bot.is_remote = true;
  self.bot.set_hidden(*self.scene, true);
  self.menu.screen = MenuScreen::Connecting;
  self.menu.is_open = true;
}

auto ShooterGame::handle_menu_action(this ShooterGame& self, MenuAction action) -> void {
  switch (action) {
    case MenuAction::None  : break;
    case MenuAction::SettingsChanged: {
      self.apply_settings();
      break;
    }
    case MenuAction::MapChanged: {
      self.menu.save();
      std::ignore = self.ensure_map(self.menu.map);
      break;
    }
    case MenuAction::PlayBot: {
      if (!self.ensure_map(self.menu.map)) {
        break;
      }

      self.lan.shutdown();
      self.clear_roster();
      self.is_handshake_done = false;
      self.begin_match(GameMode::VersusBot, self.arena.player_spawns.front(), opponent_start(self.arena, self.loaded_map));
      break;
    }
    case MenuAction::Host: {
      self.menu.save();
      if (!self.ensure_map(self.menu.map)) {
        break;
      }

      self.start_host(static_cast<u16>(std::clamp(self.menu.port, 1, 65535)));
      break;
    }
    case MenuAction::Join: {
      self.menu.save();
      self.start_join(self.menu.join_address(), static_cast<u16>(std::clamp(self.menu.port, 1, 65535)));
      break;
    }
    case MenuAction::StartMatch: {
      if (self.is_host() && self.is_lobby) {
        self.begin_lan_match();
        self.lan.send_message(LanMessage::Rematch, RematchMsg{}, true);
      }

      break;
    }
    case MenuAction::Cancel: {
      // the menu already picked its next screen
      self.enter_menu("");
      break;
    }
    case MenuAction::Resume: {
      self.menu.is_open = false;
      break;
    }
    case MenuAction::LeaveMatch: {
      self.enter_menu("");
      self.menu.screen = MenuScreen::Main;
      break;
    }
    case MenuAction::Quit: {
      App::get()->should_stop();
      break;
    }
  }
}

auto ShooterGame::send_state(this ShooterGame& self, f32 dt) -> void {
  self.state_accumulator += dt;
  const auto interval = 1.0f / LAN_STATE_RATE;
  if (self.state_accumulator < interval) {
    return;
  }

  self.state_accumulator = std::fmod(self.state_accumulator, interval);
  if (!self.lan.is_connected() || !self.is_handshake_done || !self.is_match_running) {
    return;
  }

  auto flags = 0_u8;
  if (self.player.is_grounded) {
    flags |= static_cast<u8>(StateFlag::Grounded);
  }

  if (self.clock - self.last_fire_time < LAN_FIRING_FLAG_TIME) {
    flags |= static_cast<u8>(StateFlag::Firing);
  }

  if (self.is_player_dead) {
    flags |= static_cast<u8>(StateFlag::Dead);
  }

  if (is_protected(self.player_health, self.clock)) {
    flags |= static_cast<u8>(StateFlag::Protected);
  }

  self.state_sequence += 1;
  self.lan.send_message(
    LanMessage::State,
    StateMsg{
      .source = self.local_slot,
      .sequence = self.state_sequence,
      .time = self.clock,
      .position = character_position(self.player.entity),
      .velocity = character_velocity(self.player.entity),
      .yaw = self.player.yaw,
      .pitch = self.player.pitch,
      .weapon = static_cast<u8>(self.arsenal.current),
      .champion = static_cast<u8>(self.player_champion),
      .flags = flags,
    },
    false
  );
}

auto ShooterGame::send_fire(this ShooterGame& self, WeaponKind kind, glm::vec3 origin, glm::vec3 direction, glm::vec3 end)
  -> void {
  if (!self.is_lan() || !self.is_handshake_done || !self.is_match_running) {
    return;
  }

  self.lan.send_message(
    LanMessage::Fire,
    FireMsg{
      .source = self.local_slot,
      .weapon = static_cast<u8>(kind),
      .origin = origin,
      .direction = direction,
      .end = end,
    },
    true
  );
}

auto ShooterGame::send_respawned(this ShooterGame& self, const SpawnPoint& spawn_point) -> void {
  if (!self.is_lan() || !self.is_handshake_done || !self.is_match_running) {
    return;
  }

  self.lan.send_message(
    LanMessage::Respawned,
    RespawnedMsg{.source = self.local_slot, .position = spawn_point.position, .yaw = spawn_point.yaw},
    true
  );
}

auto ShooterGame::check_lan_link(this ShooterGame& self) -> void {
  if (self.lan.status == LanStatus::Failed || self.lan.status == LanStatus::Disconnected) {
    self.enter_menu(self.lan.error.empty() ? std::string("The connection was lost") : self.lan.error);
    return;
  }

  if (self.mode == GameMode::LanClient && self.lan.status == LanStatus::Connected && !self.is_hello_sent) {
    self.is_hello_sent = true;
    self.lan.send_message(
      LanMessage::Hello,
      HelloMsg{
        .version = LAN_PROTOCOL_VERSION,
        .champion = static_cast<u8>(self.player_champion),
        .name = to_player_name(self.menu.player_name()),
      },
      true
    );
  }
}

auto ShooterGame::process_roster_changes(this ShooterGame& self) -> void {
  if (!self.is_host()) {
    return;
  }

  self.lan.joined.clear();
  const auto left = self.lan.left;
  self.lan.left.clear();
  for (const auto slot : left) {
    self.on_player_left(slot);
  }
}

auto ShooterGame::on_player_left(this ShooterGame& self, PlayerSlot slot) -> void {
  if (slot == self.local_slot || self.find_entry(slot) == nullptr) {
    return;
  }

  const auto name = self.name_of(slot);
  if (self.is_host()) {
    self.lan.broadcast_message(LanMessage::PlayerLeft, PlayerLeftMsg{.slot = slot}, true, PlayerSlot::Invalid);
  }

  self.remove_player(slot);
  self.push_feed(fmt::format("{} left", name), false);

  const auto is_duel_abandoned = self.is_host() && self.game_type == GameType::Duel && self.roster.size() < 2;
  if (is_duel_abandoned && self.is_match_running) {
    self.is_lobby = true;
    self.is_match_running = false;
    self.phase = MatchPhase::Playing;
    self.menu.screen = MenuScreen::Hosting;
    self.menu.is_open = true;
  }
}

auto ShooterGame::on_hello(this ShooterGame& self, PlayerSlot from, const HelloMsg& message) -> void {
  if (!self.is_host()) {
    return;
  }

  if (message.version != LAN_PROTOCOL_VERSION) {
    self.lan.send_message_to(from, LanMessage::Welcome, WelcomeMsg{.version = LAN_PROTOCOL_VERSION}, true);
    return;
  }

  if (self.find_entry(from) != nullptr) {
    return;
  }

  const auto champion = message.champion < CHAMPION_COUNT ? static_cast<ChampionKind>(message.champion)
                                                          : ChampionKind::Acolyte;
  self.add_player(from, from_player_name(message.name), champion);
  if (self.is_lobby && self.game_type == GameType::Duel) {
    self.begin_lan_match();
  }

  self.lan.send_message_to(
    from,
    LanMessage::Welcome,
    WelcomeMsg{
      .version = LAN_PROTOCOL_VERSION,
      .your_slot = from,
      .game_type = self.game_type,
      .map = static_cast<u8>(self.loaded_map),
      .max_players = self.max_players,
      .frag_limit = self.frag_limit,
      .time_limit_seconds = self.time_limit_seconds,
      .match_elapsed = self.is_lobby ? -1.0f : self.match_elapsed(),
      .is_round_over = self.phase == MatchPhase::RoundOver ? 1_u8 : 0_u8,
      .available_items = item_availability_mask(*self.scene),
    },
    true
  );

  for (const auto& entry : self.roster) {
    self.lan.send_message_to(
      from,
      LanMessage::PlayerJoined,
      PlayerJoinedMsg{.slot = entry.slot, .champion = static_cast<u8>(entry.champion), .name = to_player_name(entry.name)},
      true
    );
  }

  self.lan.send_message_to(from, LanMessage::Scoreboard, self.make_scoreboard(), true);
  self.lan.broadcast_message(
    LanMessage::PlayerJoined,
    PlayerJoinedMsg{.slot = from, .champion = static_cast<u8>(champion), .name = to_player_name(self.name_of(from))},
    true,
    from
  );
}

auto ShooterGame::on_welcome(this ShooterGame& self, const WelcomeMsg& message) -> void {
  if (message.version != LAN_PROTOCOL_VERSION) {
    self.enter_menu(
      fmt::format(
        "Version mismatch: the host runs protocol {}, this build runs {}",
        message.version,
        LAN_PROTOCOL_VERSION
      )
    );
    return;
  }

  if (self.is_handshake_done) {
    return;
  }

  if (message.your_slot == PlayerSlot::Invalid) {
    self.enter_menu("The host sent an invalid slot");
    return;
  }

  // the host's map is authoritative, this scene may still show the one picked in the menu
  const auto map = message.map < GAME_MAP_COUNT ? static_cast<GameMap>(message.map) : GameMap::SolarCrypt;
  if (!self.is_map_available(map)) {
    self.enter_menu(fmt::format("Missing map: {}", game_map_name(map)));
    return;
  }

  if (self.scene == nullptr || self.loaded_map != map) {
    if (const auto built = self.build_scene(map); !built) {
      self.enter_menu(fmt::format("Missing map: {} ({})", game_map_name(map), built.error()));
      return;
    }
  }

  self.game_type = message.game_type;
  self.max_players = message.max_players;
  self.frag_limit = message.frag_limit;
  self.time_limit_seconds = message.time_limit_seconds;
  self.local_slot = message.your_slot;
  self.clear_roster();
  self.add_player(self.local_slot, self.menu.player_name(), self.player_champion);
  self.is_handshake_done = true;

  if (message.match_elapsed < 0.0f) {
    self.is_lobby = true;
    self.menu.screen = MenuScreen::Lobby;
    self.menu.is_open = true;
    return;
  }

  self.begin_lan_match();
  self.match_start_clock = self.clock - static_cast<f64>(message.match_elapsed);
  apply_item_availability_mask(*self.scene, message.available_items);
  if (message.is_round_over != 0) {
    self.phase = MatchPhase::RoundOver;
  }
}

auto ShooterGame::on_player_joined(this ShooterGame& self, const PlayerJoinedMsg& message) -> void {
  if (!self.is_handshake_done || message.slot == self.local_slot || message.slot == PlayerSlot::Invalid) {
    return;
  }

  const auto champion = message.champion < CHAMPION_COUNT ? static_cast<ChampionKind>(message.champion)
                                                          : ChampionKind::Acolyte;
  self.add_player(message.slot, from_player_name(message.name), champion);
}

auto ShooterGame::on_state_message(this ShooterGame& self, const StateMsg& message) -> void {
  auto* entry = self.find_entry(message.source);
  if (entry == nullptr || entry->remote == nullptr) {
    return;
  }

  auto& puppet = entry->remote->puppet;
  const auto is_dead_state = (message.flags & static_cast<u8>(StateFlag::Dead)) != 0;
  // a player who joined or was seen for the first time appears where its first state says
  if (!puppet.is_visible && !is_dead_state) {
    puppet.remote_respawn(*self.scene, message.position, message.yaw, self.clock);
  }

  puppet.push_sample(message, self.clock);
}

auto ShooterGame::on_fire_message(this ShooterGame& self, const FireMsg& message) -> void {
  auto* entry = self.find_entry(message.source);
  if (entry == nullptr || entry->remote == nullptr || !entry->remote->puppet.is_visible) {
    return;
  }

  auto& remote = *entry->remote;
  const auto kind = message.weapon < WEAPON_COUNT ? static_cast<WeaponKind>(message.weapon) : WeaponKind::Rifle;
  const auto muzzle = rifle_muzzle_world(remote.puppet.active_rig().rifle);
  remote.puppet.show_fire();
  self.hit_audio.play_at(fire_sound(kind), muzzle, 0.9f);

  switch (kind) {
    case WeaponKind::RocketLauncher: {
      self.rockets.fire(message.origin + message.direction * ROCKET_SPAWN_FORWARD, message.direction, remote.puppet.entity);
      break;
    }
    case WeaponKind::GrenadeLauncher: {
      const auto start = message.origin + message.direction * MORTAR_SPAWN_FORWARD;
      self.rockets.fire_grenade(start, message.direction, remote.puppet.entity);
      break;
    }
    case WeaponKind::PlasmaGun: {
      const auto start = message.origin + message.direction * NOVA_SPAWN_FORWARD;
      self.rockets.fire_bolt(start, message.direction, remote.puppet.entity);
      break;
    }
    case WeaponKind::Railgun: {
      self.beams.add_rail_trail(muzzle, message.end);
      self.sparks.burst(message.end, -message.direction, 10, SparkColor::Violet, self.rng);
      break;
    }
    case WeaponKind::LightningGun: {
      if (!remote.is_beams_built) {
        remote.beams.build(*self.scene, self.assets);
        remote.is_beams_built = true;
      }

      remote.lightning_remaining = LAN_LIGHTNING_HOLD;
      remote.lightning_end = message.end;
      self.sparks.burst(message.end, -message.direction, 2, SparkColor::Cyan, self.rng);
      break;
    }
    case WeaponKind::Shotgun: {
      self.sparks.burst(message.end, -message.direction, 4, SparkColor::Amber, self.rng);
      break;
    }
    case WeaponKind::Rifle:
    case WeaponKind::Count : {
      self.sparks.burst(message.end, -message.direction, 4, SparkColor::Red, self.rng);
      break;
    }
  }
}

auto ShooterGame::on_hit_message(this ShooterGame& self, const HitMsg& message) -> void {
  if (message.target != self.local_slot || self.phase != MatchPhase::Playing || self.is_player_dead ||
      is_protected(self.player_health, self.clock)) {
    return;
  }

  self.damage_attacker = message.source;
  self.damage_weapon = message.weapon < WEAPON_COUNT ? message.weapon : static_cast<u8>(WeaponKind::Count);
  self.damage_player(message.damage, message.attacker_position, message.is_headshot != 0, DamageSource::Bot);

  const auto push_speed = glm::length(message.push);
  if (push_speed > 1.0e-4f) {
    self.push_player(message.push / push_speed, push_speed);
  }
}

auto ShooterGame::on_died_message(this ShooterGame& self, const DiedMsg& message) -> void {
  if (message.victim == self.local_slot) {
    return;
  }

  self.apply_death(message.victim, message.killer, message.is_headshot != 0, message.weapon);
}

auto ShooterGame::on_respawned_message(this ShooterGame& self, const RespawnedMsg& message) -> void {
  auto* entry = self.find_entry(message.source);
  if (entry == nullptr || entry->remote == nullptr) {
    return;
  }

  entry->remote->puppet.remote_respawn(*self.scene, message.position, message.yaw, self.clock);
  entry->remote->lightning_remaining = 0.0f;
}

auto ShooterGame::on_item_request(this ShooterGame& self, const ItemRequestMsg& message) -> void {
  const auto* entry = self.find_entry(message.source);
  if (entry == nullptr || entry->remote == nullptr || entry->remote->puppet.health.is_dead ||
      self.phase != MatchPhase::Playing) {
    return;
  }

  if (take_item_for_remote(*self.scene, message.spawner)) {
    self.lan.send_message(
      LanMessage::ItemTaken,
      ItemTakenMsg{.spawner = message.spawner, .taker = message.source},
      true
    );
  }
}

auto ShooterGame::on_item_taken(this ShooterGame& self, const ItemTakenMsg& message) -> void {
  auto actor = MapActor{
    .entity = self.player.entity,
    .health = &self.player_health,
    .arsenal = &self.arsenal,
    .is_alive = true,
  };
  const auto event = apply_item_taken(*self.scene, message.spawner, message.taker == self.local_slot ? &actor : nullptr);
  if (event.has_value()) {
    self.pickup_text = item_name(event->kind);
    self.pickup_time = self.clock;
    self.hit_audio.play(pickup_sound(event->kind));
  }
}

auto ShooterGame::hit_opponent(
  this ShooterGame& self,
  Bot& victim,
  f32 amount,
  glm::vec3 direction,
  f32 push_speed,
  bool is_headshot_hit,
  WeaponKind kind
) -> void {
  if (!self.is_lan()) {
    if (push_speed > 0.0f) {
      push_character(victim.entity, direction, push_speed);
    }

    self.damage_bot(amount, is_headshot_hit);
    return;
  }

  // the puppet's health is cosmetic, its player applies the hit to itself
  if (victim.health.is_dead || !victim.is_visible || self.phase != MatchPhase::Playing) {
    return;
  }

  self.hit_marker_time = self.clock;
  if (victim.is_remote_protected) {
    self.hit_kind = HitKind::Blocked;
    return;
  }

  self.hit_kind = HitKind::Hit;
  self.hit_audio.on_damage_dealt(amount, is_headshot_hit, self.clock);
  const auto has_push = push_speed > 0.0f && glm::dot(direction, direction) > 1.0e-8f;
  const auto message = HitMsg{
    .source = self.local_slot,
    .target = victim.slot,
    .damage = amount,
    .push = has_push ? glm::normalize(direction) * push_speed : glm::vec3(0.0f),
    .attacker_position = self.player.foot_position(),
    .weapon = static_cast<u8>(kind),
    .is_headshot = is_headshot_hit ? 1_u8 : 0_u8,
  };

  if (self.is_host()) {
    self.lan.send_message_to(victim.slot, LanMessage::Hit, message, true);
  } else {
    self.lan.send_message(LanMessage::Hit, message, true);
  }
}

auto ShooterGame::process_lan(this ShooterGame& self) -> void {
  ZoneScoped;

  auto packets = std::move(self.lan.inbox);
  self.lan.inbox.clear();

  const auto is_host_role = self.is_host();
  const auto is_client_role = self.mode == GameMode::LanClient;
  for (const auto& packet : packets) {
    const auto is_playing_lan = self.is_handshake_done && self.is_match_running;
    switch (packet.message) {
      case LanMessage::Hello: {
        if (const auto message = decode_lan_message<HelloMsg>(packet.bytes); message.has_value() && is_host_role) {
          self.on_hello(packet.from, *message);
        }

        break;
      }
      case LanMessage::Welcome: {
        if (const auto message = decode_lan_message<WelcomeMsg>(packet.bytes); message.has_value() && is_client_role) {
          self.on_welcome(*message);
        }

        break;
      }
      case LanMessage::PlayerJoined: {
        if (const auto message = decode_lan_message<PlayerJoinedMsg>(packet.bytes);
            message.has_value() && is_client_role) {
          self.on_player_joined(*message);
        }

        break;
      }
      case LanMessage::PlayerLeft: {
        if (const auto message = decode_lan_message<PlayerLeftMsg>(packet.bytes);
            message.has_value() && is_client_role && self.is_handshake_done) {
          self.on_player_left(message->slot);
        }

        break;
      }
      case LanMessage::State: {
        const auto message = decode_lan_message<StateMsg>(packet.bytes);
        if (!message.has_value() || !is_playing_lan || message->source == self.local_slot) {
          break;
        }

        if (is_host_role) {
          if (message->source != packet.from) {
            break;
          }

          self.lan.broadcast(LanMessage::State, packet.bytes, false, packet.from);
        }

        self.on_state_message(*message);
        break;
      }
      case LanMessage::Fire: {
        const auto message = decode_lan_message<FireMsg>(packet.bytes);
        if (!message.has_value() || !is_playing_lan || message->source == self.local_slot) {
          break;
        }

        if (is_host_role) {
          if (message->source != packet.from) {
            break;
          }

          self.lan.broadcast(LanMessage::Fire, packet.bytes, true, packet.from);
        }

        self.on_fire_message(*message);
        break;
      }
      case LanMessage::Hit: {
        const auto message = decode_lan_message<HitMsg>(packet.bytes);
        if (!message.has_value() || !is_playing_lan) {
          break;
        }

        if (is_host_role) {
          if (message->source != packet.from) {
            break;
          }

          if (message->target != self.local_slot) {
            self.lan.send_to(message->target, LanMessage::Hit, packet.bytes, true);
            break;
          }
        }

        self.on_hit_message(*message);
        break;
      }
      case LanMessage::Died: {
        const auto message = decode_lan_message<DiedMsg>(packet.bytes);
        if (!message.has_value() || !is_playing_lan) {
          break;
        }

        if (is_host_role) {
          if (message->victim != packet.from) {
            break;
          }

          self.lan.broadcast(LanMessage::Died, packet.bytes, true, packet.from);
        }

        self.on_died_message(*message);
        break;
      }
      case LanMessage::Respawned: {
        const auto message = decode_lan_message<RespawnedMsg>(packet.bytes);
        if (!message.has_value() || !is_playing_lan || message->source == self.local_slot) {
          break;
        }

        if (is_host_role) {
          if (message->source != packet.from) {
            break;
          }

          self.lan.broadcast(LanMessage::Respawned, packet.bytes, true, packet.from);
        }

        self.on_respawned_message(*message);
        break;
      }
      case LanMessage::ItemRequest: {
        if (const auto message = decode_lan_message<ItemRequestMsg>(packet.bytes);
            message.has_value() && is_playing_lan && is_host_role && message->source == packet.from) {
          self.on_item_request(*message);
        }

        break;
      }
      case LanMessage::ItemTaken: {
        if (const auto message = decode_lan_message<ItemTakenMsg>(packet.bytes);
            message.has_value() && is_playing_lan && is_client_role) {
          self.on_item_taken(*message);
        }

        break;
      }
      case LanMessage::ItemRespawned: {
        if (const auto message = decode_lan_message<ItemRespawnedMsg>(packet.bytes);
            message.has_value() && is_playing_lan && is_client_role) {
          apply_item_respawned(*self.scene, message->spawner);
        }

        break;
      }
      case LanMessage::Scoreboard: {
        if (const auto message = decode_lan_message<ScoreboardMsg>(packet.bytes);
            message.has_value() && self.is_handshake_done && is_client_role) {
          self.on_scoreboard(*message);
        }

        break;
      }
      case LanMessage::MatchEnd: {
        if (const auto message = decode_lan_message<MatchEndMsg>(packet.bytes);
            message.has_value() && is_playing_lan && is_client_role && self.phase == MatchPhase::Playing) {
          self.end_match(message->winner);
        }

        break;
      }
      case LanMessage::Rematch: {
        if (!self.is_handshake_done || !is_client_role) {
          break;
        }

        if (self.is_lobby) {
          self.begin_lan_match();
        } else if (self.is_match_running && self.phase == MatchPhase::RoundOver) {
          self.reset_lan_round();
        }

        break;
      }
      case LanMessage::Count: break;
    }
  }
}

auto ShooterGame::render(this ShooterGame& self) -> void {
  ZoneScoped;

  const auto* component = self.camera.try_get<CameraComponent>();
  auto low_health_strength = 0.0f;
  if (self.player_health.current < LOW_HEALTH_VIGNETTE && !self.player_health.is_dead) {
    low_health_strength = (1.0f - self.player_health.current / LOW_HEALTH_VIGNETTE) * LOW_HEALTH_VIGNETTE_STRENGTH;
  }

  const auto is_arena_weapon = self.arsenal.current != WeaponKind::Rifle;
  const auto is_free_for_all = self.is_lan() && self.game_type == GameType::FreeForAll;
  const auto* leader = self.is_lan() ? leading_entry(self.roster) : nullptr;
  const auto time_remaining = is_free_for_all && self.time_limit_seconds > 0
                                ? std::max(static_cast<f32>(self.time_limit_seconds) - self.match_elapsed(), 0.0f)
                                : -1.0f;
  const auto winner_name = self.winner != PlayerSlot::Invalid ? self.name_of(self.winner) : std::string();
  auto duel_ping = 0.0f;
  if (self.is_lan() && self.lan.is_connected()) {
    duel_ping = self.is_host() ? 0.0f : self.lan.ping_ms();
    for (const auto& entry : self.roster) {
      if (self.is_host() && entry.slot != self.local_slot) {
        duel_ping = entry.ping_ms;
        break;
      }
    }
  }

  const auto state = HudState{
    .fov_degrees = component != nullptr ? component->fov : self.camera_fov(),
    .spread_degrees = is_arena_weapon ? weapon_stats(self.arsenal.current).spread_degrees
                                      : self.weapon.spread_degrees,
    .health = self.player_health.current,
    .health_max = self.player_health.max,
    .ammo = self.weapon.ammo,
    .reserve = self.weapon.reserve,
    .weapon_name = weapon_stats(self.arsenal.current).name,
    .is_arena_weapon = is_arena_weapon,
    .arena_ammo = self.arsenal.current_ammo(),
    .drum = self.arsenal.current == WeaponKind::GrenadeLauncher ? self.weapon_system.drum.rounds : -1,
    .owned_weapons = std::span<const bool>(self.arsenal.is_owned),
    .current_weapon = static_cast<u8>(self.arsenal.current),
    .is_reloading = self.weapon.state == WeaponState::Reloading || self.weapon_system.drum.is_reloading(),
    .reload_progress = self.weapon_system.drum.is_reloading() ? self.weapon_system.drum.reload_progress()
                                                              : self.weapon.reload_progress(),
    .heat = weapon_class(self.arsenal.current) == WeaponClass::HeatSink
              ? self.weapon_system.sink(self.arsenal.current).heat
              : -1.0f,
    .is_venting = self.weapon_system.sink(self.arsenal.current).is_venting(),
    .is_overheated = self.weapon_system.sink(self.arsenal.current).state == HeatState::Overheated,
    .vent_progress = self.weapon_system.sink(self.arsenal.current).vent_progress(),
    .vent_label = heat_profile(self.arsenal.current).vent_label,
    .ammo_toast_amount = self.ammo_toast_amount,
    .ammo_toast_time = self.ammo_toast_time,
    .armor = self.player_health.armor,
    .speed = self.player.speed,
    .pickup_text = self.pickup_text,
    .pickup_time = self.pickup_time,
    .protection = protection_fraction(self.player_health, self.clock),
    .player_score = self.player_score,
    .bot_score = self.bot_score,
    .score_limit = self.is_lan() ? self.frag_limit : SCORE_LIMIT,
    .opponent_name = self.opponent_name(),
    .is_free_for_all = is_free_for_all,
    .leader_frags = leader != nullptr ? leader->frags : 0,
    .time_remaining = time_remaining,
    .scoreboard = self.scoreboard_rows,
    .is_scoreboard_shown = is_free_for_all && (self.is_scoreboard_held || self.phase == MatchPhase::RoundOver),
    .name_tags = self.name_tags,
    .winner_name = winner_name,
    .round_over_prompt = self.is_lan() && !self.is_host() ? "Waiting for the host" : "Press ENTER to play again",
    .ping_ms = duel_ping,
    .now = self.clock,
    .hit_marker_time = self.hit_marker_time,
    .hit_kind = self.hit_kind,
    .kill_feed = self.kill_feed,
    .damage_indicators = self.indicators,
    .damage_vignette = std::max(self.damage_flash, low_health_strength),
    .is_paused = false,
    .is_dead = self.is_player_dead,
    .respawn_remaining = self.player_respawn_remaining,
    .is_round_over = self.phase == MatchPhase::RoundOver,
    .is_victory = self.is_victory,
  };

  self.hud.update(*self.scene, state, self.is_match_running && !self.menu.is_open);
  const auto ticket = App::get()->render_scene(*self.scene, {});
  if (!ticket.has_value() && ticket.error() != VK_NOT_READY && !self.has_logged_render_error) {
    OX_LOG_ERROR("Couldn't render the frame ({})", std::to_underlying(ticket.error()));
    self.has_logged_render_error = true;
  }
}
auto ShooterGame::make_menu_view(this const ShooterGame& self) -> MenuView {
  return MenuView{
    .status = self.lan.status,
    .error = self.menu_error,
    .port = static_cast<u16>(std::clamp(self.menu.port, 1, 65535)),
    .is_in_match = self.is_match_running,
    .is_lan_match = self.is_lan(),
    .ping_ms = self.lan.ping_ms(),
    .players = self.lobby_players,
    .can_start = self.is_host() && self.is_lobby && self.game_type == GameType::FreeForAll,
    .now = self.clock,
  };
}

auto ShooterGame::key(this const ShooterGame& self, KeyAction action) -> ScanCode { return self.settings.keys.get(action); }

auto ShooterGame::camera_fov(this const ShooterGame& self) -> f32 {
  auto aspect = 16.0f / 9.0f;
  if (App::has_window()) {
    const auto size = App::get_window().get_size_in_pixels();
    if (size.x > 0 && size.y > 0) {
      aspect = static_cast<f32>(size.x) / static_cast<f32>(size.y);
    }
  }

  return self.settings.vertical_fov_degrees(aspect);
}

auto ShooterGame::apply_settings(this ShooterGame& self) -> void {
  self.player.sensitivity_multiplier = self.settings.sensitivity;
  self.hit_audio.set_master_volume(static_cast<f32>(self.settings.master_volume) / 100.0f);
  self.hit_audio.set_sfx_volume(static_cast<f32>(self.settings.sfx_volume) / 100.0f);
  self.hit_audio.set_hit_sounds_enabled(self.settings.is_hit_sounds_enabled);
  if (auto* component = self.camera.is_valid() ? self.camera.try_get_mut<CameraComponent>() : nullptr) {
    component->fov = self.camera_fov();
  }
}

auto ShooterGame::tick_paused_world(this ShooterGame& self, const Timestep& timestep) -> void {
  self.scene->disable_phases({flecs::PreUpdate, flecs::OnUpdate, flecs::PostUpdate});
  self.scene->runtime_update(timestep);
  self.scene->enable_all_phases();
}
} // namespace ox::shooter
