#pragma once

#include <array>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Types.hpp"
#include "Shooter/LanSession.hpp"
#include "Shooter/Settings.hpp"

namespace ox {
class Input;
class Scene;
} // namespace ox

namespace ox::shooter {
enum class GameMap : u8 { SolarCrypt, HellsGate };

constexpr auto GAME_MAP_COUNT = 2_sz;

auto game_map_name(GameMap map) -> std::string_view;
// the faces every RmlUi document of the game uses, loaded once
auto load_ui_fonts() -> void;

// MapChanged: the selector on the main screen picked another map, the game rebuilds the world behind the menu.
// StartMatch: the host pressed "Start match" in the lobby of a free for all
// SettingsChanged: something in the codex moved, the game applies `GameSettings` again
enum class MenuAction : u8 {
  None,
  PlayBot,
  Host,
  Join,
  Cancel,
  Resume,
  LeaveMatch,
  Quit,
  MapChanged,
  StartMatch,
  SettingsChanged,
};

enum class MenuScreen : u8 {
  // start screen: name, map, Play vs Bot / Host LAN / Join LAN / Settings / Quit
  Main,
  // game type, player, frag and time limits of the match about to be hosted
  HostSetup,
  // host is listening, shows local IPs, the port and who joined, Start match / Cancel
  Hosting,
  // join form: address + port, Connect / Back
  Join,
  // client is connecting, Cancel
  Connecting,
  // client is in, the host has not started the match yet
  Lobby,
  // Esc during a match: Resume / Settings / Leave match / Quit
  Pause,
  // connection failed or the peer left: shows the error, Back
  Error,
  // the codex, over whichever screen opened it
  Settings,
};

struct LobbyPlayer {
  std::string_view name = {};
  f32 ping_ms = 0.0f;
  bool is_host = false;
};

// what the menu needs from the game to draw the current screen
struct MenuView {
  LanStatus status = LanStatus::Idle;
  std::string_view error = {};
  u16 port = LAN_DEFAULT_PORT;
  bool is_in_match = false;
  bool is_lan_match = false;
  f32 ping_ms = 0.0f;
  // the connected players of the hosted or joined match, the local one included
  std::span<const LobbyPlayer> players = {};
  // the host of a free for all that has not started yet
  bool can_start = false;
  f64 now = 0.0;
};

// the RmlUi menu, one document in the scene's context. The settings typed in persist in `settings_path`, the codex
// writes straight into `settings` and reports SettingsChanged
struct MainMenu {
  struct Ui;

  MenuScreen screen = MenuScreen::Main;
  // the screen the codex goes back to
  MenuScreen settings_return = MenuScreen::Main;
  bool is_open = true;
  std::array<char, 64> address = {};
  std::array<char, LAN_NAME_LENGTH> name = {};
  i32 port = LAN_DEFAULT_PORT;
  GameMap map = GameMap::SolarCrypt;
  GameType game_type = GameType::Duel;
  // free for all settings, a duel is always 2 players to 10 frags without a time limit
  i32 max_players = 8;
  i32 frag_limit = 20;
  i32 time_limit_minutes = 10;
  // set by the game, the map file may not be next to the executable
  bool is_hells_gate_available = false;
  std::vector<std::string> local_addresses = {};
  std::string settings_path = {};
  GameSettings* settings = nullptr;
  std::unique_ptr<Ui> ui;

  MainMenu();
  MainMenu(MainMenu&&) noexcept;
  auto operator=(MainMenu&&) noexcept -> MainMenu&;
  ~MainMenu();

  // reads the remembered settings, `path` is a file next to the executable
  auto load(this MainMenu& self, std::string_view path) -> void;
  auto save(this const MainMenu& self) -> void;

  // loads the document into `scene` when it isn't there yet, syncs it to the current screen and returns what the
  // player did since the last call. Escape is consumed here while the codex is open
  auto update(this MainMenu& self, Scene& scene, const Input& input, const MenuView& view) -> MenuAction;
  // forgets the document without touching it, call before the scene that owns it is destroyed
  auto release(this MainMenu& self) -> void;
  auto is_settings_open(this const MainMenu& self) -> bool;
  // the last update used escape to cancel a rebind or close the codex, so it must not also toggle the pause menu
  auto has_consumed_escape(this const MainMenu& self) -> bool;
  // true while a key binding waits for its key, gameplay ignores the keyboard meanwhile
  auto is_capturing_key(this const MainMenu& self) -> bool;
  // the address as typed, trimmed
  auto join_address(this const MainMenu& self) -> std::string_view;
  // the player name as typed, trimmed, never empty
  auto player_name(this const MainMenu& self) -> std::string_view;
};
} // namespace ox::shooter
