#include "Shooter/MainMenu.hpp"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Elements/ElementFormControl.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <fmt/format.h>
#include <fstream>
#include <glm/common.hpp>
#include <string>

#include "Core/Input.hpp"
#include "Scene/Scene.hpp"
#include "Utils/Log.hpp"

namespace ox::shooter {
constexpr auto NO_SCREEN = static_cast<MenuScreen>(0xff);
constexpr auto DEFAULT_ADDRESS = std::string_view("192.168.1.");
constexpr auto DOCUMENT_PATH = "assets_dir/UI/menu.rml";
constexpr auto FONT_PATHS = std::array{
  "assets_dir/UI/fonts/FiraSans-Regular.ttf",
  "assets_dir/UI/fonts/FiraSans-Bold.ttf",
  "assets_dir/UI/fonts/FiraMono-Regular.ttf",
};

constexpr auto SCREEN_IDS = std::array{
  "screen_main",
  "screen_host_setup",
  "screen_hosting",
  "screen_join",
  "screen_connecting",
  "screen_lobby",
  "screen_pause",
  "screen_error",
};

static auto trim(std::string_view text) -> std::string_view {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }

  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
    text.remove_suffix(1);
  }

  return text;
}

static auto is_plain_text(std::string_view text) -> bool {
  return std::ranges::all_of(text, [](char c) { return c >= 32 && c <= 126; });
}

template <usize N>
static auto set_text(std::array<char, N>& buffer, std::string_view text) -> void {
  buffer.fill('\0');
  const auto length = std::min(text.size(), buffer.size() - 1);
  std::memcpy(buffer.data(), text.data(), length);
}

template <usize N>
static auto text_of(const std::array<char, N>& buffer) -> std::string_view {
  return {buffer.data(), strnlen(buffer.data(), buffer.size())};
}

static auto parse_int(std::string_view text) -> option<i32> {
  text = trim(text);
  auto value = 0_i32;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
    return nullopt;
  }

  return value;
}

static auto parse_float(std::string_view text) -> option<f32> {
  text = trim(text);
  auto value = 0.0f;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || !std::isfinite(value)) {
    return nullopt;
  }

  return value;
}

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

struct PendingChange {
  std::string id = {};
  std::string value = {};
};

struct MainMenu::Ui : Rml::EventListener {
  Rml::Context* context = nullptr;
  Rml::ElementDocument* document = nullptr;
  std::vector<std::string> clicks = {};
  std::vector<PendingChange> changes = {};
  // the last markup written into each dynamic element, so a frame that changes nothing touches no layout
  std::vector<std::pair<std::string, std::string>> written = {};
  option<KeyAction> listening = nullopt;
  option<KeyAction> swapped = nullopt;
  // the codex and screens shown last frame, to push values into the form only when a screen appears
  MenuScreen shown_screen = NO_SCREEN;
  bool was_open = false;
  bool was_in_match = false;
  bool is_escape_consumed = false;

  auto ProcessEvent(Rml::Event& event) -> void override {
    auto* target = event.GetTargetElement();
    if (target == nullptr) {
      return;
    }

    if (event.GetId() == Rml::EventId::Click) {
      for (auto* element = target; element != nullptr; element = element->GetParentNode()) {
        if (element->HasAttribute("action")) {
          if (!element->IsClassSet("disabled")) {
            this->clicks.emplace_back(element->GetAttribute<Rml::String>("action", ""));
          }

          return;
        }
      }

      return;
    }

    if (event.GetId() == Rml::EventId::Change) {
      auto value = event.GetParameter<Rml::String>("value", "");
      if (target->GetTagName() == "input" && target->GetAttribute<Rml::String>("type", "") == "checkbox") {
        value = target->HasAttribute("checked") ? "1" : "0";
      }

      this->changes.push_back({.id = target->GetId(), .value = std::move(value)});
    }
  }

  auto element(this const Ui& self, std::string_view id) -> Rml::Element* {
    return self.document != nullptr ? self.document->GetElementById(Rml::String(id)) : nullptr;
  }

  auto set_markup(this Ui& self, std::string_view id, std::string_view markup) -> void {
    auto it = std::ranges::find_if(self.written, [id](const auto& entry) { return entry.first == id; });
    if (it != self.written.end() && it->second == markup) {
      return;
    }

    if (auto* target = self.element(id)) {
      target->SetInnerRML(Rml::String(markup));
    }

    if (it == self.written.end()) {
      self.written.emplace_back(std::string(id), std::string(markup));
    } else {
      it->second = std::string(markup);
    }
  }

