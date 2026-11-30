#include "Shooter/Settings.hpp"

#include <SDL3/SDL_keyboard.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <fstream>
#include <glm/common.hpp>
#include <glm/trigonometric.hpp>

#include "Utils/Log.hpp"

namespace ox::shooter {
constexpr auto FIRST_SCAN_CODE = 4_u32;
constexpr auto LAST_SCAN_CODE = 511_u32;

static auto default_key(KeyAction action) -> ScanCode {
  switch (action) {
    case KeyAction::MoveForward  : return ScanCode::W;
    case KeyAction::MoveBack     : return ScanCode::S;
    case KeyAction::MoveLeft     : return ScanCode::A;
    case KeyAction::MoveRight    : return ScanCode::D;
    case KeyAction::Jump         : return ScanCode::Space;
    case KeyAction::Reload       : return ScanCode::R;
    case KeyAction::Weapon1      : return ScanCode::One;
    case KeyAction::Weapon2      : return ScanCode::Two;
    case KeyAction::Weapon3      : return ScanCode::Three;
    case KeyAction::Weapon4      : return ScanCode::Four;
    case KeyAction::Weapon5      : return ScanCode::Five;
    case KeyAction::Weapon6      : return ScanCode::Six;
    case KeyAction::Weapon7      : return ScanCode::Seven;
    case KeyAction::Scoreboard   : return ScanCode::Tab;
    case KeyAction::CycleChampion: return ScanCode::C;
    case KeyAction::Count        : break;
  }

  return ScanCode::Unknown;
}

static auto trim(std::string_view text) -> std::string_view {
  constexpr auto blanks = std::string_view(" \t\r\n");
  const auto first = text.find_first_not_of(blanks);
  if (first == std::string_view::npos) {
    return {};
  }

  return text.substr(first, text.find_last_not_of(blanks) - first + 1);
}

static auto parse_float(std::string_view text) -> option<f32> {
  auto value = 0.0f;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size() || !std::isfinite(value)) {
    return nullopt;
  }

  return value;
}

static auto parse_int(std::string_view text) -> option<i32> {
  auto value = 0;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || result.ptr != text.data() + text.size()) {
    return nullopt;
  }

  return value;
}

auto key_action_label(KeyAction action) -> std::string_view {
  switch (action) {
    case KeyAction::MoveForward  : return "Move forward";
    case KeyAction::MoveBack     : return "Move back";
    case KeyAction::MoveLeft     : return "Move left";
    case KeyAction::MoveRight    : return "Move right";
    case KeyAction::Jump         : return "Jump";
    case KeyAction::Reload       : return "Reload";
    case KeyAction::Weapon1      : return "Weapon 1";
    case KeyAction::Weapon2      : return "Weapon 2";
    case KeyAction::Weapon3      : return "Weapon 3";
    case KeyAction::Weapon4      : return "Weapon 4";
    case KeyAction::Weapon5      : return "Weapon 5";
    case KeyAction::Weapon6      : return "Weapon 6";
    case KeyAction::Weapon7      : return "Weapon 7";
    case KeyAction::Scoreboard   : return "Scoreboard";
    case KeyAction::CycleChampion: return "Cycle champion";
    case KeyAction::Count        : break;
  }

  return "";
}

auto key_action_id(KeyAction action) -> std::string_view {
  switch (action) {
    case KeyAction::MoveForward  : return "move_forward";
    case KeyAction::MoveBack     : return "move_back";
    case KeyAction::MoveLeft     : return "move_left";
    case KeyAction::MoveRight    : return "move_right";
    case KeyAction::Jump         : return "jump";
    case KeyAction::Reload       : return "reload";
    case KeyAction::Weapon1      : return "weapon_1";
    case KeyAction::Weapon2      : return "weapon_2";
    case KeyAction::Weapon3      : return "weapon_3";
    case KeyAction::Weapon4      : return "weapon_4";
    case KeyAction::Weapon5      : return "weapon_5";
    case KeyAction::Weapon6      : return "weapon_6";
    case KeyAction::Weapon7      : return "weapon_7";
    case KeyAction::Scoreboard   : return "scoreboard";
    case KeyAction::CycleChampion: return "cycle_champion";
    case KeyAction::Count        : break;
  }

  return "";
}

auto scan_code_label(ScanCode key) -> std::string {
  const auto* name = SDL_GetScancodeName(static_cast<SDL_Scancode>(key));
  if (name == nullptr || name[0] == '\0') {
    return "Key " + std::to_string(static_cast<u32>(key));
  }

  return name;
}

auto is_bindable(ScanCode key) -> bool {
  const auto value = static_cast<u32>(key);
  return value >= FIRST_SCAN_CODE && value <= LAST_SCAN_CODE && key != ScanCode::Escape;
}

KeyBindings::KeyBindings() { this->reset(); }

auto KeyBindings::get(this const KeyBindings& self, KeyAction action) -> ScanCode {
  return self.keys[static_cast<usize>(action)];
}

