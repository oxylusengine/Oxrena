#pragma once

#include <array>
#include <cstring>
#include <glm/vec3.hpp>
#include <span>
#include <string_view>
#include <type_traits>
#include <vector>

#include "Core/Option.hpp"
#include "Core/Types.hpp"

namespace ox::shooter {
// bump when any message layout changes, every player must run the same build
constexpr auto LAN_PROTOCOL_VERSION = 4_u32;
constexpr auto LAN_DEFAULT_PORT = static_cast<u16>(27015);
constexpr auto LAN_STATE_RATE = 30.0f;
constexpr auto LAN_MAX_PLAYERS = 8_sz;
constexpr auto LAN_NAME_LENGTH = 16_sz;

// every player in a LAN match has one: the host is slot 0, clients get 1.. in join order
enum class PlayerSlot : u8 { Host = 0, Invalid = 0xFF };

enum class GameType : u8 { Duel, FreeForAll };

// every message travels as one RPC named by `lan_message_name`, carrying the struct's bytes as its only parameter.
// clients only talk to the host; the host applies a message for itself and relays it to the other clients
enum class LanMessage : u8 {
  Hello,
  Welcome,
  PlayerJoined,
  PlayerLeft,
  State,
  Fire,
  Hit,
  Died,
  Respawned,
  ItemRequest,
  ItemTaken,
  ItemRespawned,
  Scoreboard,
  MatchEnd,
  Rematch,
  Count,
};

auto lan_message_name(LanMessage message) -> std::string_view;

using PlayerName = std::array<char, LAN_NAME_LENGTH>;

// client -> host right after the engine handshake
struct HelloMsg {
  u32 version = LAN_PROTOCOL_VERSION;
  u8 champion = 0;
  PlayerName name = {};
};

// host -> joining client, answers Hello; when `version` differs the client leaves. The roster follows as one
// PlayerJoined per player already in the match, then a Scoreboard
struct WelcomeMsg {
  u32 version = LAN_PROTOCOL_VERSION;
  PlayerSlot your_slot = PlayerSlot::Invalid;
  GameType game_type = GameType::Duel;
  // GameMap the host plays, the client rebuilds its scene for it
  u8 map = 0;
  u8 max_players = 2;
  i32 frag_limit = 10;
  // 0 means no time limit
  u32 time_limit_seconds = 0;
  // how long the current match has run on the host's clock, the client counts on from here
  f32 match_elapsed = 0.0f;
  // 1 while the round-over screen is up
  u8 is_round_over = 0;
  // bit i set when item spawner i is available
  u64 available_items = ~0_u64;
};

// host -> every client (the joiner included, for itself and for each existing player)
struct PlayerJoinedMsg {
  PlayerSlot slot = PlayerSlot::Invalid;
  u8 champion = 0;
  PlayerName name = {};
};

// host -> every client
struct PlayerLeftMsg {
  PlayerSlot slot = PlayerSlot::Invalid;
};

enum class StateFlag : u8 {
  None = 0,
  Grounded = 1 << 0,
  Firing = 1 << 1,
  Dead = 1 << 2,
  Protected = 1 << 3,
};

// unreliable, LAN_STATE_RATE per second, relayed by the host to every other client
struct StateMsg {
  PlayerSlot source = PlayerSlot::Invalid;
  u32 sequence = 0;
  // sender's game clock, used to order and interpolate
  f64 time = 0.0;
  // feet of the character
  glm::vec3 position = {};
  glm::vec3 velocity = {};
  f32 yaw = 0.0f;
  f32 pitch = 0.0f;
  u8 weapon = 0;
  u8 champion = 0;
  // StateFlag bits
  u8 flags = 0;
};

// reliable, relayed to every other client, purely visual on the receiver: tracers, beams, muzzle flash, rockets
struct FireMsg {
  PlayerSlot source = PlayerSlot::Invalid;
  u8 weapon = 0;
  glm::vec3 origin = {};
  glm::vec3 direction = {};
  // where the shot or beam ended, unused for rockets
  glm::vec3 end = {};
};

// shooter -> victim (through the host, relayed only to `target`), reliable, the victim applies it to its own health
struct HitMsg {
  PlayerSlot source = PlayerSlot::Invalid;
  PlayerSlot target = PlayerSlot::Invalid;
  f32 damage = 0.0f;
  // knockback velocity to add, zero when none
  glm::vec3 push = {};
  // where the shot came from, for the damage direction indicator
  glm::vec3 attacker_position = {};
  u8 weapon = 0;
  u8 is_headshot = 0;
};

// victim -> everyone, reliable, every player scores from it: the killer +1, a suicide -1
struct DiedMsg {
  PlayerSlot victim = PlayerSlot::Invalid;
  // Invalid for a suicide or a hazard
  PlayerSlot killer = PlayerSlot::Invalid;
  u8 is_headshot = 0;
  u8 weapon = 0;
};

// reliable, relayed to everyone, sent by the player who respawned at its own chosen spawn
struct RespawnedMsg {
  PlayerSlot source = PlayerSlot::Invalid;
  glm::vec3 position = {};
  f32 yaw = 0.0f;
};

// client -> host, reliable, the client touched an available item
struct ItemRequestMsg {
  PlayerSlot source = PlayerSlot::Invalid;
  u16 spawner = 0;
};

// host -> every client, reliable, the item is gone; only the taker applies its effect
struct ItemTakenMsg {
  u16 spawner = 0;
  PlayerSlot taker = PlayerSlot::Invalid;
};

// host -> every client, reliable
struct ItemRespawnedMsg {
  u16 spawner = 0;
};

struct ScoreEntry {
  PlayerSlot slot = PlayerSlot::Invalid;
  i16 frags = 0;
  i16 deaths = 0;
  u16 ping_ms = 0;
};

// host -> every client, reliable, every 2 s and after each death: the authoritative scores and pings, which also
// heals any drift and brings late joiners up to date
struct ScoreboardMsg {
  std::array<ScoreEntry, LAN_MAX_PLAYERS> entries = {};
  u8 count = 0;
  f32 match_elapsed = 0.0f;
};

// host -> every client, reliable: the frag or time limit was reached
struct MatchEndMsg {
  PlayerSlot winner = PlayerSlot::Invalid;
};

// host -> every client, reliable, the host pressed Return on the round-over screen and a new match starts now
struct RematchMsg {
  u8 unused = 0;
};

template <typename T>
auto encode_lan_message(const T& message) -> std::vector<u8> {
  static_assert(std::is_trivially_copyable_v<T>);
  auto bytes = std::vector<u8>(sizeof(T));
  std::memcpy(bytes.data(), &message, sizeof(T));
  return bytes;
}

template <typename T>
auto decode_lan_message(std::span<const u8> bytes) -> option<T> {
  static_assert(std::is_trivially_copyable_v<T>);
  if (bytes.size() != sizeof(T)) {
    return nullopt;
  }

  auto message = T{};
  std::memcpy(&message, bytes.data(), sizeof(T));
  return message;
}
} // namespace ox::shooter