  auto set_class(this const Ui& self, std::string_view id, std::string_view name, bool is_set) -> void {
    if (auto* target = self.element(id)) {
      target->SetClass(Rml::String(name), is_set);
    }
  }

  auto set_value(this const Ui& self, std::string_view id, std::string_view value) -> void {
    if (auto* control = rmlui_dynamic_cast<Rml::ElementFormControl*>(self.element(id))) {
      control->SetValue(Rml::String(value));
    }
  }

  auto value(this const Ui& self, std::string_view id) -> std::string {
    if (auto* control = rmlui_dynamic_cast<Rml::ElementFormControl*>(self.element(id))) {
      return control->GetValue();
    }

    return {};
  }

  auto set_checked(this const Ui& self, std::string_view id, bool is_checked) -> void {
    auto* target = self.element(id);
    if (target == nullptr) {
      return;
    }

    if (is_checked) {
      target->SetAttribute("checked", "");
    } else {
      target->RemoveAttribute("checked");
    }
  }
};

auto load_ui_fonts() -> void {
  static auto is_loaded = false;
  if (is_loaded) {
    return;
  }

  is_loaded = true;
  for (const auto* path : FONT_PATHS) {
    if (!Rml::LoadFontFace(path)) {
      OX_LOG_WARN("Couldn't load the menu font {}", path);
    }
  }
}

MainMenu::MainMenu() : ui(std::make_unique<Ui>()) {}
MainMenu::MainMenu(MainMenu&&) noexcept = default;
auto MainMenu::operator=(MainMenu&&) noexcept -> MainMenu& = default;
MainMenu::~MainMenu() = default;

auto MainMenu::load(this MainMenu& self, std::string_view path) -> void {
  self.settings_path = std::string(path);
  set_text(self.address, DEFAULT_ADDRESS);
  set_text(self.name, "Player");
  self.port = LAN_DEFAULT_PORT;

  auto file = std::ifstream(self.settings_path);
  if (!file) {
    return;
  }

  // address, port, map, name, game type, max players, frag limit, time limit. Files from older builds end early
  auto lines = std::array<std::string, 8>{};
  for (auto& line : lines) {
    std::getline(file, line);
  }

  const auto stored_address = trim(lines[0]);
  if (!stored_address.empty() && stored_address.size() < self.address.size() && is_plain_text(stored_address)) {
    set_text(self.address, stored_address);
  }

  const auto stored_port = parse_int(lines[1]);
  if (stored_port.has_value() && *stored_port >= 1 && *stored_port <= 65535) {
    self.port = *stored_port;
  }

  const auto stored_map = parse_int(lines[2]);
  if (stored_map.has_value() && *stored_map >= 0 && *stored_map < static_cast<i32>(GAME_MAP_COUNT)) {
    self.map = static_cast<GameMap>(*stored_map);
  }

  const auto stored_name = trim(lines[3]);
  if (!stored_name.empty() && stored_name.size() < self.name.size() && is_plain_text(stored_name)) {
    set_text(self.name, stored_name);
  }

  const auto stored_type = parse_int(lines[4]);
  if (stored_type.has_value() && (*stored_type == 0 || *stored_type == 1)) {
    self.game_type = static_cast<GameType>(*stored_type);
  }

  const auto stored_players = parse_int(lines[5]);
  if (stored_players.has_value()) {
    self.max_players = std::clamp(*stored_players, 2, static_cast<i32>(LAN_MAX_PLAYERS));
  }

  const auto stored_frags = parse_int(lines[6]);
  if (stored_frags.has_value()) {
    self.frag_limit = std::clamp(*stored_frags, 1, 200);
  }

  const auto stored_time = parse_int(lines[7]);
  if (stored_time.has_value()) {
    self.time_limit_minutes = std::clamp(*stored_time, 0, 120);
  }
}

auto MainMenu::player_name(this const MainMenu& self) -> std::string_view {
  const auto text = trim(text_of(self.name));
  return text.empty() ? std::string_view("Player") : text;
}

