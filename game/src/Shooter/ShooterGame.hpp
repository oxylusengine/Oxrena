#pragma once

#include <expected>
#include <filesystem>
#include <flecs.h>
#include <glm/vec3.hpp>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "Asset/AssetManager.hpp"
#include "Audio/AudioEngine.hpp"
#include "Core/Input.hpp"
#include "Core/Types.hpp"
#include "Physics/Physics.hpp"
#include "Render/Renderer.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Arena.hpp"
#include "Shooter/Arsenal.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/Bot.hpp"
#include "Shooter/Character.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/HellMap.hpp"
#include "Shooter/HitAudio.hpp"
#include "Shooter/LanSession.hpp"
#include "Shooter/MainMenu.hpp"
#include "Shooter/WeaponSystem.hpp"
#include "Shooter/Hud.hpp"
#include "Shooter/MapEntities.hpp"
#include "Shooter/NetProtocol.hpp"
#include "Shooter/PlayerController.hpp"
#include "Shooter/Weapon.hpp"
#include "UI/ImGuiRenderer.hpp"
#include "Utils/Timestep.hpp"

namespace ox::shooter {
enum class MatchPhase : u8 { Playing, RoundOver };

enum class DamageSource : u8 { Bot, Self };

enum class GameMode : u8 { Menu, VersusBot, LanHost, LanClient };

struct AttackerRecord {
  glm::vec3 position = {};
  f64 time = 0.0;
};

// another human in a LAN match: a puppet driven by their StateMsgs, plus the lightning bolt they may hold
struct RemotePlayer {
  Bot puppet = {};
  BeamPool beams = {};
  bool is_beams_built = false;
  f32 lightning_remaining = 0.0f;
  glm::vec3 lightning_end = {};
};

// one player of a LAN match, the local one included (no `remote`)
struct RosterEntry {
  PlayerSlot slot = PlayerSlot::Invalid;
  std::string name = {};
  ChampionKind champion = ChampionKind::Acolyte;
  i32 frags = 0;
  i32 deaths = 0;
  f32 ping_ms = 0.0f;
  // local clock when `frags` last changed, the tie breaker of a time limit
  f64 frag_time = 0.0;
  std::unique_ptr<RemotePlayer> remote = nullptr;
};

struct ShooterGame {
  constexpr static auto MODULE_NAME = "ShooterGame";
  using module_dependencies = std::tuple<AudioEngine, AssetManager, Renderer, Physics, Input, ImGuiRenderer>;

  AssetLibrary assets = {};
  std::unique_ptr<Scene> scene = nullptr;
  Arena arena = {};
  flecs::entity camera = {};
  PlayerController player = {};
  Weapon weapon = {};
  Arsenal arsenal = {};
  WeaponSystem weapon_system = {};
  // spacing of the smoke puffs a venting weapon leaves at the muzzle
  f32 vent_puff_timer = 0.0f;
  Viewmodel viewmodel = {};
  u32 shot_count = 0;
  ImpactPool impacts = {};
  RocketPool rockets = {};
  BeamPool beams = {};
  SparkPool sparks = {};
  MuzzlePuff muzzle_puff = {};
  MuzzleLight player_light = {};
  flecs::entity post = {};
  Bot bot = {};
  Health player_health = {};
  Rng rng = {};
  ChampionKind player_champion = ChampionKind::Acolyte;
  HitAudio hit_audio = {};

  // the map the scene was built for, `menu.map` is the one picked in the menu
  GameMap loaded_map = GameMap::SolarCrypt;
  // where the executable lives, with a trailing separator
  std::string base_directory = {};
  option<ImportedMap> hell_map = nullopt;
  std::vector<UUID> hell_models = {};
  std::vector<ImportedVolume> hurt_volumes = {};
  f32 fall_limit = -1000.0f;

  GameMode mode = GameMode::Menu;
  // false while the menu is up before a match, the world only renders then
  bool is_match_running = false;
  LanSession lan = {};
  MainMenu menu = {};
  HudView hud = {};
  GameSettings settings = {};
  std::string menu_error = {};
  bool is_hello_sent = false;
  bool is_handshake_done = false;
  // wall clock deadline for leaving after a version mismatch reply had time to go out, 0.0 when unset
  f64 leave_deadline = 0.0;
  std::string leave_error = {};
  f32 state_accumulator = 0.0f;
  u32 state_sequence = 0;
  f64 last_fire_time = -100.0;