auto KeyBindings::reset(this KeyBindings& self) -> void {
  for (usize i = 0; i < KEY_ACTION_COUNT; i++) {
    self.keys[i] = default_key(static_cast<KeyAction>(i));
  }
}

auto KeyBindings::assign(this KeyBindings& self, KeyAction action, ScanCode key) -> option<KeyAction> {
  auto& slot = self.keys[static_cast<usize>(action)];
  const auto previous = slot;
  auto swapped = option<KeyAction>(nullopt);

  for (usize i = 0; i < KEY_ACTION_COUNT; i++) {
    if (i != static_cast<usize>(action) && self.keys[i] == key) {
      self.keys[i] = previous;
      swapped = static_cast<KeyAction>(i);
      break;
    }
  }

  slot = key;
  return swapped;
}

auto GameSettings::load(this GameSettings& self, std::string_view file_path) -> void {
  self.reset_to_defaults();
  self.path = std::string(file_path);

  auto file = std::ifstream(self.path);
  if (!file) {
    return;
  }

  auto stored_keys = KeyBindings{};
  auto line = std::string();
  while (std::getline(file, line)) {
    const auto text = trim(line);
    const auto separator = text.find('=');
    if (text.empty() || text.front() == '#' || separator == std::string_view::npos) {
      continue;
    }

    const auto key = trim(text.substr(0, separator));
    const auto value = trim(text.substr(separator + 1));

    if (key == "horizontal_fov") {
      if (const auto parsed = parse_float(value)) {
        self.horizontal_fov_degrees = glm::clamp(*parsed, FOV_MIN, FOV_MAX);
      }
    } else if (key == "sensitivity") {
      if (const auto parsed = parse_float(value)) {
        self.sensitivity = glm::clamp(*parsed, SENSITIVITY_MIN, SENSITIVITY_MAX);
      }
    } else if (key == "master_volume") {
      if (const auto parsed = parse_int(value)) {
        self.master_volume = std::clamp(*parsed, 0, 100);
      }
    } else if (key == "sfx_volume") {
      if (const auto parsed = parse_int(value)) {
        self.sfx_volume = std::clamp(*parsed, 0, 100);
      }
    } else if (key == "hit_sounds") {
      if (const auto parsed = parse_int(value)) {
        self.is_hit_sounds_enabled = *parsed != 0;
      }
    } else if (key.starts_with("key.")) {
      const auto parsed = parse_int(value);
      if (!parsed.has_value() || *parsed < 0 || !is_bindable(static_cast<ScanCode>(*parsed))) {
        continue;
      }

      for (usize i = 0; i < KEY_ACTION_COUNT; i++) {
        if (key.substr(4) == key_action_id(static_cast<KeyAction>(i))) {
          stored_keys.keys[i] = static_cast<ScanCode>(*parsed);
        }
      }
    }
  }

  // a hand edited file may bind one key twice, that would make an action unreachable
  auto is_unique = true;
  for (usize i = 0; i < KEY_ACTION_COUNT; i++) {
    for (usize j = i + 1; j < KEY_ACTION_COUNT; j++) {
      is_unique = is_unique && stored_keys.keys[i] != stored_keys.keys[j];
    }
  }

  if (is_unique) {
    self.keys = stored_keys;
  } else {
    OX_LOG_WARN("{} binds a key twice, using the default keys", self.path);
  }
}

auto GameSettings::save(this const GameSettings& self) -> void {
  if (self.path.empty()) {
    return;
  }

  auto file = std::ofstream(self.path, std::ios::trunc);
  if (!file) {
    OX_LOG_WARN("Couldn't save settings to {}", self.path);
    return;
  }

  file << "horizontal_fov=" << self.horizontal_fov_degrees << "\n"
       << "sensitivity=" << self.sensitivity << "\n"
       << "master_volume=" << self.master_volume << "\n"
       << "sfx_volume=" << self.sfx_volume << "\n"
       << "hit_sounds=" << (self.is_hit_sounds_enabled ? 1 : 0) << "\n";
  for (usize i = 0; i < KEY_ACTION_COUNT; i++) {
    file << "key." << key_action_id(static_cast<KeyAction>(i)) << "=" << static_cast<u32>(self.keys.keys[i]) << "\n";
  }
}

auto GameSettings::reset_to_defaults(this GameSettings& self) -> void {
  self.horizontal_fov_degrees = FOV_DEFAULT;
  self.sensitivity = 1.0f;
  self.master_volume = 100;
  self.sfx_volume = 100;
  self.is_hit_sounds_enabled = true;
  self.keys.reset();
}

auto GameSettings::vertical_fov_degrees(this const GameSettings& self, f32 aspect) -> f32 {
  const auto safe_aspect = std::max(aspect, 0.1f);
  const auto horizontal = glm::radians(self.horizontal_fov_degrees);
  return glm::degrees(2.0f * std::atan(std::tan(horizontal * 0.5f) / safe_aspect));
}
} // namespace ox::shooter