auto game_map_name(GameMap map) -> std::string_view {
  switch (map) {
    case GameMap::SolarCrypt: return "Solar Crypt";
    case GameMap::HellsGate : return "Hell's Gate";
  }

  return "";
}

auto MainMenu::save(this const MainMenu& self) -> void {
  if (self.settings_path.empty()) {
    return;
  }

  auto file = std::ofstream(self.settings_path, std::ios::trunc);
  if (!file) {
    OX_LOG_WARN("Couldn't save menu settings to {}", self.settings_path);
    return;
  }

  file << self.join_address() << "\n" << self.port << "\n" << static_cast<i32>(self.map) << "\n"
       << self.player_name() << "\n" << static_cast<i32>(self.game_type) << "\n" << self.max_players << "\n"
       << self.frag_limit << "\n" << self.time_limit_minutes << "\n";
}

auto MainMenu::join_address(this const MainMenu& self) -> std::string_view { return trim(text_of(self.address)); }

auto MainMenu::is_settings_open(this const MainMenu& self) -> bool {
  return self.is_open && self.screen == MenuScreen::Settings;
}

auto MainMenu::is_capturing_key(this const MainMenu& self) -> bool {
  return self.is_settings_open() && self.ui->listening.has_value();
}

auto MainMenu::has_consumed_escape(this const MainMenu& self) -> bool { return self.ui->is_escape_consumed; }

auto MainMenu::release(this MainMenu& self) -> void {
  self.ui->context = nullptr;
  self.ui->document = nullptr;
  self.ui->written.clear();
  self.ui->listening = nullopt;
  self.ui->shown_screen = NO_SCREEN;
  self.ui->was_open = false;
}

static auto attach(MainMenu::Ui& ui, Scene& scene) -> bool {
  auto* context = scene.get_rml_context();
  if (context == nullptr) {
    return false;
  }

  if (ui.document != nullptr && ui.context == context) {
    return true;
  }

  load_ui_fonts();
  ui.context = context;
  ui.document = context->LoadDocument(DOCUMENT_PATH);
  ui.written.clear();
  ui.shown_screen = NO_SCREEN;
  ui.was_open = false;
  if (ui.document == nullptr) {
    OX_LOG_ERROR("Couldn't load the menu document {}", DOCUMENT_PATH);
    return false;
  }

  ui.document->AddEventListener(Rml::EventId::Click, &ui);
  ui.document->AddEventListener(Rml::EventId::Change, &ui);
  return true;
}

static auto build_binds(MainMenu::Ui& ui, const GameSettings& settings) -> void {
  auto markup = std::string();
  for (usize i = 0; i < KEY_ACTION_COUNT; i++) {
    const auto action = static_cast<KeyAction>(i);
    const auto is_listening = ui.listening == action;
    const auto is_swapped = ui.swapped == action;
    const auto key_text = is_listening ? std::string("press a key") : scan_code_label(settings.keys.get(action));
    markup += fmt::format(
      R"(<div class="bind"><div class="bind-label">{}</div><div class="key{}{}" action="bind:{}">{}</div></div>)",
      key_action_label(action),
      is_listening ? " listening" : "",
      is_swapped ? " swapped" : "",
      i,
      escape_rml(key_text)
    );
  }

  ui.set_markup("binds", markup);
}

static auto push_settings(MainMenu::Ui& ui, const GameSettings& settings) -> void {
  ui.set_value("fov_slider", fmt::format("{}", settings.horizontal_fov_degrees));
  ui.set_value("sens_slider", fmt::format("{:.2f}", settings.sensitivity));
  ui.set_value("master_slider", fmt::format("{}", settings.master_volume));
  ui.set_value("sfx_slider", fmt::format("{}", settings.sfx_volume));
  ui.set_checked("hits_check", settings.is_hit_sounds_enabled);
}

static auto show_settings_values(MainMenu::Ui& ui, const GameSettings& settings) -> void {
  ui.set_markup("fov_value", fmt::format("{:.0f}\xC2\xB0", settings.horizontal_fov_degrees));
  ui.set_markup("sens_value", fmt::format("{:.2f}", settings.sensitivity));
  ui.set_markup("master_value", fmt::format("{}", settings.master_volume));
  ui.set_markup("sfx_value", fmt::format("{}", settings.sfx_volume));
  build_binds(ui, settings);
}

