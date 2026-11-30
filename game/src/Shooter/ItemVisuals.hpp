#pragma once

#include <flecs.h>

#include "Core/Types.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/MapEntities.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
constexpr auto ITEM_FLOAT_HEIGHT = 0.9f;

auto item_glow(ItemKind kind) -> MaterialKind;
// the root pivot floats at `ITEM_FLOAT_HEIGHT` over its parent and carries an `ItemAnimationComponent`
auto build_item_visual(Scene& scene, AssetLibrary& assets, flecs::entity parent, ItemKind kind) -> flecs::entity;
} // namespace ox::shooter
