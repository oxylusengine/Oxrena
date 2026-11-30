#include "Shooter/Hud.hpp"

#include <RmlUi/Core.h>
#include <algorithm>
#include <ankerl/unordered_dense.h>
#include <array>
#include <cmath>
#include <fmt/format.h>
#include <glm/common.hpp>
#include <glm/trigonometric.hpp>
#include <string>
#include <string_view>

#include "Scene/Scene.hpp"
#include "Shooter/MainMenu.hpp"
#include "Utils/Log.hpp"

namespace ox::shooter {
constexpr auto DOCUMENT_PATH = "assets_dir/UI/hud.rml";
constexpr auto HIT_MARKER_TIME = 0.15;
constexpr auto KILL_FEED_TIME = 4.0;
constexpr auto KILL_FEED_FADE = 1.0;
constexpr auto KILL_FEED_MAX = 5;
constexpr auto CONTROLS_HINT_TIME = 8.0;
constexpr auto CONTROLS_HINT_FADE = 1.5;
constexpr auto INDICATOR_TIME = 2.0f;
constexpr auto AMMO_TOAST_TIME = 1.5;
constexpr auto AMMO_TOAST_FADE = 0.5;
constexpr auto PICKUP_TOAST_TIME = 2.0;
constexpr auto PICKUP_TOAST_FADE = 0.8;
constexpr auto SPEED_UNITS_PER_METER = 40.0f;
constexpr auto INDICATOR_POOL = 8_sz;
constexpr auto TAG_POOL = 8_sz;
constexpr auto CROSS_GAP_DP = 5.0f;
constexpr auto CROSS_LENGTH_DP = 11.0f;
constexpr auto INDICATOR_RADIUS_DP = 150.0f;

constexpr auto WEAPON_LABELS = std::array<std::string_view, 7>{
  "REPEATER", "MAW", "LAUNCHER", "NEEDLE", "TENDRIL", "MORTAR", "NOVA",
};

// rml markup would read a '<' or '&' in a player name as a tag
static auto escape_rml(std::string_view text) -> std::string {
  auto escaped = std::string();
  escaped.reserve(text.size());
  for (const auto c : text) {
    switch (c) {
      case '<': escaped += "&lt;"; break;
      case '>': escaped += "&gt;"; break;
      case '&': escaped += "&amp;"; break;
      default : escaped += c; break;
    }
  }

  return escaped;
}

static auto fade(f64 age, f64 lifetime, f64 fade_time) -> f32 {
  if (age < 0.0 || age >= lifetime) {
    return 0.0f;
  }

  return static_cast<f32>(std::min((lifetime - age) / fade_time, 1.0));
}

struct HudView::Ui {
  Rml::Context* context = nullptr;
  Rml::ElementDocument* document = nullptr;
  ankerl::unordered_dense::map<std::string, Rml::Element*> elements = {};
  // the last value written per element and property, so a frame that changes nothing dirties no layout
  ankerl::unordered_dense::map<std::string, std::string> written = {};
  bool is_shown = false;

  auto element(this Ui& self, std::string_view id) -> Rml::Element* {
    const auto key = std::string(id);
    if (const auto it = self.elements.find(key); it != self.elements.end()) {
      return it->second;
    }

    auto* found = self.document != nullptr ? self.document->GetElementById(key) : nullptr;
    self.elements.emplace(key, found);
    return found;
  }

  auto is_changed(this Ui& self, std::string_view id, std::string_view what, std::string_view value) -> bool {
    auto key = std::string(id);
    key += '|';
    key += what;
    auto& last = self.written[key];
    if (last == value) {
      return false;
    }

    last = std::string(value);
    return true;
  }

  auto set_markup(this Ui& self, std::string_view id, std::string_view markup) -> void {
    if (!self.is_changed(id, "#", markup)) {
      return;
    }

    if (auto* target = self.element(id)) {
      target->SetInnerRML(Rml::String(markup));
    }
  }