  GameType game_type = GameType::Duel;
  u8 max_players = 2;
  i32 frag_limit = 10;
  u32 time_limit_seconds = 0;
  PlayerSlot local_slot = PlayerSlot::Invalid;
  std::vector<RosterEntry> roster = {};
  // every spawn point of the map, the free for all picks from these
  std::vector<SpawnPoint> ffa_spawns = {};
  // local clock at which the match clock read zero
  f64 match_start_clock = 0.0;
  // a LAN match that has not been started by the host yet
  bool is_lobby = false;
  PlayerSlot winner = PlayerSlot::Invalid;
  f32 scoreboard_timer = 0.0f;
  // who hurt the local player last and with what, the killer of the next death
  PlayerSlot damage_attacker = PlayerSlot::Invalid;
  u8 damage_weapon = 0;
  std::vector<ScoreboardRow> scoreboard_rows = {};
  std::vector<NameTag> name_tags = {};
  std::vector<LobbyPlayer> lobby_players = {};
  bool is_scoreboard_held = false;

  f64 clock = 0.0;
  MatchPhase phase = MatchPhase::Playing;
  i32 player_score = 0;
  i32 bot_score = 0;
  bool is_victory = false;

  bool is_mouse_captured = false;
  bool is_fire_blocked = false;
  bool is_player_dead = false;
  f32 player_respawn_remaining = 0.0f;
  f64 last_player_shot_time = -100.0;
  f32 player_step_distance = 0.0f;
  f32 bot_step_distance = 0.0f;
  bool is_trigger_previously_held = false;

  f64 hit_marker_time = -100.0;
  HitKind hit_kind = HitKind::Hit;
  i32 ammo_toast_amount = 0;
  f64 ammo_toast_time = -100.0;
  std::string_view pickup_text = {};
  f64 pickup_time = -100.0;
  f32 damage_flash = 0.0f;
  f32 trauma = 0.0f;
  f32 shake_time = 0.0f;
  f32 fade_amount = 0.0f;
  std::vector<KillFeedEntry> kill_feed = {};
  std::vector<AttackerRecord> attackers = {};
  std::vector<DamageIndicator> indicators = {};

  bool has_logged_render_error = false;

  auto init(this ShooterGame& self) -> std::expected<void, std::string>;
  auto deinit(this ShooterGame& self) -> std::expected<void, std::string>;
  auto update(this ShooterGame& self, const Timestep& timestep) -> void;

  auto set_capture(this ShooterGame& self, Input& input, bool is_captured) -> void;
  auto tick(this ShooterGame& self, const Timestep& timestep, f32 dt, Input& input, bool is_input_enabled) -> void;
  auto tick_menu_world(this ShooterGame& self, const Timestep& timestep, f32 dt) -> void;

  auto is_lan(this const ShooterGame& self) -> bool;
  auto is_host(this const ShooterGame& self) -> bool;
  auto opponent_name(this const ShooterGame& self) -> std::string_view;
  auto start_host(this ShooterGame& self, u16 port) -> void;
  auto start_join(this ShooterGame& self, std::string_view address, u16 port) -> void;
  auto reset_world(this ShooterGame& self, const SpawnPoint& own_spawn, const SpawnPoint& opponent_spawn) -> void;
  auto begin_match(
    this ShooterGame& self, GameMode new_mode, const SpawnPoint& own_spawn, const SpawnPoint& opponent_spawn
  ) -> void;
  auto enter_menu(this ShooterGame& self, std::string_view error) -> void;
  auto handle_menu_action(this ShooterGame& self, MenuAction action) -> void;
  // pushes `settings` into the camera, the look and the audio
  auto apply_settings(this ShooterGame& self) -> void;
  // the vertical field of view the camera uses for the horizontal one the player picked, at the window's aspect
  auto camera_fov(this const ShooterGame& self) -> f32;
  auto key(this const ShooterGame& self, KeyAction action) -> ScanCode;
  // the menu document owns its own update, a paused bot match still has to run it without moving the world
  auto tick_paused_world(this ShooterGame& self, const Timestep& timestep) -> void;
  auto make_menu_view(this const ShooterGame& self) -> MenuView;
  auto parse_command_line(this ShooterGame& self) -> void;

  // roster and puppets
  auto find_entry(this ShooterGame& self, PlayerSlot slot) -> RosterEntry*;
  auto find_target(this ShooterGame& self, flecs::entity entity) -> Bot*;
  auto name_of(this const ShooterGame& self, PlayerSlot slot) -> std::string;
  auto add_player(this ShooterGame& self, PlayerSlot slot, std::string_view name, ChampionKind champion) -> RosterEntry*;
  auto remove_player(this ShooterGame& self, PlayerSlot slot) -> void;
  auto clear_roster(this ShooterGame& self) -> void;
  auto remote_eyes(this const ShooterGame& self) -> std::vector<glm::vec3>;
  auto spawn_for_slot(this const ShooterGame& self, PlayerSlot slot) -> SpawnPoint;
  auto choose_lan_spawn(this ShooterGame& self) -> SpawnPoint;

