#include "Shooter/LanSession.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <string>
#include <tuple>
#include <variant>

#ifdef _WIN32
// clang-format off
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <iphlpapi.h>
// clang-format on

  #pragma comment(lib, "iphlpapi.lib")
  #pragma comment(lib, "ws2_32.lib")
#else
  #include <arpa/inet.h>
  #include <ifaddrs.h>
  #include <net/if.h>
  #include <netinet/in.h>
#endif

#include "Core/App.hpp"
#include "Networking/NetClient.hpp"
#include "Networking/NetServer.hpp"
#include "Networking/NetworkManager.hpp"
#include "Utils/Log.hpp"
#include "Utils/Timestep.hpp"

namespace ox::shooter {
constexpr auto CONNECT_TIMEOUT_MS = 5000.0;
constexpr auto CONNECT_GIVE_UP_SECONDS = 6.0;

struct ParsedAddress {
  std::string host = {};
  u16 port = 0;
  bool is_valid = false;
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

static auto parse_port(std::string_view text, u16& out_port) -> bool {
  auto value = 0_u32;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (text.empty() || result.ec != std::errc{} || result.ptr != text.data() + text.size() || value == 0 ||
      value > 65535) {
    return false;
  }

  out_port = static_cast<u16>(value);
  return true;
}

static auto parse_address(std::string_view address, u16 default_port) -> ParsedAddress {
  address = trim(address);
  auto parsed = ParsedAddress{.port = default_port};
  if (address.empty()) {
    return parsed;
  }

  if (address.front() == '[') {
    const auto close = address.find(']');
    if (close == std::string_view::npos) {
      return parsed;
    }

    parsed.host = std::string(address.substr(1, close - 1));
    const auto rest = address.substr(close + 1);
    if (!rest.empty() && (rest.front() != ':' || !parse_port(rest.substr(1), parsed.port))) {
      return parsed;
    }

    parsed.is_valid = !parsed.host.empty();
    return parsed;
  }

  const auto colon_count = std::ranges::count(address, ':');
  if (colon_count == 1) {
    const auto colon = address.find(':');
    if (!parse_port(address.substr(colon + 1), parsed.port)) {
      return parsed;
    }

    address = address.substr(0, colon);
  }

  parsed.host = std::string(address);
  parsed.is_valid = !parsed.host.empty();
  return parsed;
}

static auto network_manager() -> NetworkManager* {
  return App::get() && App::has_mod<NetworkManager>() ? &App::mod<NetworkManager>() : nullptr;
}

static auto find_peer(const LanSession& session, NetClientID id) -> const LanPeer* {
  if (id == NetClientID::Invalid) {
    return nullptr;
  }

  for (const auto& peer : session.peers) {
    if (peer.id == id) {
      return &peer;
    }
  }

  return nullptr;
}

static auto find_peer_by_slot(const LanSession& session, PlayerSlot slot) -> const LanPeer* {
  for (const auto& peer : session.peers) {
    if (peer.slot == slot) {
      return &peer;
    }
  }

  return nullptr;
}

static auto register_procs(LanSession* session) -> void {
  for (auto i = 0_u8; i < static_cast<u8>(LanMessage::Count); i++) {
    const auto message = static_cast<LanMessage>(i);
    auto callback = [session, message](NetClientID sender, std::span<RPCParameter> params) {
      auto from = PlayerSlot::Host;
      if (session->role == LanRole::Host) {
        const auto* peer = find_peer(*session, sender);
        if (!peer) {
          return;
        }

        from = peer->slot;
      }

      if (params.size() != 1) {
        return;
      }

      const auto* bytes = std::get_if<std::vector<u8>>(&params[0].value);
      if (!bytes) {
        return;
      }

      session->inbox.push_back(LanPacket{.message = message, .from = from, .bytes = *bytes});
    };

    if (session->server) {
      session->server->register_proc(lan_message_name(message), std::move(callback));
    } else if (session->client) {
      session->client->register_proc(lan_message_name(message), std::move(callback));
    }
  }
}

auto LanSession::host(this LanSession& self, u16 listen_port, u8 players) -> bool {
  ZoneScoped;

  self.shutdown();
  self.error.clear();
  self.port = listen_port;
  self.max_players = static_cast<u8>(std::clamp<usize>(players, 2, LAN_MAX_PLAYERS));

  auto* manager = network_manager();
  if (!manager) {
    self.status = LanStatus::Failed;
    self.error = "Networking is unavailable";
    return false;
  }

  self.server = manager->create_server(listen_port, static_cast<u32>(self.max_players) - 1);
  if (!self.server) {
    self.status = LanStatus::Failed;
    self.error = "Port " + std::to_string(listen_port) + " is already in use";
    OX_LOG_ERROR("LAN host failed: {}", self.error);
    return false;
  }

  self.role = LanRole::Host;
  self.status = LanStatus::WaitingForPeer;
  register_procs(&self);

  auto& events = App::get_event_system();
  auto* session = &self;
  self.connect_handler = events
                           .subscribe<ClientConnectEvent>([session](const ClientConnectEvent& event) {
                             if (event.server != session->server || find_peer(*session, event.client_id)) {
                               return;
                             }

                             auto slot = PlayerSlot::Invalid;
                             for (auto candidate = 1_u8; candidate < session->max_players; candidate++) {
                               if (!find_peer_by_slot(*session, static_cast<PlayerSlot>(candidate))) {
                                 slot = static_cast<PlayerSlot>(candidate);
                                 break;
                               }
                             }

                             if (slot == PlayerSlot::Invalid) {
                               OX_LOG_WARN("LAN host is full, ignoring extra peer");
                               return;
                             }

                             session->peers.push_back(LanPeer{.id = event.client_id, .slot = slot});
                             session->joined.push_back(slot);
                             session->status = LanStatus::Connected;
                             OX_LOG_INFO("LAN peer connected in slot {}", static_cast<u32>(slot));
                           })
                           .value_or(HandlerId{});
  self.disconnect_handler = events
                              .subscribe<ClientDisconnectEvent>([session](const ClientDisconnectEvent& event) {
                                if (event.server != session->server) {
                                  return;
                                }

                                const auto* peer = find_peer(*session, event.client_id);
                                if (!peer) {
                                  return;
                                }

                                const auto slot = peer->slot;
                                for (auto it = session->peers.begin(); it != session->peers.end(); ++it) {
                                  if (it->slot == slot) {
                                    session->peers.erase(it);
                                    break;
                                  }
                                }

                                session->left.push_back(slot);
                                if (session->peers.empty()) {
                                  session->status = LanStatus::WaitingForPeer;
                                }

                                OX_LOG_INFO("LAN peer in slot {} disconnected", static_cast<u32>(slot));
                              })
                              .value_or(HandlerId{});

  OX_LOG_INFO("LAN hosting on port {} for {} players", listen_port, self.max_players);
  return true;
}

auto LanSession::join(this LanSession& self, std::string_view address, u16 connect_port) -> bool {
  ZoneScoped;

  self.shutdown();
  self.error.clear();

  const auto parsed = parse_address(address, connect_port);
  if (!parsed.is_valid) {
    self.status = LanStatus::Failed;
    self.error = "Invalid address or port";
    return false;
  }

  self.port = parsed.port;

  auto* manager = network_manager();
  if (!manager) {
    self.status = LanStatus::Failed;
    self.error = "Networking is unavailable";
    return false;
  }

  self.client = manager->create_client();
  if (!self.client) {
    self.status = LanStatus::Failed;
    self.error = "Couldn't open a network socket";
    return false;
  }

  self.role = LanRole::Client;
  register_procs(&self);

  const auto target = parsed.host + ":" + std::to_string(parsed.port);
  if (!self.client->connect(parsed.host, parsed.port, CONNECT_TIMEOUT_MS)) {
    self.shutdown();
    self.status = LanStatus::Failed;
    self.error = "Couldn't reach " + target;
    return false;
  }

  self.status = LanStatus::Connecting;
  self.connect_started = App::get_timestep().get_elapsed_seconds();

  auto& events = App::get_event_system();
  auto* session = &self;
  self.connect_handler = events
                           .subscribe<ServerConnectEvent>([session](const ServerConnectEvent& event) {
                             if (event.client != session->client || session->status != LanStatus::Connecting) {
                               return;
                             }

                             session->status = LanStatus::Connected;
                             OX_LOG_INFO("LAN connected to host");
                           })
                           .value_or(HandlerId{});
  self.disconnect_handler = events
                              .subscribe<ServerDisconnectEvent>([session, target](const ServerDisconnectEvent& event) {
                                if (event.client != session->client) {
                                  return;
                                }

                                if (session->status == LanStatus::Connecting) {
                                  session->status = LanStatus::Failed;
                                  session->error = "Couldn't reach " + target;
                                  if (event.reason == NetClientStatus::TimedOut) {
                                    session->error += " (timed out)";
                                  }
                                } else if (session->status == LanStatus::Connected) {
                                  session->status = LanStatus::Disconnected;
                                  session->error = "Host left";
                                }
                              })
                              .value_or(HandlerId{});

  return true;
}

auto LanSession::shutdown(this LanSession& self) -> void {
  ZoneScoped;

  auto& events = App::get_event_system();
  if (self.connect_handler != HandlerId{}) {
    if (self.role == LanRole::Host) {
      std::ignore = events.unsubscribe<ClientConnectEvent>(self.connect_handler);
    } else {
      std::ignore = events.unsubscribe<ServerConnectEvent>(self.connect_handler);
    }
  }

  if (self.disconnect_handler != HandlerId{}) {
    if (self.role == LanRole::Host) {
      std::ignore = events.unsubscribe<ClientDisconnectEvent>(self.disconnect_handler);
    } else {
      std::ignore = events.unsubscribe<ServerDisconnectEvent>(self.disconnect_handler);
    }
  }

  self.connect_handler = {};
  self.disconnect_handler = {};

  if (self.server || self.client) {
    if (auto* manager = network_manager()) {
      if (self.server) {
        manager->destroy_server(self.server);
      }

      if (self.client) {
        manager->destroy_client(self.client);
      }
    }
  }

  self.server = nullptr;
  self.client = nullptr;
  self.peers.clear();
  self.joined.clear();
  self.left.clear();
  self.role = LanRole::None;
  self.status = LanStatus::Idle;
  self.inbox.clear();
}

auto LanSession::tick(this LanSession& self, const Timestep& timestep) -> void {
  ZoneScoped;

  if (self.server) {
    self.server->tick(timestep);
  }

  if (self.client) {
    self.client->tick(timestep);
  }

  const auto waited_seconds = timestep.get_elapsed_seconds() - self.connect_started;
  const auto is_connect_overdue = self.status == LanStatus::Connecting && waited_seconds > CONNECT_GIVE_UP_SECONDS;
  if (is_connect_overdue) {
    self.status = LanStatus::Failed;
    self.error = "Connection timed out";
  }
}

auto LanSession::is_connected(this const LanSession& self) -> bool { return self.status == LanStatus::Connected; }

static auto make_params(std::span<const u8> bytes) -> std::array<RPCParameter, 1> {
  return {RPCParameter{.value = std::vector<u8>(bytes.begin(), bytes.end())}};
}

auto LanSession::send(this LanSession& self, LanMessage message, std::span<const u8> bytes, bool is_reliable) -> bool {
  if (self.role == LanRole::Client) {
    if (self.status != LanStatus::Connected || !self.client) {
      return false;
    }

    return self.client->call_server(lan_message_name(message), make_params(bytes), is_reliable);
  }

  if (self.role != LanRole::Host || !self.server || self.peers.empty()) {
    return false;
  }

  const auto params = make_params(bytes);
  auto is_sent = true;
  for (const auto& peer : self.peers) {
    is_sent &= self.server->call_client(peer.id, lan_message_name(message), params, is_reliable);
  }

  return is_sent;
}

auto LanSession::send_to(
  this LanSession& self, PlayerSlot slot, LanMessage message, std::span<const u8> bytes, bool is_reliable
) -> bool {
  if (self.role != LanRole::Host || !self.server) {
    return false;
  }

  const auto* peer = find_peer_by_slot(self, slot);
  if (!peer) {
    return false;
  }

  return self.server->call_client(peer->id, lan_message_name(message), make_params(bytes), is_reliable);
}

auto LanSession::broadcast(
  this LanSession& self, LanMessage message, std::span<const u8> bytes, bool is_reliable, PlayerSlot except
) -> void {
  if (self.role != LanRole::Host || !self.server) {
    return;
  }

  const auto params = make_params(bytes);
  for (const auto& peer : self.peers) {
    if (peer.slot != except) {
      self.server->call_client(peer.id, lan_message_name(message), params, is_reliable);
    }
  }
}

auto LanSession::ping_ms(this const LanSession& self, PlayerSlot slot) -> f32 {
  if (self.role == LanRole::Client) {
    if (self.status == LanStatus::Connected && self.client) {
      return static_cast<f32>(self.client->stats.rtt);
    }

    return 0.0f;
  }

  if (self.role != LanRole::Host || !self.server) {
    return 0.0f;
  }

  const auto* peer = find_peer_by_slot(self, slot);
  if (!peer) {
    return 0.0f;
  }

  if (const auto* remote = self.server->client(peer->id)) {
    return static_cast<f32>(remote->stats.rtt);
  }

  return 0.0f;
}

static auto is_usable_ipv4(const u8 (&octets)[4]) -> bool {
  if (octets[0] == 127 || octets[0] == 0) {
    return false;
  }

  return !(octets[0] == 169 && octets[1] == 254);
}

static auto format_ipv4(const u8 (&octets)[4]) -> std::string {
  auto buffer = std::array<char, 16>{};
  std::snprintf(buffer.data(), buffer.size(), "%u.%u.%u.%u", octets[0], octets[1], octets[2], octets[3]);
  return std::string(buffer.data());
}

auto local_ipv4_addresses() -> std::vector<std::string> {
  auto result = std::vector<std::string>{};

#ifdef _WIN32
  auto size = ULONG{0};
  constexpr auto flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
  GetAdaptersAddresses(AF_INET, flags, nullptr, nullptr, &size);
  if (size == 0) {
    return result;
  }

  auto buffer = std::vector<u8>(size);
  auto* adapters = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buffer.data());
  if (GetAdaptersAddresses(AF_INET, flags, nullptr, adapters, &size) != NO_ERROR) {
    return result;
  }

