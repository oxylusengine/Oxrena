#include "Shooter/NetProtocol.hpp"

namespace ox::shooter {
auto lan_message_name(LanMessage message) -> std::string_view {
  switch (message) {
    case LanMessage::Hello        : return "shooter.hello";
    case LanMessage::Welcome      : return "shooter.welcome";
    case LanMessage::PlayerJoined : return "shooter.player_joined";
    case LanMessage::PlayerLeft   : return "shooter.player_left";
    case LanMessage::State        : return "shooter.state";
    case LanMessage::Fire         : return "shooter.fire";
    case LanMessage::Hit          : return "shooter.hit";
    case LanMessage::Died         : return "shooter.died";
    case LanMessage::Respawned    : return "shooter.respawned";
    case LanMessage::ItemRequest  : return "shooter.item_request";
    case LanMessage::ItemTaken    : return "shooter.item_taken";
    case LanMessage::ItemRespawned: return "shooter.item_respawned";
    case LanMessage::Scoreboard   : return "shooter.scoreboard";
    case LanMessage::MatchEnd     : return "shooter.match_end";
    case LanMessage::Rematch      : return "shooter.rematch";
    case LanMessage::Count        : break;
  }

  return "shooter.unknown";
}
} // namespace ox::shooter