  // match flow
  auto begin_lan_match(this ShooterGame& self) -> void;
  auto reset_lan_round(this ShooterGame& self) -> void;
  auto match_elapsed(this const ShooterGame& self) -> f32;
  auto apply_death(this ShooterGame& self, PlayerSlot victim, PlayerSlot killer, bool is_headshot_hit, u8 weapon) -> void;
  auto check_match_end(this ShooterGame& self) -> void;
  auto end_match(this ShooterGame& self, PlayerSlot match_winner) -> void;
  auto make_scoreboard(this const ShooterGame& self) -> ScoreboardMsg;
  auto send_scoreboard(this ShooterGame& self) -> void;
  auto push_feed(this ShooterGame& self, std::string text, bool is_player_kill) -> void;
  auto update_lan_hud(this ShooterGame& self) -> void;

  // network
  auto process_lan(this ShooterGame& self) -> void;
  auto process_roster_changes(this ShooterGame& self) -> void;
  auto check_lan_link(this ShooterGame& self) -> void;
  auto send_state(this ShooterGame& self, f32 dt) -> void;
  auto send_fire(this ShooterGame& self, WeaponKind kind, glm::vec3 origin, glm::vec3 direction, glm::vec3 end) -> void;
  auto send_respawned(this ShooterGame& self, const SpawnPoint& spawn_point) -> void;
  auto on_hello(this ShooterGame& self, PlayerSlot from, const HelloMsg& message) -> void;
  auto on_welcome(this ShooterGame& self, const WelcomeMsg& message) -> void;
  auto on_player_joined(this ShooterGame& self, const PlayerJoinedMsg& message) -> void;
  auto on_player_left(this ShooterGame& self, PlayerSlot slot) -> void;
  auto on_state_message(this ShooterGame& self, const StateMsg& message) -> void;
  auto on_fire_message(this ShooterGame& self, const FireMsg& message) -> void;
  auto on_hit_message(this ShooterGame& self, const HitMsg& message) -> void;
  auto on_died_message(this ShooterGame& self, const DiedMsg& message) -> void;
  auto on_respawned_message(this ShooterGame& self, const RespawnedMsg& message) -> void;
  auto on_item_request(this ShooterGame& self, const ItemRequestMsg& message) -> void;
  auto on_item_taken(this ShooterGame& self, const ItemTakenMsg& message) -> void;
  auto on_scoreboard(this ShooterGame& self, const ScoreboardMsg& message) -> void;
  auto hit_opponent(
    this ShooterGame& self,
    Bot& victim,
    f32 amount,
    glm::vec3 direction,
    f32 push_speed,
    bool is_headshot_hit,
    WeaponKind kind
  ) -> void;
  auto place_camera(this ShooterGame& self) -> void;
  auto place_viewmodel(this ShooterGame& self, f32 dt) -> void;
  auto setup_environment(this ShooterGame& self, Scene& game_scene) -> void;
  auto setup_hell_environment(this ShooterGame& self, Scene& game_scene, const ImportedMap& map) -> void;
  auto is_map_available(this const ShooterGame& self, GameMap map) -> bool;
  auto load_hell_map(this ShooterGame& self) -> std::expected<void, std::string>;
  // tears the scene down and builds the whole world again for `map`
  auto build_scene(this ShooterGame& self, GameMap map) -> std::expected<void, std::string>;
  // false when the map could not be built, the menu then shows why and keeps the old one
  auto ensure_map(this ShooterGame& self, GameMap map) -> bool;
  auto check_hazards(this ShooterGame& self) -> void;
  auto kill_player_by_hazard(this ShooterGame& self) -> void;
  auto kill_bot_by_hazard(this ShooterGame& self) -> void;
  auto add_trauma(this ShooterGame& self, f32 amount) -> void;
  auto resolve_player_shot(this ShooterGame& self) -> void;
  auto resolve_arena_shot(this ShooterGame& self) -> void;
  auto apply_explosion(this ShooterGame& self, const Explosion& explosion) -> void;
  auto damage_bot(this ShooterGame& self, f32 amount, bool is_headshot_hit) -> void;
  auto resolve_bot_shot(this ShooterGame& self, const BotShot& shot) -> void;
  auto damage_player(
    this ShooterGame& self, f32 amount, glm::vec3 attacker_position, bool is_headshot_hit, DamageSource source
  ) -> void;
  auto push_player(this ShooterGame& self, glm::vec3 direction, f32 speed) -> void;
  auto score_kill(this ShooterGame& self, bool is_player_kill, bool is_headshot_hit) -> void;
  auto score_suicide(this ShooterGame& self) -> void;
  auto score_opponent_suicide(this ShooterGame& self) -> void;
  auto update_hud_effects(this ShooterGame& self, f32 dt) -> void;
  auto show_ammo_toast(this ShooterGame& self, i32 amount) -> void;
  auto respawn_player(this ShooterGame& self, const SpawnPoint& spawn_point) -> void;
  auto reset_match(this ShooterGame& self) -> void;
  auto render(this ShooterGame& self) -> void;
};
} // namespace ox::shooter