static auto push_form(MainMenu::Ui& ui, const MainMenu& menu) -> void {
  ui.set_value("name_input", text_of(menu.name));
  ui.set_value("address_input", text_of(menu.address));
  ui.set_value("join_port_input", fmt::format("{}", menu.port));
  ui.set_value("host_port_input", fmt::format("{}", menu.port));
  ui.set_value("players_slider", fmt::format("{}", menu.max_players));
  ui.set_value("frags_slider", fmt::format("{}", menu.frag_limit));
  ui.set_value("time_slider", fmt::format("{}", menu.time_limit_minutes));
}

static auto pull_form(MainMenu::Ui& ui, MainMenu& menu, MenuScreen screen) -> void {
  const auto read_text = [&ui](std::string_view id) -> option<std::string> {
    return ui.element(id) != nullptr ? option<std::string>(ui.value(id)) : nullopt;
  };

  if (screen == MenuScreen::Main) {
    if (const auto typed = read_text("name_input"); typed.has_value() && is_plain_text(*typed)) {
      set_text(menu.name, trim(*typed));
    }
  }

  if (screen == MenuScreen::Join) {
    if (const auto typed = read_text("address_input"); typed.has_value() && is_plain_text(*typed)) {
      set_text(menu.address, trim(*typed));
    }
  }

  const auto port_id = screen == MenuScreen::Join ? "join_port_input" : "host_port_input";
  if (screen == MenuScreen::Join || screen == MenuScreen::HostSetup) {
    if (const auto typed = read_text(port_id); typed.has_value()) {
      if (const auto parsed = parse_int(*typed); parsed.has_value()) {
        menu.port = std::clamp(*parsed, 1, 65535);
      }
    }
  }
}

static auto poll_key_capture(MainMenu::Ui& ui, GameSettings& settings, const Input& input) -> bool {
  if (!ui.listening.has_value()) {
    return false;
  }

  if (input.get_key_pressed(ScanCode::Escape)) {
    ui.listening = nullopt;
    ui.is_escape_consumed = true;
    return false;
  }

  for (auto code = 4_u32; code < static_cast<u32>(ScanCode::Count); code++) {
    const auto key = static_cast<ScanCode>(code);
    if (!is_bindable(key) || !input.get_key_pressed(key)) {
      continue;
    }

    ui.swapped = settings.keys.assign(*ui.listening, key);
    ui.listening = nullopt;
    return true;
  }

  return false;
}

