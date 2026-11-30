#pragma once

#include <memory>
#include <span>
#include <string>
#include <string_view>

#include "Core/Types.hpp"

namespace ox {
class Scene;
} // namespace ox

namespace ox::shooter {
struct KillFeedEntry {
  std::string text = {};
  f64 time = 0.0;
  bool is_player_kill = false;
};

struct DamageIndicator {
  // radians clockwise from straight ahead
  f32 angle = 0.0f;
  f32 age = 0.0f;
};

enum class HitKind : u8 { Hit, Kill, Blocked };

struct ScoreboardRow {
  std::string name = {};
  i32 frags = 0;
  i32 deaths = 0;
  i32 ping_ms = 0;
  bool is_local = false;
};

// a name floating above a remote player, `x` and `y` are fractions of the screen
struct NameTag {
  std::string text = {};
  f32 x = 0.0f;
  f32 y = 0.0f;
  f32 alpha = 1.0f;
};

struct HudState {
  f32 fov_degrees = 78.0f;
  f32 spread_degrees = 0.0f;

  f32 health = 100.0f;
  f32 health_max = 100.0f;
  i32 ammo = 30;
  i32 reserve = 120;
  std::string_view weapon_name = {};
  bool is_arena_weapon = false;
  i32 arena_ammo = 0;
  // rounds in the drum of a magazine arena weapon, negative for the others
  i32 drum = -1;
  std::span<const bool> owned_weapons = {};
  u8 current_weapon = 0;
  bool is_reloading = false;
  f32 reload_progress = 0.0f;
  // the heat sink of the arena weapon in hand, negative for a magazine weapon
  f32 heat = -1.0f;
  bool is_venting = false;
  bool is_overheated = false;
  f32 vent_progress = 0.0f;
  std::string_view vent_label = {};
  i32 ammo_toast_amount = 0;
  f64 ammo_toast_time = -100.0;
  f32 armor = 0.0f;
  f32 speed = 0.0f;
  std::string_view pickup_text = {};
  f64 pickup_time = -100.0;
  // 1.0 right after a spawn, 0.0 once the protection is over
  f32 protection = 0.0f;

  i32 player_score = 0;
  i32 bot_score = 0;
  i32 score_limit = 10;
  std::string_view opponent_name = "BOT";
  // LAN free for all: frags of the best player, time left (negative without a limit), rows for the Tab table
  bool is_free_for_all = false;
  i32 leader_frags = 0;
  f32 time_remaining = -1.0f;
  std::span<const ScoreboardRow> scoreboard = {};
  bool is_scoreboard_shown = false;
  std::span<const NameTag> name_tags = {};
  std::string_view winner_name = {};
  std::string_view round_over_prompt = "Press ENTER to play again";
  // round trip to the opponent, 0.0 hides the readout
  f32 ping_ms = 0.0f;

  f64 now = 0.0;
  f64 hit_marker_time = -100.0;
  HitKind hit_kind = HitKind::Hit;
  std::span<const KillFeedEntry> kill_feed = {};
  std::span<const DamageIndicator> damage_indicators = {};
  f32 damage_vignette = 0.0f;

  bool is_paused = false;
  bool is_dead = false;
  f32 respawn_remaining = 0.0f;
  bool is_round_over = false;
  bool is_victory = false;
};

// the in-match hud, an RmlUi document in the scene's context next to the menu's
struct HudView {
  struct Ui;

  std::unique_ptr<Ui> ui;

  HudView();
  HudView(HudView&&) noexcept;
  auto operator=(HudView&&) noexcept -> HudView&;
  ~HudView();

  // loads the document into `scene` when it isn't there yet and syncs it to `state`
  auto update(this HudView& self, Scene& scene, const HudState& state, bool is_visible) -> void;
  // forgets the document without touching it, call before the scene that owns it is destroyed
  auto release(this HudView& self) -> void;
};
} // namespace ox::shooter
