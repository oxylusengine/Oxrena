#pragma once

#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include "Core/Types.hpp"
#include "Core/UUID.hpp"
#include "Shooter/Arena.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/Q3Map.hpp"

namespace ox {
class Scene;
}

namespace ox::shooter {
// <base_dir>/Assets/Maps/13hell.bsp, `base_dir` ends with a separator like SDL_GetBasePath()
auto hell_map_file(std::string_view base_dir) -> std::filesystem::path;

// cooks every mesh chunk once, the models stay valid for later scene rebuilds
auto cook_hell_models(AssetLibrary& assets, const ImportedMap& map) -> std::vector<UUID>;
auto spawn_hell_meshes(Scene& scene, AssetLibrary& assets, const ImportedMap& map, std::span<const UUID> models)
  -> void;
// one static body with a convex hull per brush and a mesh for the bezier patches, false when nothing was built
auto add_hell_collision(Scene& scene, const ImportedMap& map) -> bool;
// every spawn serves both players, the nav points are the importer's
auto make_hell_arena(const ImportedMap& map) -> Arena;
// needs the collision body: items are snapped to the floor, jump pads extend the nav graph, lights are placed
auto spawn_hell_entities(Scene& scene, AssetLibrary& assets, const ImportedMap& map, Arena& arena) -> void;
} // namespace ox::shooter