  for (auto* adapter = adapters; adapter; adapter = adapter->Next) {
    if (adapter->OperStatus != IfOperStatusUp || adapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK) {
      continue;
    }

    for (auto* unicast = adapter->FirstUnicastAddress; unicast; unicast = unicast->Next) {
      if (!unicast->Address.lpSockaddr || unicast->Address.lpSockaddr->sa_family != AF_INET) {
        continue;
      }

      const auto* in = reinterpret_cast<const sockaddr_in*>(unicast->Address.lpSockaddr);
      const auto* raw = reinterpret_cast<const u8*>(&in->sin_addr);
      const u8 octets[4] = {raw[0], raw[1], raw[2], raw[3]};
      if (is_usable_ipv4(octets)) {
        result.push_back(format_ipv4(octets));
      }
    }
  }
#else
  ifaddrs* interfaces = nullptr;
  if (getifaddrs(&interfaces) != 0) {
    return result;
  }

  for (auto* entry = interfaces; entry; entry = entry->ifa_next) {
    if (!entry->ifa_addr || entry->ifa_addr->sa_family != AF_INET) {
      continue;
    }

    if ((entry->ifa_flags & IFF_UP) == 0 || (entry->ifa_flags & IFF_LOOPBACK) != 0) {
      continue;
    }

    const auto* in = reinterpret_cast<const sockaddr_in*>(entry->ifa_addr);
    const auto* raw = reinterpret_cast<const u8*>(&in->sin_addr);
    const u8 octets[4] = {raw[0], raw[1], raw[2], raw[3]};
    if (is_usable_ipv4(octets)) {
      result.push_back(format_ipv4(octets));
    }
  }

  freeifaddrs(interfaces);
#endif

  return result;
}
} // namespace ox::shooter