auto MainMenu::update(this MainMenu& self, Scene& scene, const Input& input, const MenuView& view) -> MenuAction {
  auto& ui = *self.ui;
  ui.is_escape_consumed = false;
  if (!attach(ui, scene)) {
    return MenuAction::None;
  }

  const auto is_waiting_screen = self.screen == MenuScreen::Hosting || self.screen == MenuScreen::Connecting ||
                                 self.screen == MenuScreen::Lobby;
  const auto is_dead_link = view.status == LanStatus::Failed || view.status == LanStatus::Disconnected;
  if ((is_waiting_screen || self.screen == MenuScreen::Pause) && is_dead_link) {
    self.screen = MenuScreen::Error;
  }

  auto action = MenuAction::None;
  const auto previous_screen = self.screen;
  auto settings_changed = false;

  if (self.is_open && self.settings != nullptr && self.screen == MenuScreen::Settings) {
    settings_changed = poll_key_capture(ui, *self.settings, input) || settings_changed;
    if (!ui.is_escape_consumed && !ui.listening.has_value() && input.get_key_pressed(ScanCode::Escape)) {
      ui.is_escape_consumed = true;
      self.screen = self.settings_return;
      self.settings->save();
    }
  }

  for (const auto& change : ui.changes) {
    if (self.settings == nullptr) {
      break;
    }

    auto& settings = *self.settings;
    const auto number = parse_float(change.value);
    if (change.id == "fov_slider" && number.has_value()) {
      settings.horizontal_fov_degrees = glm::clamp(*number, GameSettings::FOV_MIN, GameSettings::FOV_MAX);
      settings_changed = true;
    } else if (change.id == "sens_slider" && number.has_value()) {
      settings.sensitivity = glm::clamp(*number, GameSettings::SENSITIVITY_MIN, GameSettings::SENSITIVITY_MAX);
      settings_changed = true;
    } else if (change.id == "master_slider" && number.has_value()) {
      settings.master_volume = std::clamp(static_cast<i32>(std::lround(*number)), 0, 100);
      settings_changed = true;
    } else if (change.id == "sfx_slider" && number.has_value()) {
      settings.sfx_volume = std::clamp(static_cast<i32>(std::lround(*number)), 0, 100);
      settings_changed = true;
    } else if (change.id == "hits_check") {
      settings.is_hit_sounds_enabled = change.value == "1";
      settings_changed = true;
    } else if (change.id == "players_slider" && number.has_value()) {
      self.max_players = std::clamp(static_cast<i32>(std::lround(*number)), 2, static_cast<i32>(LAN_MAX_PLAYERS));
    } else if (change.id == "frags_slider" && number.has_value()) {
      self.frag_limit = std::clamp(static_cast<i32>(std::lround(*number)), 1, 100);
    } else if (change.id == "time_slider" && number.has_value()) {
      self.time_limit_minutes = std::clamp(static_cast<i32>(std::lround(*number)), 0, 60);
    }
  }

  ui.changes.clear();

  for (const auto& click : ui.clicks) {
    pull_form(ui, self, self.screen);

    if (click.starts_with("bind:")) {
      if (const auto index = parse_int(std::string_view(click).substr(5));
          index.has_value() && *index >= 0 && *index < static_cast<i32>(KEY_ACTION_COUNT)) {
        ui.listening = static_cast<KeyAction>(*index);
        ui.swapped = nullopt;
      }
    } else if (click == "map_solar" && self.map != GameMap::SolarCrypt) {
      self.map = GameMap::SolarCrypt;
      action = MenuAction::MapChanged;
    } else if (click == "map_hell" && self.map != GameMap::HellsGate && self.is_hells_gate_available) {
      self.map = GameMap::HellsGate;
      action = MenuAction::MapChanged;
    } else if (click == "play_bot") {
      self.save();
      action = MenuAction::PlayBot;
    } else if (click == "host_setup") {
      self.screen = MenuScreen::HostSetup;
    } else if (click == "join_screen") {
      self.screen = MenuScreen::Join;
    } else if (click == "settings") {
      self.settings_return = self.screen;
      self.screen = MenuScreen::Settings;
      ui.listening = nullopt;
      ui.swapped = nullopt;
    } else if (click == "quit") {
      action = MenuAction::Quit;
    } else if (click == "game_duel") {
      self.game_type = GameType::Duel;
    } else if (click == "game_ffa") {
      self.game_type = GameType::FreeForAll;
    } else if (click == "start_host") {
      self.save();
      self.local_addresses = local_ipv4_addresses();
      self.screen = MenuScreen::Hosting;
      action = MenuAction::Host;
    } else if (click == "back") {
      self.screen = MenuScreen::Main;
    } else if (click == "start_match" && view.can_start) {
      action = MenuAction::StartMatch;
    } else if (click == "cancel_host") {
      action = MenuAction::Cancel;
      self.screen = MenuScreen::Main;
    } else if (click == "connect" && !self.join_address().empty()) {
      self.save();
      self.screen = MenuScreen::Connecting;
      action = MenuAction::Join;
    } else if (click == "cancel_join" || click == "leave_lobby") {
      action = MenuAction::Cancel;
      self.screen = MenuScreen::Join;
    } else if (click == "resume") {
      action = MenuAction::Resume;
    } else if (click == "leave_match") {
      action = MenuAction::LeaveMatch;
    } else if (click == "error_back") {
      self.screen = MenuScreen::Main;
      action = MenuAction::Cancel;
    } else if (click == "reset_settings" && self.settings != nullptr) {
      self.settings->reset_to_defaults();
      self.settings->save();
      push_settings(ui, *self.settings);
      ui.listening = nullopt;
      ui.swapped = nullopt;
      settings_changed = true;
    } else if (click == "close_settings") {
      ui.listening = nullopt;
      self.screen = self.settings_return;
      if (self.settings != nullptr) {
        self.settings->save();
      }
    }
  }

  ui.clicks.clear();

  // the name is read every frame so the game always launches with what is typed
  if (self.screen == MenuScreen::Main && previous_screen == MenuScreen::Main) {
    pull_form(ui, self, MenuScreen::Main);
  }

  if (settings_changed && action == MenuAction::None) {
    action = MenuAction::SettingsChanged;
  }

  // visibility: the whole document follows `is_open`, one screen shows in the column and the codex floats beside it
  if (self.is_open != ui.was_open) {
    if (self.is_open) {
      ui.document->Show(Rml::ModalFlag::None, Rml::FocusFlag::None);
    } else {
      ui.document->Hide();
    }

    ui.was_open = self.is_open;
  }

  if (view.is_in_match != ui.was_in_match) {
    ui.document->SetClass("in-match", view.is_in_match);
    ui.was_in_match = view.is_in_match;
  }

  if (!self.is_open) {
    return action;
  }

  const auto is_codex = self.screen == MenuScreen::Settings;
  const auto column_screen = is_codex ? self.settings_return : self.screen;
  if (self.screen != ui.shown_screen) {
    for (usize i = 0; i < SCREEN_IDS.size(); i++) {
      ui.set_class(SCREEN_IDS[i], "shown", static_cast<MenuScreen>(i) == column_screen);
    }

    ui.set_class("codex", "shown", is_codex);
    push_form(ui, self);
    if (is_codex && self.settings != nullptr) {
      push_settings(ui, *self.settings);
    }

    ui.shown_screen = self.screen;
  }

  // per screen dynamic text
  ui.set_class("card_solar", "selected", self.map == GameMap::SolarCrypt);
  ui.set_class("card_hell", "selected", self.map == GameMap::HellsGate);
  ui.set_class("card_hell", "disabled", !self.is_hells_gate_available);
  ui.set_markup("card_hell_sub", self.is_hells_gate_available ? "rusted descent" : "map file missing");

  ui.set_class("toggle_duel", "selected", self.game_type == GameType::Duel);
  ui.set_class("toggle_ffa", "selected", self.game_type == GameType::FreeForAll);
  ui.set_class("ffa_options", "screen", self.game_type == GameType::Duel);
  ui.set_class("duel_note", "screen", self.game_type == GameType::FreeForAll);
  ui.set_markup("players_value", fmt::format("{}", self.max_players));
  ui.set_markup("frags_value", fmt::format("{}", self.frag_limit));
  ui.set_markup("time_value", self.time_limit_minutes == 0 ? "none" : fmt::format("{}m", self.time_limit_minutes));

  if (self.screen == MenuScreen::Hosting) {
    ui.set_markup("hosting_status", view.can_start ? "The gate is open" : "Waiting for bearers");
    auto addresses = std::string();
    for (const auto& local : self.local_addresses) {
      addresses += fmt::format("{}:{}<br/>", escape_rml(local), view.port);
    }

    ui.set_markup("hosting_addresses", addresses.empty() ? "<span class=\"dim\">no network adapter found</span>" : addresses);

    auto players = std::string();
    for (const auto& player : view.players) {
      const auto ping = player.is_host ? std::string() : fmt::format("  <span class=\"dim\">{} ms</span>", static_cast<i32>(player.ping_ms + 0.5f));
      players += fmt::format("{}{}{}<br/>", escape_rml(player.name), player.is_host ? " <span class=\"dim\">(you)</span>" : "", ping);
    }

    ui.set_markup("hosting_players", players);
    ui.set_class("start_match_item", "disabled", !view.can_start);
  }

  if (self.screen == MenuScreen::Lobby) {
    auto players = std::string();
    for (const auto& player : view.players) {
      players += fmt::format("{}{}<br/>", escape_rml(player.name), player.is_host ? " <span class=\"dim\">(host)</span>" : "");
    }

    ui.set_markup("lobby_players", players);
  }

  if (self.screen == MenuScreen::Connecting) {
    const auto dots = static_cast<usize>(view.now * 2.5) % 4;
    ui.set_markup("connecting_text", fmt::format("Reaching {}{}", escape_rml(self.join_address()), std::string(dots, '.')));
  }

  if (self.screen == MenuScreen::Pause) {
    ui.set_markup("pause_ping", view.is_lan_match ? fmt::format("ping {} ms", static_cast<i32>(view.ping_ms + 0.5f)) : "");
  }

  if (self.screen == MenuScreen::Error) {
    ui.set_markup("error_text", escape_rml(view.error.empty() ? std::string_view("Something went wrong") : view.error));
  }

  if (is_codex && self.settings != nullptr) {
    show_settings_values(ui, *self.settings);
  }

  return action;
}
} // namespace ox::shooter
