#pragma once

#include <array>
#include <string>
#include <string_view>

#include "Core/Keycodes.hpp"
#include "Core/Option.hpp"
#include "Core/Types.hpp"

namespace ox::shooter {
enum class KeyAction : u8 {
  MoveForward,
  MoveBack,
  MoveLeft,
  MoveRight,
  Jump,
  Reload,
  Weapon1,
  Weapon2,
  Weapon3,
  Weapon4,
  Weapon5,
  Weapon6,
  Weapon7,
  Scoreboard,
  CycleChampion,
  Count,
};

constexpr auto KEY_ACTION_COUNT = static_cast<usize>(KeyAction::Count);

auto key_action_label(KeyAction action) -> std::string_view;
auto key_action_id(KeyAction action) -> std::string_view;
auto scan_code_label(ScanCode key) -> std::string;
// escape is fixed for pause and closing menus, so it can't be bound
auto is_bindable(ScanCode key) -> bool;

struct KeyBindings {
  std::array<ScanCode, KEY_ACTION_COUNT> keys = {};

  KeyBindings();

  auto get(this const KeyBindings& self, KeyAction action) -> ScanCode;
  auto reset(this KeyBindings& self) -> void;
  // gives `action` the key, the action that held it takes the key `action` had. Returns that action
  auto assign(this KeyBindings& self, KeyAction action, ScanCode key) -> option<KeyAction>;
};

struct GameSettings {
  constexpr static auto FOV_MIN = 90.0f;
  constexpr static auto FOV_MAX = 120.0f;
  constexpr static auto FOV_DEFAULT = 110.0f;
  constexpr static auto SENSITIVITY_MIN = 0.1f;
  constexpr static auto SENSITIVITY_MAX = 3.0f;

  f32 horizontal_fov_degrees = FOV_DEFAULT;
  f32 sensitivity = 1.0f;
  i32 master_volume = 100;
  i32 sfx_volume = 100;
  bool is_hit_sounds_enabled = true;
  KeyBindings keys = {};
  std::string path = {};

  auto load(this GameSettings& self, std::string_view file_path) -> void;
  auto save(this const GameSettings& self) -> void;
  auto reset_to_defaults(this GameSettings& self) -> void;
  auto vertical_fov_degrees(this const GameSettings& self, f32 aspect) -> f32;
};
} // namespace ox::shooter
