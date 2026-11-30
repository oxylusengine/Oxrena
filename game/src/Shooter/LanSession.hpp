#pragma once

#include <ankerl/svector.h>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/EventSystem.hpp"
#include "Core/Types.hpp"
#include "Networking/Fwd.hpp"
#include "Shooter/NetProtocol.hpp"

namespace ox {
class Timestep;
} // namespace ox

namespace ox::shooter {
enum class LanRole : u8 { None, Host, Client };

enum class LanStatus : u8 {
  Idle,
  // host is listening and no client has finished the handshake yet
  WaitingForPeer,
  Connecting,
  // the engine handshake completed with the one peer, game messages can flow
  Connected,
  Failed,
  // the peer left or timed out after having been connected
  Disconnected,
};

struct LanPacket {
  LanMessage message = LanMessage::Count;
  // host side: the slot of the client that sent it; client side: always PlayerSlot::Host (the true source of a
  // relayed message is inside the payload)
  PlayerSlot from = PlayerSlot::Invalid;
  std::vector<u8> bytes = {};
};

struct LanPeer {
  NetClientID id = NetClientID::Invalid;
  PlayerSlot slot = PlayerSlot::Invalid;
};

// a host with up to LAN_MAX_PLAYERS - 1 clients over the engine's NetServer / NetClient, star topology: clients only
// talk to the host. The game owns it, calls `tick` once per frame on the main thread and drains `inbox`, `joined` and
// `left` afterwards
struct LanSession {
  LanRole role = LanRole::None;
  LanStatus status = LanStatus::Idle;
  // human readable reason for Failed / Disconnected
  std::string error = {};
  u16 port = LAN_DEFAULT_PORT;
  u8 max_players = 2;

  NetServer* server = nullptr;
  NetClient* client = nullptr;
  // host side: every client whose engine handshake finished, each with the lowest free slot from 1 up
  ankerl::svector<LanPeer, LAN_MAX_PLAYERS> peers = {};

  std::vector<LanPacket> inbox = {};
  // host side: slots that connected / disconnected since the game last drained these
  ankerl::svector<PlayerSlot, LAN_MAX_PLAYERS> joined = {};
  ankerl::svector<PlayerSlot, LAN_MAX_PLAYERS> left = {};
  HandlerId connect_handler = {};
  HandlerId disconnect_handler = {};
  f64 connect_started = 0.0;

  // binds every interface on `port` and accepts up to `players - 1` clients, false (and Failed + error) when the
  // port is taken. The host stays WaitingForPeer while no client is connected and Connected once one is; a client
  // leaving only pushes to `left`
  auto host(this LanSession& self, u16 listen_port, u8 players) -> bool;
  // `address` is an IPv4 / IPv6 literal or host name, an optional ":port" suffix overrides `connect_port`
  auto join(this LanSession& self, std::string_view address, u16 connect_port) -> bool;
  // disconnects, destroys the endpoint, unsubscribes and returns to Idle; safe to call in any state
  auto shutdown(this LanSession& self) -> void;

  // services the endpoint, updates `status`, `peers`, `joined`, `left`, and moves received game messages into `inbox`
  auto tick(this LanSession& self, const Timestep& timestep) -> void;

  auto is_connected(this const LanSession& self) -> bool;
  // client: to the host. Host: to every connected client
  auto send(this LanSession& self, LanMessage message, std::span<const u8> bytes, bool is_reliable) -> bool;
  // host only: to one client, false when `slot` isn't connected
  auto send_to(this LanSession& self, PlayerSlot slot, LanMessage message, std::span<const u8> bytes, bool is_reliable)
    -> bool;
  // host only: to every client except `except` (pass the original sender when relaying)
  auto broadcast(
    this LanSession& self, LanMessage message, std::span<const u8> bytes, bool is_reliable, PlayerSlot except
  ) -> void;
  // round trip time in milliseconds, 0 when unknown. Client: to the host. Host: to that client's slot
  auto ping_ms(this const LanSession& self, PlayerSlot slot = PlayerSlot::Host) -> f32;

  template <typename T>
  auto send_message(this LanSession& self, LanMessage message, const T& payload, bool is_reliable) -> bool {
    const auto bytes = encode_lan_message(payload);
    return self.send(message, bytes, is_reliable);
  }

  template <typename T>
  auto send_message_to(this LanSession& self, PlayerSlot slot, LanMessage message, const T& payload, bool is_reliable)
    -> bool {
    const auto bytes = encode_lan_message(payload);
    return self.send_to(slot, message, bytes, is_reliable);
  }

  template <typename T>
  auto broadcast_message(
    this LanSession& self, LanMessage message, const T& payload, bool is_reliable, PlayerSlot except
  ) -> void {
    const auto bytes = encode_lan_message(payload);
    self.broadcast(message, bytes, is_reliable, except);
  }
};

// this machine's IPv4 addresses on its network adapters, loopback and link-local excluded, for the host screen
auto local_ipv4_addresses() -> std::vector<std::string>;
} // namespace ox::shooter
