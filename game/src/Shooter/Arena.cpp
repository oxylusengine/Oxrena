#include <algorithm>
#include <ankerl/svector.h>
#include <array>
#include <cmath>
#include <fmt/format.h>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>
#include <glm/vec2.hpp>
#include <initializer_list>
#include <limits>
#include <string_view>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Arena.hpp"
#include "Shooter/AssetLibrary.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/MapEntities.hpp"
#include "Utils/Log.hpp"

// Solar Crypt, x east, z south, three tiers 4 m apart
//
//        x -28        -19        -9          9    12        22    28
//  z -16  +-----------------------------------------+---------------+
//         | NORTH GALLERY (mid)   shotgun, strip << | CORONA        |
//         |  ramp                                   | BALCONY (up)  |
//   -8    |  to     +----------+------------------+ | heavy armor   |
//   -7    |  over-  | mid      |  KILN (low)   pad^ +--+---------+--+
//         |  look   +----------+  rocket           |  |ramp     |g  |
//   -2    |  v      < west ramp   launcher         |  |to       |a  |
//    2    +---------+----------+     (spindle)     |  |balcony  |n  |
//         | ECLIPSE | pocket   |          mega     |  | ^strip  |t  |
//    7    | OVERLOOK| (mid)  pad^------+  +--------+  +---------+r  |
//         | (up)    |  SOUTH WALK (mid)|br|      SOUTH WALK (mid)  y|
//   13    | railgun +------------------+  +----------------+-pad^---+
//         |      ^pad   CONDUIT TRENCH (low)   strip >> ramp > | mid|
//   19    +------+---------------------------------------------+----+
//        x -28  -22                                            22   28