  auto set_property(this Ui& self, std::string_view id, std::string_view property, std::string_view value) -> void {
    if (!self.is_changed(id, property, value)) {
      return;
    }

    if (auto* target = self.element(id)) {
      target->SetProperty(Rml::String(property), Rml::String(value));
    }
  }

  auto set_class(this Ui& self, std::string_view id, std::string_view name, bool is_set) -> void {
    if (auto* target = self.element(id)) {
      target->SetClass(Rml::String(name), is_set);
    }
  }

  auto show(this Ui& self, std::string_view id, bool is_visible) -> void { self.set_class(id, "hidden", !is_visible); }

  auto set_opacity(this Ui& self, std::string_view id, f32 opacity) -> void {
    self.set_property(id, "opacity", fmt::format("{:.2f}", glm::clamp(opacity, 0.0f, 1.0f)));
  }

  auto set_fill(this Ui& self, std::string_view id, f32 ratio) -> void {
    self.set_property(id, "width", fmt::format("{:.1f}%", glm::clamp(ratio, 0.0f, 1.0f) * 100.0f));
  }
};

static auto attach(HudView::Ui& ui, Scene& scene) -> bool {
  auto* context = scene.get_rml_context();
  if (context == nullptr) {
    return false;
  }

  if (ui.document != nullptr && ui.context == context) {
    return true;
  }

  load_ui_fonts();
  ui.context = context;
  ui.elements.clear();
  ui.written.clear();
  ui.is_shown = false;
  ui.document = context->LoadDocument(DOCUMENT_PATH);
  if (ui.document == nullptr) {
    OX_LOG_ERROR("Couldn't load the hud document {}", DOCUMENT_PATH);
    return false;
  }

  // pools for the things that move every frame: built once, then only their properties change
  auto indicators = std::string();
  for (usize i = 0; i < INDICATOR_POOL; i++) {
    indicators += fmt::format(R"(<div id="indicator-{}" class="indicator hidden"/>)", i);
  }

  ui.document->GetElementById("indicators")->SetInnerRML(indicators);

  auto tags = std::string();
  for (usize i = 0; i < TAG_POOL; i++) {
    tags += fmt::format(R"(<div id="tag-{}" class="tag hidden"/>)", i);
  }

  ui.document->GetElementById("tags")->SetInnerRML(tags);

  auto rail = std::string();
  for (usize i = 0; i < WEAPON_LABELS.size(); i++) {
    rail += fmt::format(
      R"(<div id="slot-{}" class="slot"><div class="slot-number">{}</div><div class="slot-name">{}</div></div>)",
      i,
      i + 1,
      WEAPON_LABELS[i]
    );
  }

  ui.document->GetElementById("rail")->SetInnerRML(rail);

  constexpr auto hit_angles = std::array{45, 135, 225, 315};
  for (usize i = 0; i < hit_angles.size(); i++) {
    auto* hit = ui.document->GetElementById(fmt::format("hit-{}", i + 1));
    hit->SetProperty("transform", fmt::format("rotate({}deg) translateX(13dp)", hit_angles[i]));
  }

  return true;
}

static auto update_crosshair(HudView::Ui& ui, const HudState& state, glm::vec2 size, f32 dp) -> void {
  const auto is_alive = !state.is_dead;
  ui.show("crosshair", is_alive);
  ui.show("hit-marker", is_alive);
  ui.show("protection", is_alive && state.protection > 0.0f);
  if (!is_alive) {
    return;
  }

  const auto center = size * 0.5f;
  const auto pixels_per_unit = size.y * 0.5f / std::tan(glm::radians(state.fov_degrees) * 0.5f);
  const auto gap = CROSS_GAP_DP * dp + std::tan(glm::radians(state.spread_degrees)) * pixels_per_unit;
  const auto length = CROSS_LENGTH_DP * dp;
  const auto half = dp;
  const auto px = [](f32 value) -> std::string { return fmt::format("{:.0f}px", value); };

  ui.set_property("cross-l", "left", px(center.x - gap - length));
  ui.set_property("cross-l", "top", px(center.y - half));
  ui.set_property("cross-r", "left", px(center.x + gap));
  ui.set_property("cross-r", "top", px(center.y - half));
  ui.set_property("cross-u", "left", px(center.x - half));
  ui.set_property("cross-u", "top", px(center.y - gap - length));
  ui.set_property("cross-d", "left", px(center.x - half));
  ui.set_property("cross-d", "top", px(center.y + gap));

  const auto hit_age = state.now - state.hit_marker_time;
  const auto hit_alpha = hit_age >= 0.0 && hit_age < HIT_MARKER_TIME
                           ? 1.0f - static_cast<f32>(hit_age / HIT_MARKER_TIME)
                           : 0.0f;
  ui.set_opacity("hit-marker", hit_alpha);
  ui.set_class("hit-marker", "kill", state.hit_kind == HitKind::Kill);
  ui.set_class("hit-marker", "blocked", state.hit_kind == HitKind::Blocked);
  ui.set_fill("protection-fill", state.protection);
}

static auto update_damage(HudView::Ui& ui, const HudState& state) -> void {
  ui.set_opacity("vignette", glm::clamp(state.damage_vignette, 0.0f, 1.0f) * 0.95f);

  auto slot = 0_sz;
  for (const auto& indicator : state.damage_indicators) {
    const auto alpha = glm::clamp(1.0f - indicator.age / INDICATOR_TIME, 0.0f, 1.0f);
    if (alpha <= 0.0f || slot >= INDICATOR_POOL) {
      continue;
    }

    const auto id = fmt::format("indicator-{}", slot);
    ui.show(id, true);
    ui.set_opacity(id, alpha);
    ui.set_property(
      id,
      "transform",
      fmt::format("rotate({:.1f}deg) translateY(-{:.0f}dp)", glm::degrees(indicator.angle), INDICATOR_RADIUS_DP)
    );
    slot++;
  }

  for (; slot < INDICATOR_POOL; slot++) {
    ui.show(fmt::format("indicator-{}", slot), false);
  }
}

static auto update_vitals(HudView::Ui& ui, const HudState& state) -> void {
  const auto ratio = glm::clamp(state.health / std::max(state.health_max, 1.0f), 0.0f, 1.0f);
  const auto is_low = ratio <= 0.35f;
  ui.set_markup("health-number", fmt::format("{}", static_cast<i32>(std::ceil(std::max(state.health, 0.0f)))));
  ui.set_class("health-number", "low", is_low);
  ui.set_class("health-fill", "low", is_low);
  ui.set_fill("health-fill", ratio);

  const auto has_armor = state.armor > 0.0f;
  ui.show("armor-block", has_armor);
  ui.show("armor-track", has_armor);
  ui.set_markup("armor-number", fmt::format("{}", static_cast<i32>(std::ceil(state.armor))));
  ui.set_fill("armor-fill", state.armor / 100.0f);
}

static auto update_armament(HudView::Ui& ui, const HudState& state) -> void {
  ui.set_markup("weapon-name", escape_rml(state.weapon_name));

  const auto has_drum = state.drum >= 0;
  const auto count = has_drum ? state.drum : (state.is_arena_weapon ? state.arena_ammo : state.ammo);
  const auto reserve = has_drum ? state.arena_ammo : state.reserve;
  const auto has_reserve = has_drum || !state.is_arena_weapon;
  ui.set_markup("ammo-number", fmt::format("{}", count));
  ui.set_class("ammo-number", "low", count <= (state.is_arena_weapon && !has_drum ? 3 : (has_drum ? 1 : 8)));
  ui.set_markup("ammo-reserve", has_reserve ? fmt::format("/ {}", reserve) : std::string());

  // one status line under the ammo: a reload, or the heat sink warming toward a vent
  auto label = std::string();
  auto fill = 0.0f;
  auto tone = std::string_view("reload");
  auto has_track = false;
  if (state.is_reloading) {
    label = "reloading";
    fill = state.reload_progress;
    has_track = true;
  } else if (state.heat >= 0.0f) {
    const auto heat = glm::clamp(state.heat, 0.0f, 1.0f);
    fill = heat;
    tone = state.is_overheated ? "overheat" : (heat > 0.7f ? "hot" : "cool");
    has_track = heat > 0.01f || state.is_venting;
    if (state.is_venting) {
      label = state.is_overheated ? std::string("overheated") : std::string(state.vent_label);
    }
  }

  ui.set_markup("status-label", escape_rml(label));
  ui.show("status-track", has_track);
  ui.set_fill("status-fill", fill);
  for (const auto name : {"reload", "cool", "hot", "overheat"}) {
    ui.set_class("status-fill", name, tone == name);
  }

  ui.set_property(
    "status-label",
    "color",
    tone == "overheat" ? "#ff1e38" : (tone == "hot" ? "#ff8c00" : (tone == "cool" ? "#78c8e6" : "#ffd45a"))
  );

  const auto toast_alpha = fade(state.now - state.ammo_toast_time, AMMO_TOAST_TIME, AMMO_TOAST_FADE);
  ui.set_markup("ammo-toast", fmt::format("+{} ammo", state.ammo_toast_amount));
  ui.set_opacity("ammo-toast", toast_alpha);

  const auto pickup_alpha = state.pickup_text.empty()
                              ? 0.0f
                              : fade(state.now - state.pickup_time, PICKUP_TOAST_TIME, PICKUP_TOAST_FADE);
  ui.set_markup("pickup-toast", escape_rml(state.pickup_text));
  ui.set_opacity("pickup-toast", pickup_alpha);

  for (usize i = 0; i < WEAPON_LABELS.size(); i++) {
    const auto id = fmt::format("slot-{}", i);
    ui.set_class(id, "owned", i < state.owned_weapons.size() && state.owned_weapons[i]);
    ui.set_class(id, "current", i == state.current_weapon);
  }

  const auto units = static_cast<i32>(std::lround(state.speed * SPEED_UNITS_PER_METER));
  ui.set_markup("speed", fmt::format("{} ups", units));
  ui.set_opacity("hint", fade(state.now, CONTROLS_HINT_TIME, CONTROLS_HINT_FADE));
}

static auto update_score(HudView::Ui& ui, const HudState& state) -> void {
  ui.set_markup("score-you", fmt::format("{}", state.player_score));
  if (state.is_free_for_all) {
    ui.set_markup("score-them-name", "leader");
    ui.set_markup("score-them", fmt::format("{}", state.leader_frags));
  } else {
    ui.set_markup("score-them-name", escape_rml(state.opponent_name));
    ui.set_markup("score-them", fmt::format("{}", state.bot_score));
  }

  auto sub = fmt::format("first to {}", state.score_limit);
  if (state.is_free_for_all && state.time_remaining >= 0.0f) {
    const auto seconds = static_cast<i32>(std::ceil(state.time_remaining));
    sub += fmt::format("   {}:{:02}", seconds / 60, seconds % 60);
  }

  ui.set_markup("score-sub", sub);
  ui.set_markup("ping", state.ping_ms > 0.0f ? fmt::format("ping {} ms", std::lround(state.ping_ms)) : std::string());
}

static auto update_feed(HudView::Ui& ui, const HudState& state) -> void {
  auto markup = std::string();
  auto shown = 0;
  for (auto it = state.kill_feed.rbegin(); it != state.kill_feed.rend() && shown < KILL_FEED_MAX; ++it) {
    const auto alpha = fade(state.now - it->time, KILL_FEED_TIME, KILL_FEED_FADE);
    if (alpha <= 0.0f) {
      continue;
    }

    markup += fmt::format(
      R"(<div class="feed-row{}" style="opacity: {:.2f};">{}</div>)",
      it->is_player_kill ? " mine" : "",
      alpha,
      escape_rml(it->text)
    );
    shown++;
  }

  ui.set_markup("feed", markup);
}

static auto update_tags(HudView::Ui& ui, const HudState& state) -> void {
  auto slot = 0_sz;
  for (const auto& tag : state.name_tags) {
    if (slot >= TAG_POOL) {
      break;
    }

    const auto id = fmt::format("tag-{}", slot);
    ui.show(id, true);
    ui.set_markup(id, escape_rml(tag.text));
    ui.set_property(id, "left", fmt::format("{:.2f}%", tag.x * 100.0f));
    ui.set_property(id, "top", fmt::format("{:.2f}%", tag.y * 100.0f));
    ui.set_opacity(id, tag.alpha);
    slot++;
  }

  for (; slot < TAG_POOL; slot++) {
    ui.show(fmt::format("tag-{}", slot), false);
  }
}

static auto update_banners(HudView::Ui& ui, const HudState& state) -> void {
  ui.show("round-over", state.is_round_over);
  ui.show("death", state.is_dead && !state.is_round_over);
  if (state.is_round_over) {
    ui.set_class("round-over", "victory", state.is_victory);
    ui.set_class("round-over", "defeat", !state.is_victory);
    ui.set_markup("round-title", state.is_victory ? "Victory" : "Defeat");
    ui.set_markup(
      "round-result",
      state.is_free_for_all ? fmt::format("{} prevails", escape_rml(state.winner_name))
                            : fmt::format("{}  /  {}", state.player_score, state.bot_score)
    );
    ui.set_markup("round-prompt", escape_rml(state.round_over_prompt));
  }

  if (state.is_dead) {
    ui.set_markup("death-text", fmt::format("rising in {}", static_cast<i32>(std::ceil(state.respawn_remaining))));
  }

  const auto is_board = state.is_scoreboard_shown && !state.scoreboard.empty();
  ui.show("board", is_board);
  if (!is_board) {
    return;
  }

  auto rows = std::string(
    R"(<div class="board-row head"><div class="c-rank">#</div><div class="c-name">bearer</div>)"
    R"(<div class="c-num">frags</div><div class="c-num">deaths</div><div class="c-num">ping</div></div>)"
  );
  auto rank = 1;
  for (const auto& row : state.scoreboard) {
    rows += fmt::format(
      R"(<div class="board-row{}"><div class="c-rank">{}</div><div class="c-name">{}</div>)"
      R"(<div class="c-num">{}</div><div class="c-num">{}</div><div class="c-num">{}</div></div>)",
      row.is_local ? " me" : "",
      rank,
      escape_rml(row.name),
      row.frags,
      row.deaths,
      row.ping_ms
    );
    rank++;
  }

  ui.set_markup("board-rows", rows);
}

HudView::HudView() : ui(std::make_unique<Ui>()) {}
HudView::HudView(HudView&&) noexcept = default;
auto HudView::operator=(HudView&&) noexcept -> HudView& = default;
HudView::~HudView() = default;

auto HudView::release(this HudView& self) -> void {
  self.ui->context = nullptr;
  self.ui->document = nullptr;
  self.ui->elements.clear();
  self.ui->written.clear();
  self.ui->is_shown = false;
}

auto HudView::update(this HudView& self, Scene& scene, const HudState& state, bool is_visible) -> void {
  auto& ui = *self.ui;
  if (!attach(ui, scene)) {
    return;
  }

  if (is_visible != ui.is_shown) {
    if (is_visible) {
      ui.document->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
    } else {
      ui.document->Hide();
    }

    ui.is_shown = is_visible;
  }

  if (!is_visible) {
    return;
  }

  const auto dims = ui.context->GetDimensions();
  const auto size = glm::vec2(static_cast<f32>(dims.x), static_cast<f32>(dims.y));
  if (size.x < 1.0f || size.y < 1.0f) {
    return;
  }

  const auto dp = ui.context->GetDensityIndependentPixelRatio();
  update_damage(ui, state);
  update_crosshair(ui, state, size, dp);
  update_vitals(ui, state);
  update_armament(ui, state);
  update_score(ui, state);
  update_feed(ui, state);
  update_tags(ui, state);
  update_banners(ui, state);
}
} // namespace ox::shooter