namespace ox::shooter {
constexpr auto SPAWN_LIFT = 0.05f;
constexpr auto SPAWN_VISIBILITY_HEIGHT = 1.2f;
constexpr auto SPAWN_TIE_DISTANCE = 2.0f;

constexpr auto TIER_HEIGHT = 4.0f;
constexpr auto MID_Y = TIER_HEIGHT;
constexpr auto UPPER_Y = TIER_HEIGHT * 2.0f;
constexpr auto WALL_TOP = 12.0f;
constexpr auto WALL_THICKNESS = 0.6f;
constexpr auto SLAB_THICKNESS = 0.5f;
constexpr auto DECK_THICKNESS = 0.04f;
constexpr auto CONDUIT_HEIGHT = 0.15f;
constexpr auto CONDUIT_DEPTH = 0.03f;

constexpr auto RAMP_RUN = 10.0f;
constexpr auto RAMP_SLAB_HALF_THICKNESS = 0.1f;
constexpr auto RAMP_FILL_SEGMENTS = 5;

constexpr auto NAV_MAX_LINK_DISTANCE = 14.0f;
constexpr auto NAV_MAX_LINK_SLOPE = 0.42f;
constexpr auto NAV_LOW_RAY_HEIGHT = 0.4f;
constexpr auto NAV_HIGH_RAY_HEIGHT = 1.2f;
constexpr auto NAV_FLOOR_SAMPLE_STEP = 0.5f;
constexpr auto NAV_FLOOR_TOLERANCE = 0.3f;

constexpr auto ARENA_TILE = 2.0f;

struct PieceSpec {
  std::string_view name = {};
  ShapeKind kind = ShapeKind::Box;
  glm::vec3 size = {};
  MaterialKind material = MaterialKind::ArenaWall;
  f32 tile_size = 1.0f;
  glm::vec3 position = {};
  bool is_solid = true;
  bool is_shadow_caster = true;
  f32 detail = 0.0f;
  // local full size of the collider when it differs from the visual, zero keeps the visual's size
  glm::vec3 collider_size = {};
};

struct Footprint {
  std::string_view name = {};
  glm::vec2 x = {};
  glm::vec2 z = {};
};

struct RampSpec {
  std::string_view name = {};
  // middle of the low edge
  glm::vec3 low_center = {};
  // the ramp climbs along (sin yaw, 0, cos yaw)
  f32 yaw = 0.0f;
  f32 width = 3.0f;
};

struct LightSpec {
  glm::vec3 position = {};
  glm::vec3 color = {};
  f32 intensity = 12.0f;
  f32 radius = 10.0f;
};

struct NavSpec {
  glm::vec3 position = {};
  bool is_cover = false;
};

using PieceList = ankerl::svector<PieceSpec, 96>;

static auto span_box(
  std::string_view name, MaterialKind material, f32 tile_size, glm::vec2 x, glm::vec2 y, glm::vec2 z
) -> PieceSpec {
  return PieceSpec{
    .name = name,
    .size = {x.y - x.x, y.y - y.x, z.y - z.x},
    .material = material,
    .tile_size = tile_size,
    .position = {(x.x + x.y) * 0.5f, (y.x + y.y) * 0.5f, (z.x + z.y) * 0.5f},
  };
}

static auto glow_box(std::string_view name, MaterialKind material, glm::vec2 x, glm::vec2 y, glm::vec2 z)
  -> PieceSpec {
  auto spec = span_box(name, material, 1.0f, x, y, z);
  spec.is_solid = false;
  spec.is_shadow_caster = false;
  return spec;
}

static auto add_deck(PieceList& specs, const Footprint& area, f32 top) -> void {
  auto deck = span_box("deck", MaterialKind::ArenaFloor, ARENA_TILE, area.x, {top, top + DECK_THICKNESS}, area.z);
  deck.is_solid = false;
  deck.is_shadow_caster = false;
  specs.push_back(deck);
}

static auto add_block(PieceList& specs, const Footprint& area, f32 bottom, f32 top) -> void {
  specs.push_back(span_box(area.name, MaterialKind::ArenaWall, ARENA_TILE, area.x, {bottom, top}, area.z));
  add_deck(specs, area, top);
}

// a conduit running along x on a wall face at `z`, `facing` is the side of the wall the room is on
static auto conduit_x(glm::vec2 x, f32 y, f32 z, f32 facing) -> PieceSpec {
  const auto depth = glm::vec2(std::min(z, z + facing * CONDUIT_DEPTH), std::max(z, z + facing * CONDUIT_DEPTH));
  return glow_box("conduit", MaterialKind::GlowRed, x, {y, y + CONDUIT_HEIGHT}, depth);
}

static auto conduit_z(glm::vec2 z, f32 y, f32 x, f32 facing) -> PieceSpec {
  const auto depth = glm::vec2(std::min(x, x + facing * CONDUIT_DEPTH), std::max(x, x + facing * CONDUIT_DEPTH));
  return glow_box("conduit", MaterialKind::GlowRed, depth, {y, y + CONDUIT_HEIGHT}, z);
}

static auto monolith(glm::vec2 at, f32 base_y, f32 height = 5.0f) -> PieceSpec {
  return PieceSpec{
    .name = "monolith",
    .kind = ShapeKind::Obelisk,
    .size = {1.6f, height, 1.6f},
    .material = MaterialKind::ArenaWall,
    .tile_size = ARENA_TILE,
    .position = {at.x, base_y + height * 0.5f, at.y},
    .detail = 0.6f,
  };
}

static auto column(glm::vec2 at, f32 base_y, f32 radius, f32 height) -> PieceSpec {
  return PieceSpec{
    .name = "column",
    .kind = ShapeKind::HexColumn,
    .size = {radius, height, radius},
    .material = MaterialKind::ArenaWall,
    .tile_size = ARENA_TILE,
    .position = {at.x, base_y + height * 0.5f, at.y},
  };
}

static auto make_static(flecs::entity entity, glm::vec3 half_extents) -> void {
  entity.set<RigidBodyComponent>({.type = RigidBodyComponent::BodyType::Static});
  entity.set<BoxColliderComponent>({.size = half_extents});
}

static auto add_static_collider(
  Scene& scene, std::string_view name, glm::vec3 position, const glm::quat& rotation, glm::vec3 half_extents
) -> flecs::entity {
  const auto entity = scene.create_entity(std::string(name), true);
  entity.set<TransformComponent>({.position = position, .rotation = rotation});
  make_static(entity, half_extents);
  return entity;
}

static auto build_layout() -> PieceList {
  constexpr auto mid_blocks = std::array<Footprint, 9>{{
    {"north_gallery", {-28.0f, 28.0f}, {-16.0f, -7.0f}},
    {"west_north", {-28.0f, -9.0f}, {-7.0f, -2.0f}},
    {"west_landing", {-28.0f, -19.0f}, {-2.0f, 2.0f}},
    {"west_south", {-28.0f, -9.0f}, {2.0f, 7.0f}},
    {"east_floor", {9.0f, 28.0f}, {-7.0f, 7.0f}},
    {"south_walk_west", {-28.0f, -2.5f}, {7.0f, 13.0f}},
    {"south_walk_east", {2.5f, 28.0f}, {7.0f, 13.0f}},
    {"trench_west_end", {-28.0f, -22.0f}, {13.0f, 19.0f}},
    {"trench_east_end", {22.0f, 28.0f}, {13.0f, 19.0f}},
  }};
  constexpr auto upper_blocks = std::array<Footprint, 3>{{
    {"corona_balcony", {12.0f, 28.0f}, {-16.0f, -8.0f}},
    {"eclipse_overlook", {-28.0f, -19.0f}, {2.0f, 13.0f}},
    {"eclipse_perch", {-28.0f, -22.0f}, {13.0f, 19.0f}},
  }};
  constexpr auto bridge = Footprint{"bridge", {-2.5f, 2.5f}, {7.0f, 13.0f}};
  constexpr auto gantry = Footprint{"gantry", {23.0f, 28.0f}, {-8.0f, 8.0f}};

  auto specs = PieceList();
  specs.push_back(
    span_box("floor", MaterialKind::ArenaFloor, ARENA_TILE, {-28.0f, 28.0f}, {-0.4f, 0.0f}, {-16.0f, 19.0f})
  );

  const auto wall_y = glm::vec2(0.0f, WALL_TOP);
  const auto wall = MaterialKind::ArenaWall;
  specs.push_back(
    span_box("wall_north", wall, ARENA_TILE, {-28.6f, 28.6f}, wall_y, {-16.0f - WALL_THICKNESS, -16.0f})
  );
  specs.push_back(
    span_box("wall_south", wall, ARENA_TILE, {-28.6f, 28.6f}, wall_y, {19.0f, 19.0f + WALL_THICKNESS})
  );
  specs.push_back(
    span_box("wall_west", wall, ARENA_TILE, {-28.0f - WALL_THICKNESS, -28.0f}, wall_y, {-16.0f, 19.0f})
  );
  specs.push_back(
    span_box("wall_east", wall, ARENA_TILE, {28.0f, 28.0f + WALL_THICKNESS}, wall_y, {-16.0f, 19.0f})
  );

  for (const auto& area : mid_blocks) {
    add_block(specs, area, 0.0f, MID_Y);
  }

  for (const auto& area : upper_blocks) {
    add_block(specs, area, MID_Y, UPPER_Y);
  }

  add_block(specs, bridge, MID_Y - SLAB_THICKNESS, MID_Y);
  add_block(specs, gantry, UPPER_Y - SLAB_THICKNESS, UPPER_Y);
  specs.push_back(column({23.5f, -3.0f}, MID_Y, 0.5f, TIER_HEIGHT - SLAB_THICKNESS));
  specs.push_back(column({23.5f, 5.0f}, MID_Y, 0.5f, TIER_HEIGHT - SLAB_THICKNESS));

  // the sun spindle, the collider stays slimmer than the base so the taper doesn't catch anyone mid air
  specs.push_back(
    PieceSpec{
      .name = "sun_spindle",
      .kind = ShapeKind::Obelisk,
      .size = {2.4f, 13.0f, 2.4f},
      .material = wall,
      .tile_size = ARENA_TILE,
      .position = {0.0f, 6.5f, 0.0f},
      .detail = 0.45f,
      .collider_size = {2.0f, 13.0f, 2.0f},
    }
  );

  for (const auto height : {5.5f, 9.0f}) {
    specs.push_back(
      PieceSpec{
        .name = "spindle_halo",
        .kind = ShapeKind::Ring,
        .size = {4.4f, 0.12f, 4.4f},
        .material = MaterialKind::GlowRed,
        .position = {0.0f, height, 0.0f},
        .is_solid = false,
        .is_shadow_caster = false,
        .detail = 0.9f,
      }
    );
  }

  specs.push_back(monolith({-9.0f, -13.5f}, MID_Y));
  specs.push_back(monolith({7.5f, -9.5f}, MID_Y));
  specs.push_back(monolith({-20.5f, -8.5f}, MID_Y));
  specs.push_back(monolith({18.5f, 3.0f}, MID_Y));
  specs.push_back(monolith({13.0f, 10.0f}, MID_Y, 4.0f));
  specs.push_back(monolith({-12.0f, 10.5f}, MID_Y, 4.0f));
  specs.push_back(monolith({19.0f, -13.5f}, UPPER_Y, 3.0f));

  specs.push_back(column({-2.5f, 4.5f}, 0.0f, 0.7f, 2.2f));
  specs.push_back(column({-3.4f, 5.3f}, 0.0f, 0.5f, 1.3f));
  specs.push_back(column({3.0f, -4.2f}, 0.0f, 0.7f, 3.0f));
  specs.push_back(column({3.9f, -5.0f}, 0.0f, 0.5f, 1.6f));
  specs.push_back(column({-12.0f, 14.2f}, 0.0f, 0.8f, 2.5f));
  specs.push_back(column({-11.0f, 13.8f}, 0.0f, 0.5f, 1.4f));
  specs.push_back(column({8.0f, 17.9f}, 0.0f, 0.8f, 2.5f));
  specs.push_back(column({9.0f, 18.3f}, 0.0f, 0.5f, 1.4f));

  constexpr auto rim_y = MID_Y - 0.45f;
  specs.push_back(conduit_x({-9.0f, 9.0f}, rim_y, -7.0f, 1.0f));
  specs.push_back(conduit_x({-9.0f, -2.5f}, rim_y, 7.0f, -1.0f));
  specs.push_back(conduit_x({2.5f, 9.0f}, rim_y, 7.0f, -1.0f));
  specs.push_back(conduit_z({-7.0f, -2.0f}, rim_y, -9.0f, 1.0f));
  specs.push_back(conduit_z({2.0f, 7.0f}, rim_y, -9.0f, 1.0f));
  specs.push_back(conduit_z({-7.0f, 7.0f}, rim_y, 9.0f, -1.0f));
  specs.push_back(conduit_x({-22.0f, -2.5f}, rim_y, 13.0f, 1.0f));
  specs.push_back(conduit_x({2.5f, 22.0f}, rim_y, 13.0f, 1.0f));

  constexpr auto band_y = 10.0f;
  specs.push_back(conduit_x({-28.0f, 28.0f}, band_y, -16.0f, 1.0f));
  specs.push_back(conduit_x({-28.0f, 28.0f}, band_y, 19.0f, -1.0f));
  specs.push_back(conduit_z({-16.0f, 19.0f}, band_y, -28.0f, 1.0f));
  specs.push_back(conduit_z({-16.0f, 19.0f}, band_y, 28.0f, -1.0f));

  constexpr auto upper_rim_y = UPPER_Y - 0.45f;
  specs.push_back(conduit_x({12.0f, 28.0f}, upper_rim_y, -8.0f, 1.0f));
  specs.push_back(conduit_z({-16.0f, -8.0f}, upper_rim_y, 12.0f, -1.0f));
  specs.push_back(conduit_z({2.0f, 13.0f}, upper_rim_y, -19.0f, 1.0f));
  specs.push_back(conduit_x({-28.0f, -19.0f}, upper_rim_y, 2.0f, -1.0f));

  return specs;
}

static auto build_ramps() -> std::array<RampSpec, 4> {
  constexpr auto half_pi = glm::half_pi<f32>();
  return {{
    {.name = "kiln_west", .low_center = {-9.0f, 0.0f, 0.0f}, .yaw = -half_pi, .width = 4.0f},
    {.name = "trench_east", .low_center = {12.0f, 0.0f, 16.0f}, .yaw = half_pi, .width = 6.0f},
    {.name = "corona", .low_center = {13.5f, MID_Y, 2.0f}, .yaw = glm::pi<f32>(), .width = 3.0f},
    {.name = "eclipse", .low_center = {-26.5f, MID_Y, -8.0f}, .yaw = 0.0f, .width = 3.0f},
  }};
}

static auto build_lights() -> std::array<LightSpec, 12> {
  const auto red = glm::vec3(1.0f, 0.16f, 0.08f);
  const auto amber = glm::vec3(1.0f, 0.55f, 0.2f);
  const auto cold = glm::vec3(0.45f, 0.65f, 1.0f);
  return {{
    {.position = {-6.5f, 2.6f, -5.0f}, .color = red},
    {.position = {6.5f, 2.6f, 5.0f}, .color = red},
    {.position = {0.0f, 7.0f, 2.6f}, .color = red, .intensity = 16.0f, .radius = 12.0f},
    {.position = {0.0f, 7.0f, -2.6f}, .color = red, .intensity = 16.0f, .radius = 12.0f},
    {.position = {-14.0f, 2.6f, 15.0f}, .color = red},
    {.position = {4.0f, 2.6f, 15.0f}, .color = red},
    {.position = {0.0f, 2.4f, 10.0f}, .color = amber, .intensity = 8.0f, .radius = 7.0f},
    {.position = {-10.0f, 7.0f, -12.0f}, .color = cold},
    {.position = {25.5f, 6.6f, 0.0f}, .color = cold, .intensity = 8.0f, .radius = 8.0f},
    {.position = {20.0f, 10.5f, -12.0f}, .color = amber, .intensity = 10.0f},
    {.position = {-24.0f, 10.5f, 9.0f}, .color = cold, .intensity = 10.0f},
    {.position = {16.0f, 7.0f, 9.0f}, .color = cold, .intensity = 8.0f},
  }};
}

static auto build_nav_layout() -> ankerl::svector<NavSpec, 96> {
  auto specs = ankerl::svector<NavSpec, 96>();
  const auto add = [&specs](glm::vec3 position, bool is_cover = false) {
    specs.push_back(NavSpec{.position = position, .is_cover = is_cover});
  };

  // kiln
  add({-6.0f, 0.0f, 0.0f});
  add({-4.5f, 0.0f, -3.5f});
  add({0.0f, 0.0f, -4.5f});
  add({6.0f, 0.0f, -3.0f});
  add({4.5f, 0.0f, 3.0f});
  add({0.0f, 0.0f, 4.5f});
  add({-2.6f, 0.0f, 6.2f}, true);
  add({4.6f, 0.0f, -5.6f}, true);

  // kiln west ramp
  add({-9.0f, 0.0f, 0.0f});
  add({-14.0f, 2.0f, 0.0f});
  add({-19.0f, MID_Y, 0.0f});
  add({-22.0f, MID_Y, 0.0f});

  // passage and trench
  add({0.0f, 0.0f, 7.5f});
  add({0.0f, 0.0f, 10.0f});
  add({0.0f, 0.0f, 13.5f});
  add({-18.0f, 0.0f, 16.0f});
  add({-12.0f, 0.0f, 16.5f});
  add({-6.0f, 0.0f, 16.0f});
  add({0.0f, 0.0f, 16.0f});
  add({6.0f, 0.0f, 16.0f});
  add({12.0f, 0.0f, 16.0f});
  add({17.0f, 2.0f, 16.0f});
  add({22.0f, MID_Y, 16.0f});
  add({25.0f, MID_Y, 16.0f});
  add({-13.6f, 0.0f, 14.6f}, true);
  add({9.6f, 0.0f, 17.4f}, true);

  // north gallery
  add({-24.0f, MID_Y, -12.0f});
  add({-16.0f, MID_Y, -11.5f});
  add({-9.0f, MID_Y, -11.0f});
  add({-3.0f, MID_Y, -11.5f});
  add({4.0f, MID_Y, -11.5f});
  add({9.5f, MID_Y, -12.0f});
  add({-9.0f, MID_Y, -15.0f}, true);
  add({9.4f, MID_Y, -9.5f}, true);

  // west side
  add({-22.0f, MID_Y, -5.0f});
  add({-14.0f, MID_Y, -4.5f});
  add({-18.4f, MID_Y, -8.5f}, true);
  add({-14.0f, MID_Y, 4.5f});

  // south walk
  add({-14.0f, MID_Y, 9.0f});
  add({-6.0f, MID_Y, 10.0f});
  add({0.0f, MID_Y, 10.0f});
  add({6.0f, MID_Y, 10.0f});
  add({10.0f, MID_Y, 9.0f});
  add({17.0f, MID_Y, 10.0f});
  add({25.0f, MID_Y, 10.5f});
  add({-12.0f, MID_Y, 12.2f}, true);
  add({13.0f, MID_Y, 11.8f}, true);

  // east floor
  add({10.5f, MID_Y, -5.0f});
  add({10.5f, MID_Y, 4.0f});
  add({13.5f, MID_Y, 5.5f});
  add({19.0f, MID_Y, -4.0f});
  add({20.5f, MID_Y, 5.5f});
  add({25.5f, MID_Y, -5.0f});
  add({25.5f, MID_Y, 0.0f});
  add({25.5f, MID_Y, 5.0f});
  add({18.5f, MID_Y, 1.2f}, true);

  // corona ramp, balcony and gantry
  add({13.5f, MID_Y, 2.0f});
  add({13.5f, 6.0f, -3.0f});
  add({13.5f, UPPER_Y, -8.0f});
  add({15.0f, UPPER_Y, -12.0f});
  add({22.0f, UPPER_Y, -12.0f});
  add({25.5f, UPPER_Y, -10.0f});
  add({25.5f, UPPER_Y, -5.0f});
  add({25.5f, UPPER_Y, 0.0f});
  add({25.5f, UPPER_Y, 6.0f});
  add({19.0f, UPPER_Y, -15.0f}, true);

  // eclipse ramp and overlook
  add({-26.5f, MID_Y, -8.0f});
  add({-26.5f, 6.0f, -3.0f});
  add({-26.5f, UPPER_Y, 2.0f});
  add({-24.0f, UPPER_Y, 5.0f});
  add({-25.0f, UPPER_Y, 8.0f});
  add({-22.0f, UPPER_Y, 11.0f});
  add({-25.0f, UPPER_Y, 16.0f});
  return specs;
}

static auto add_map_entities(Scene& scene, AssetLibrary& assets, Arena& arena) -> void {
  constexpr auto half_pi = glm::half_pi<f32>();

  constexpr auto jump_pads = std::array<JumpPadInfo, 4>{{
    {.position = {7.0f, 0.0f, -5.0f}, .destination = {15.0f, UPPER_Y, -12.0f}, .flight_time = 1.5f},
    {.position = {-18.5f, 0.0f, 16.0f}, .destination = {-25.5f, UPPER_Y, 16.0f}, .flight_time = 1.6f},
    {.position = {-6.0f, 0.0f, 3.5f}, .destination = {-6.0f, MID_Y, 10.5f}, .flight_time = 1.2f},
    {.position = {26.0f, MID_Y, 11.5f}, .destination = {25.5f, UPPER_Y, 4.0f}, .flight_time = 1.2f},
  }};
  for (const auto& info : jump_pads) {
    arena.pieces.push_back(spawn_jump_pad(scene, assets, info));

    const auto from = static_cast<u32>(arena.nav_points.size());
    arena.nav_points.push_back(info.position);
    arena.nav_points.push_back(info.destination);
    arena.jump_links.push_back({from, from + 1});
  }

  constexpr auto speed_pads = std::array<SpeedPadInfo, 3>{{
    {.position = {2.0f, MID_Y, -11.5f}, .yaw = half_pi},
    {.position = {-6.0f, 0.0f, 16.0f}, .yaw = -half_pi},
    {.position = {13.5f, MID_Y, 5.5f}, .yaw = 0.0f},
  }};
  for (const auto& info : speed_pads) {
    arena.pieces.push_back(spawn_speed_pad(scene, assets, info));
  }

  constexpr auto items = std::array<ItemSpawnerInfo, 24>{{
    {ItemKind::MegaHealth, {4.5f, 0.0f, 3.0f}},
    {ItemKind::RocketLauncher, {-4.5f, 0.0f, -3.5f}},
    {ItemKind::HeavyArmor, {22.0f, UPPER_Y, -12.0f}},
    {ItemKind::Railgun, {-25.0f, UPPER_Y, 8.0f}},
    {ItemKind::Shotgun, {-3.0f, MID_Y, -11.5f}},
    {ItemKind::LightningGun, {25.5f, MID_Y, 0.0f}},
    {ItemKind::GrenadeLauncher, {15.0f, 0.0f, 16.5f}},
    {ItemKind::PlasmaGun, {17.5f, UPPER_Y, -9.0f}},
    {ItemKind::ArmorShard, {2.0f, 0.0f, 16.0f}},
    {ItemKind::ArmorShard, {5.0f, 0.0f, 16.0f}},
    {ItemKind::ArmorShard, {8.0f, 0.0f, 16.0f}},
    {ItemKind::ArmorShard, {-12.0f, MID_Y, -11.5f}},
    {ItemKind::ArmorShard, {-15.0f, MID_Y, -11.5f}},
    {ItemKind::ArmorShard, {-18.0f, MID_Y, -11.5f}},
    {ItemKind::ArmorShard, {25.5f, UPPER_Y, 6.5f}},
    {ItemKind::ArmorShard, {-25.0f, UPPER_Y, 16.5f}},
    {ItemKind::HealthSmall, {-15.0f, MID_Y, 6.0f}},
    {ItemKind::HealthSmall, {-25.0f, MID_Y, -13.5f}},
    {ItemKind::HealthSmall, {19.0f, MID_Y, -4.0f}},
    {ItemKind::HealthSmall, {0.0f, 0.0f, 10.0f}},
    {ItemKind::HealthSmall, {25.0f, MID_Y, 16.0f}},
    {ItemKind::HealthSmall, {-14.0f, 0.0f, 17.5f}},
    {ItemKind::HealthMedium, {0.0f, MID_Y, 10.0f}},
    {ItemKind::HealthMedium, {-22.0f, MID_Y, -4.5f}},
  }};
  for (const auto& info : items) {
    arena.pieces.push_back(spawn_item_spawner(scene, assets, info));
  }
}

static auto add_piece(Scene& scene, AssetLibrary& assets, Arena& arena, const PieceSpec& spec, usize& counter)
  -> void {
  const auto is_round = spec.kind == ShapeKind::Cylinder || spec.kind == ShapeKind::HexColumn;
  const auto half_extents = is_round ? glm::vec3(spec.size.x, spec.size.y * 0.5f, spec.size.z) : spec.size * 0.5f;
  const auto has_collider_size = glm::length(spec.collider_size) > 0.0f;
  const auto collider_half = has_collider_size ? spec.collider_size * 0.5f : half_extents;

  const auto model = assets.model(
    ShapeKey{.kind = spec.kind, .size = spec.size, .tile_size = spec.tile_size, .detail = spec.detail}
  );
  const auto name = fmt::format("arena_{}_{}", spec.name, counter++);
  const auto entity = assets.spawn_mesh(
    scene,
    MeshSpawnInfo{
      .name = name,
      .model_uuid = model,
      .material = spec.material,
      .position = spec.position,
      .half_extents = half_extents,
      .cast_shadows = spec.is_shadow_caster,
    }
  );
  if (spec.is_solid) {
    make_static(entity, collider_half);
  }

  arena.pieces.push_back(entity);
}

static auto add_ramp(Scene& scene, AssetLibrary& assets, Arena& arena, const RampSpec& spec, usize& counter)
  -> void {
  const auto up = glm::vec3(0.0f, 1.0f, 0.0f);
  const auto turn = glm::angleAxis(spec.yaw, up);
  const auto along = turn * glm::vec3(0.0f, 0.0f, 1.0f);
  const auto half_width = spec.width * 0.5f;
  const auto surface_middle = spec.low_center + along * (RAMP_RUN * 0.5f) + up * (TIER_HEIGHT * 0.5f);

  const auto model = assets.model(
    ShapeKey{.kind = ShapeKind::Ramp, .size = {spec.width, TIER_HEIGHT, RAMP_RUN}, .tile_size = ARENA_TILE}
  );
  arena.pieces.push_back(
    assets.spawn_mesh(
      scene,
      MeshSpawnInfo{
        .name = fmt::format("arena_ramp_{}_{}", spec.name, counter++),
        .model_uuid = model,
        .material = MaterialKind::ArenaFloor,
        .position = surface_middle,
        .rotation = turn,
        .half_extents = {half_width, TIER_HEIGHT * 0.5f, RAMP_RUN * 0.5f},
      }
    )
  );

  const auto slope = std::atan2(TIER_HEIGHT, RAMP_RUN);
  const auto length = std::hypot(RAMP_RUN, TIER_HEIGHT);
  const auto tilt = turn * glm::angleAxis(-slope, glm::vec3(1.0f, 0.0f, 0.0f));
  const auto normal = tilt * up;
  arena.pieces.push_back(
    add_static_collider(
      scene,
      fmt::format("arena_ramp_slab_{}", counter++),
      surface_middle - normal * RAMP_SLAB_HALF_THICKNESS,
      tilt,
      {half_width, RAMP_SLAB_HALF_THICKNESS, length * 0.5f}
    )
  );

  // keeps anyone from walking under the slab from the side
  const auto segment = RAMP_RUN / static_cast<f32>(RAMP_FILL_SEGMENTS);
  for (i32 i = 1; i < RAMP_FILL_SEGMENTS; i++) {
    const auto height = TIER_HEIGHT / RAMP_RUN * segment * static_cast<f32>(i) - 0.03f;
    const auto center = spec.low_center + along * (segment * (static_cast<f32>(i) + 0.5f)) + up * (height * 0.5f);
    arena.pieces.push_back(
      add_static_collider(
        scene,
        fmt::format("arena_ramp_fill_{}", counter++),
        center,
        turn,
        {half_width, height * 0.5f, segment * 0.5f}
      )
    );
  }
}

static auto add_light(Scene& scene, Arena& arena, const LightSpec& spec, usize& counter) -> void {
  const auto entity = scene.create_entity(fmt::format("arena_light_{}", counter++), true);
  entity.set<TransformComponent>({.position = spec.position});
  entity.set<LightComponent>(
    {.type = LightComponent::LightType::Point,
     .color = spec.color,
     .intensity = spec.intensity,
     .radius = spec.radius,
     .cast_shadows = false}
  );
  arena.pieces.push_back(entity);
}

static auto make_spawn(glm::vec3 floor) -> SpawnPoint {
  return SpawnPoint{.position = floor + glm::vec3(0.0f, SPAWN_LIFT, 0.0f), .yaw = std::atan2(floor.x, floor.z)};
}

auto build_arena(Scene& scene, AssetLibrary& assets) -> Arena {
  ZoneScoped;

  auto arena = Arena{};
  auto counter = usize{0};
  for (const auto& spec : build_layout()) {
    add_piece(scene, assets, arena, spec, counter);
  }

  for (const auto& spec : build_ramps()) {
    add_ramp(scene, assets, arena, spec, counter);
  }

  for (const auto& spec : build_lights()) {
    add_light(scene, arena, spec, counter);
  }

  add_map_entities(scene, assets, arena);

  for (const auto& spec : build_nav_layout()) {
    arena.nav_points.push_back(spec.position);
    if (spec.is_cover) {
      arena.cover_points.push_back(spec.position);
    }
  }

  // free for all, both sides share the points and only the opening one differs
  constexpr auto spawns = std::array<glm::vec3, 8>{{
    {-24.0f, MID_Y, -13.0f},
    {8.5f, MID_Y, -14.0f},
    {-16.0f, MID_Y, 10.5f},
    {-14.0f, 0.0f, 17.0f},
    {20.0f, MID_Y, 6.0f},
    {-23.0f, MID_Y, -1.0f},
    {25.5f, MID_Y, -5.5f},
    {25.0f, MID_Y, 16.0f},
  }};
  for (const auto& floor : spawns) {
    arena.player_spawns.push_back(make_spawn(floor));
  }

  arena.bot_spawns.assign(arena.player_spawns.rbegin(), arena.player_spawns.rend());

  OX_LOG_INFO(
    "Solar Crypt built: {} pieces, {} nav points, {} cover points",
    arena.pieces.size(),
    arena.nav_points.size(),
    arena.cover_points.size()
  );
  return arena;
}

static auto is_floor_walkable(const Scene& scene, glm::vec3 from, glm::vec3 to) -> bool {
  const auto length = glm::length(to - from);
  const auto steps = std::max(1, static_cast<i32>(std::ceil(length / NAV_FLOOR_SAMPLE_STEP)));
  for (i32 i = 0; i <= steps; i++) {
    const auto point = glm::mix(from, to, static_cast<f32>(i) / static_cast<f32>(steps));
    const auto hit = raycast_static(scene, point + glm::vec3(0.0f, 0.6f, 0.0f), glm::vec3(0.0f, -1.0f, 0.0f), 1.4f);
    if (!hit.has_value() || std::abs(hit->point.y - point.y) > NAV_FLOOR_TOLERANCE) {
      return false;
    }
  }

  return true;
}

static auto is_link_clear(const Scene& scene, glm::vec3 from, glm::vec3 to) -> bool {
  const auto delta = to - from;
  const auto horizontal = glm::length(glm::vec2(delta.x, delta.z));
  if (horizontal > NAV_MAX_LINK_DISTANCE || std::abs(delta.y) > NAV_MAX_LINK_SLOPE * horizontal) {
    return false;
  }

  const auto distance = glm::length(delta);
  for (const auto height : {NAV_LOW_RAY_HEIGHT, NAV_HIGH_RAY_HEIGHT}) {
    if (raycast_static(scene, from + glm::vec3(0.0f, height, 0.0f), delta, distance).has_value()) {
      return false;
    }
  }

  return is_floor_walkable(scene, from, to);
}

auto link_nav_points(Arena& arena, Scene& scene) -> void {
  ZoneScoped;

  const auto count = arena.nav_points.size();
  arena.nav_links.assign(count, std::vector<u32>{});
  for (usize i = 0; i < count; i++) {
    for (usize j = i + 1; j < count; j++) {
      if (is_link_clear(scene, arena.nav_points[i], arena.nav_points[j])) {
        arena.nav_links[i].push_back(static_cast<u32>(j));
        arena.nav_links[j].push_back(static_cast<u32>(i));
      }
    }
  }

  for (const auto& link : arena.jump_links) {
    arena.nav_links[link[0]].push_back(link[1]);
  }

  auto link_total = usize{0};
  for (usize i = 0; i < count; i++) {
    link_total += arena.nav_links[i].size();
    if (arena.nav_links[i].empty()) {
      OX_LOG_WARN(
        "Nav point {} at ({:.1f}, {:.1f}, {:.1f}) has no links",
        i,
        arena.nav_points[i].x,
        arena.nav_points[i].y,
        arena.nav_points[i].z
      );
    }
  }

  OX_LOG_INFO("Linked {} nav points with {} directed links", count, link_total);
}

auto choose_spawn(
  const Scene& scene, std::span<const SpawnPoint> candidates, glm::vec3 enemy_eye, bool is_enemy_alive, Rng& rng
) -> SpawnPoint {
  if (candidates.empty()) {
    return SpawnPoint{};
  }

  if (!is_enemy_alive) {
    return candidates[static_cast<usize>(rng.range_int(0, static_cast<i32>(candidates.size()) - 1))];
  }

  auto hidden = ankerl::svector<usize, 8>();
  for (usize i = 0; i < candidates.size(); i++) {
    const auto target = candidates[i].position + glm::vec3(0.0f, SPAWN_VISIBILITY_HEIGHT, 0.0f);
    const auto to_target = target - enemy_eye;
    if (raycast_static(scene, enemy_eye, to_target, glm::length(to_target)).has_value()) {
      hidden.push_back(i);
    }
  }

  auto pool = ankerl::svector<usize, 8>();
  if (hidden.empty()) {
    for (usize i = 0; i < candidates.size(); i++) {
      pool.push_back(i);
    }
  } else {
    pool = hidden;
  }

  auto best_distance = 0.0f;
  for (const auto index : pool) {
    best_distance = std::max(best_distance, glm::distance(candidates[index].position, enemy_eye));
  }

  auto best = ankerl::svector<usize, 8>();
  for (const auto index : pool) {
    if (glm::distance(candidates[index].position, enemy_eye) >= best_distance - SPAWN_TIE_DISTANCE) {
      best.push_back(index);
    }
  }

  return candidates[best[static_cast<usize>(rng.range_int(0, static_cast<i32>(best.size()) - 1))]];
}

auto choose_spawn(
  const Scene& scene, std::span<const SpawnPoint> candidates, std::span<const glm::vec3> enemy_eyes, Rng& rng
) -> SpawnPoint {
  if (candidates.empty()) {
    return SpawnPoint{};
  }

  if (enemy_eyes.empty()) {
    return candidates[static_cast<usize>(rng.range_int(0, static_cast<i32>(candidates.size()) - 1))];
  }

  const auto nearest_distance = [&](const SpawnPoint& candidate) -> f32 {
    auto nearest = std::numeric_limits<f32>::max();
    for (const auto& eye : enemy_eyes) {
      nearest = std::min(nearest, glm::distance(candidate.position, eye));
    }

    return nearest;
  };

  const auto is_seen = [&](const SpawnPoint& candidate) -> bool {
    const auto target = candidate.position + glm::vec3(0.0f, SPAWN_VISIBILITY_HEIGHT, 0.0f);
    for (const auto& eye : enemy_eyes) {
      const auto to_target = target - eye;
      if (!raycast_static(scene, eye, to_target, glm::length(to_target)).has_value()) {
        return true;
      }
    }

    return false;
  };

  auto pool = ankerl::svector<usize, 16>();
  for (usize i = 0; i < candidates.size(); i++) {
    if (!is_seen(candidates[i])) {
      pool.push_back(i);
    }
  }

  // every spawn is in somebody's view, the farthest one from the closest enemy still wins
  if (pool.empty()) {
    for (usize i = 0; i < candidates.size(); i++) {
      pool.push_back(i);
    }
  }

  auto best_distance = 0.0f;
  for (const auto index : pool) {
    best_distance = std::max(best_distance, nearest_distance(candidates[index]));
  }

  auto best = ankerl::svector<usize, 16>();
  for (const auto index : pool) {
    if (nearest_distance(candidates[index]) >= best_distance - SPAWN_TIE_DISTANCE) {
      best.push_back(index);
    }
  }

  return candidates[best[static_cast<usize>(rng.range_int(0, static_cast<i32>(best.size()) - 1))]];
}

auto nearest_nav_point(const Arena& arena, glm::vec3 position) -> u32 {
  auto best = u32{0};
  auto best_distance = std::numeric_limits<f32>::max();
  for (usize i = 0; i < arena.nav_points.size(); i++) {
    const auto delta = arena.nav_points[i] - position;
    const auto distance = delta.x * delta.x + delta.y * delta.y * 4.0f + delta.z * delta.z;
    if (distance < best_distance) {
      best_distance = distance;
      best = static_cast<u32>(i);
    }
  }

  return best;
}

auto find_path(const Arena& arena, u32 from, u32 to) -> ankerl::svector<u32, 32> {
  constexpr auto unseen = u8{0};
  constexpr auto open = u8{1};
  constexpr auto closed = u8{2};
  constexpr auto no_parent = std::numeric_limits<u32>::max();

  const auto count = arena.nav_points.size();
  if (from >= count || to >= count || arena.nav_links.size() != count) {
    return {};
  }

  auto cost = ankerl::svector<f32, 96>();
  auto state = ankerl::svector<u8, 96>();
  auto parent = ankerl::svector<u32, 96>();
  for (usize i = 0; i < count; i++) {
    cost.push_back(std::numeric_limits<f32>::max());
    state.push_back(unseen);
    parent.push_back(no_parent);
  }

  cost[from] = 0.0f;
  state[from] = open;
  while (true) {
    auto current = no_parent;
    auto best_score = std::numeric_limits<f32>::max();
    for (usize i = 0; i < count; i++) {
      if (state[i] != open) {
        continue;
      }

      const auto score = cost[i] + glm::distance(arena.nav_points[i], arena.nav_points[to]);
      if (score < best_score) {
        best_score = score;
        current = static_cast<u32>(i);
      }
    }

    if (current == no_parent) {
      break;
    }

    if (current == to) {
      break;
    }

    state[current] = closed;
    for (const auto neighbor : arena.nav_links[current]) {
      if (state[neighbor] == closed) {
        continue;
      }

      const auto next_cost = cost[current] + glm::distance(arena.nav_points[current], arena.nav_points[neighbor]);
      if (state[neighbor] == unseen || next_cost < cost[neighbor]) {
        cost[neighbor] = next_cost;
        parent[neighbor] = current;
        state[neighbor] = open;
      }
    }
  }

  auto path = ankerl::svector<u32, 32>();
  if (from != to && parent[to] == no_parent) {
    return path;
  }

  for (auto node = to; node != no_parent; node = parent[node]) {
    path.push_back(node);
  }

  std::ranges::reverse(path);
  return path;
}
} // namespace ox::shooter
