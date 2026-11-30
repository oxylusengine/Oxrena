#include "Q3Map.hpp"

#include <algorithm>
#include <ankerl/svector.h>
#include <ankerl/unordered_dense.h>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <expected>
#include <format>
#include <fstream>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/trigonometric.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <limits>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "Core/Option.hpp"
#include "Utils/Log.hpp"

namespace ox::shooter {
static_assert(std::endian::native == std::endian::little, "the bsp reader assumes a little endian host");

constexpr auto LUMP_COUNT = 17uz;
constexpr auto HEADER_SIZE = 8 + LUMP_COUNT * 8;
constexpr auto LUMP_ENTITIES = 0uz;
constexpr auto LUMP_SHADERS = 1uz;
constexpr auto LUMP_PLANES = 2uz;
constexpr auto LUMP_MODELS = 7uz;
constexpr auto LUMP_BRUSHES = 8uz;
constexpr auto LUMP_BRUSHSIDES = 9uz;
constexpr auto LUMP_DRAWVERTS = 10uz;
constexpr auto LUMP_DRAWINDEXES = 11uz;
constexpr auto LUMP_SURFACES = 13uz;

constexpr auto MAX_FILE_SIZE = 512uz * 1024 * 1024;
constexpr auto MAX_COORDINATE = 1.0e6f;
constexpr auto MAX_ENTITIES = 65536uz;
constexpr auto MAX_ENTITY_FIELDS = 256uz;
constexpr auto MAX_BRUSH_SIDES = 128;

constexpr auto SURFACE_PLANAR = 1;
constexpr auto SURFACE_PATCH = 2;
constexpr auto SURFACE_SOUP = 3;

constexpr auto CONTENTS_SOLID = 0x1;
constexpr auto CONTENTS_LAVA = 0x8;
constexpr auto CONTENTS_FOG = 0x40;
constexpr auto CONTENTS_PLAYERCLIP = 0x10000;
constexpr auto CONTENTS_TRIGGER = 0x40000000;
constexpr auto SURF_SKY = 0x4;
constexpr auto SURF_NODRAW = 0x80;
constexpr auto SURF_NONSOLID = 0x4000;

constexpr auto PATCH_STEPS = 8;
constexpr auto PATCH_MAX_CONTROL = 63;
constexpr auto MESH_CELL_METERS = 16.0f;
constexpr auto MESH_VERTEX_CAP = 65535uz - 65535uz % 3;
constexpr auto DEGENERATE_AREA = 1.0e-7f;
constexpr auto HULL_EPSILON = 0.01;
constexpr auto HULL_MIN_VOLUME = 1.0e-6f;

constexpr auto PLAYER_FEET_UNITS = 24.0f;
constexpr auto ITEM_FLOOR_UNITS = 15.0f;
constexpr auto LAVA_CLUSTER_METERS = 5.0f;
constexpr auto LAMP_CLUSTER_METERS = 1.5f;
constexpr auto MAX_LIGHTS = 48uz;
constexpr auto PAD_MIN_FLIGHT_TIME = 0.4f;
constexpr auto PAD_HORIZONTAL_SPEED = 12.0f;
constexpr auto NAV_DEDUPE_METERS = 1.0f;

struct Q3Shader {
  std::string name = {};
  i32 surface_flags = 0;
  i32 content_flags = 0;
};

struct Q3Plane {
  glm::dvec3 normal = {};
  f64 dist = 0.0;
};

struct Q3Model {
  glm::vec3 mins = {};
  glm::vec3 maxs = {};
  i32 first_surface = 0;
  i32 num_surfaces = 0;
  i32 first_brush = 0;
  i32 num_brushes = 0;
};

struct Q3Brush {
  i32 first_side = 0;
  i32 num_sides = 0;
  i32 shader = 0;
};

// game space already
struct Q3Vertex {
  glm::vec3 position = {};
  glm::vec3 normal = {};
};

struct Q3Surface {
  i32 shader = 0;
  i32 type = 0;
  i32 first_vert = 0;
  i32 num_verts = 0;
  i32 first_index = 0;
  i32 num_indexes = 0;
  i32 patch_width = 0;
  i32 patch_height = 0;
};

struct Q3Bsp {
  std::string entities = {};
  std::vector<Q3Shader> shaders = {};
  std::vector<Q3Plane> planes = {};
  std::vector<Q3Model> models = {};
  std::vector<Q3Brush> brushes = {};
  std::vector<i32> side_planes = {};
  std::vector<Q3Vertex> vertices = {};
  std::vector<i32> indexes = {};
  std::vector<Q3Surface> surfaces = {};
};

struct Entity {
  std::vector<std::pair<std::string, std::string>> fields = {};

  auto get(this const Entity& self, std::string_view key) -> std::string_view {
    for (const auto& [name, value] : self.fields) {
      if (name == key) {
        return value;
      }
    }

    return {};
  }
};

struct ShaderInfo {
  bool is_drawn = false;
  bool is_solid = false;
  bool is_fog = false;
  MaterialKind material = MaterialKind::HellStone;
};

enum class ModelRole : u8 { None, Render, Trigger };

struct Triangle {
  std::array<glm::vec3, 3> positions = {};
  std::array<glm::vec3, 3> normals = {};
};

struct PatchGrid {
  std::vector<glm::vec3> positions = {};
  std::vector<glm::vec3> normals = {};
  i32 columns = 0;
  i32 rows = 0;
};

struct LightCluster {
  glm::vec3 weighted = {};
  glm::vec3 normal = {};
  f32 area = 0.0f;
};

struct OpenChunk {
  usize mesh = 0;
  u32 part = 0;
};

static auto to_game(glm::vec3 q3) -> glm::vec3 {
  return glm::vec3(q3.x, q3.z, -q3.y) / Q3_UNITS_PER_METER;
}

static auto to_game_direction(glm::vec3 q3) -> glm::vec3 {
  return glm::vec3(q3.x, q3.z, -q3.y);
}

static auto read_i32(std::span<const u8> bytes, usize offset) -> i32 {
  auto value = i32(0);
  std::memcpy(&value, bytes.data() + offset, sizeof(i32));
  return value;
}

static auto read_f32(std::span<const u8> bytes, usize offset) -> f32 {
  auto value = 0.0f;
  std::memcpy(&value, bytes.data() + offset, sizeof(f32));
  return value;
}

static auto read_vec3(std::span<const u8> bytes, usize offset) -> glm::vec3 {
  return {read_f32(bytes, offset), read_f32(bytes, offset + 4), read_f32(bytes, offset + 8)};
}

static auto is_finite(glm::vec3 v) -> bool {
  return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) && std::abs(v.x) < MAX_COORDINATE &&
         std::abs(v.y) < MAX_COORDINATE && std::abs(v.z) < MAX_COORDINATE;
}

static auto is_range_valid(i32 first, i32 count, usize total) -> bool {
  return first >= 0 && count >= 0 && static_cast<i64>(first) + count <= static_cast<i64>(total);
}

static auto get_lump(std::span<const u8> file, usize index, usize stride)
  -> std::expected<std::span<const u8>, std::string> {
  const auto offset = read_i32(file, 8 + index * 8);
  const auto length = read_i32(file, 12 + index * 8);
  if (offset < 0 || length < 0 || static_cast<usize>(offset) + static_cast<usize>(length) > file.size()) {
    return std::unexpected(std::format("lump {} is outside the file", index));
  }

  if (stride > 1 && static_cast<usize>(length) % stride != 0) {
    return std::unexpected(std::format("lump {} has a size that is not a multiple of {}", index, stride));
  }

  return file.subspan(static_cast<usize>(offset), static_cast<usize>(length));
}

static auto parse_bsp(std::span<const u8> file) -> std::expected<Q3Bsp, std::string> {
  if (file.size() < HEADER_SIZE) {
    return std::unexpected("file is too small for a bsp header");
  }

  if (std::memcmp(file.data(), "IBSP", 4) != 0) {
    return std::unexpected("not an IBSP file");
  }

  if (read_i32(file, 4) != 46) {
    return std::unexpected(std::format("unsupported bsp version {}, expected 46", read_i32(file, 4)));
  }

  auto bsp = Q3Bsp{};

  const auto entities = get_lump(file, LUMP_ENTITIES, 1);
  if (!entities) {
    return std::unexpected(entities.error());
  }

  bsp.entities.assign(reinterpret_cast<const c8*>(entities->data()), entities->size());
  if (const auto end = bsp.entities.find('\0'); end != std::string::npos) {
    bsp.entities.resize(end);
  }

  const auto shaders = get_lump(file, LUMP_SHADERS, 72);
  if (!shaders) {
    return std::unexpected(shaders.error());
  }

  for (usize offset = 0; offset < shaders->size(); offset += 72) {
    const auto* name = reinterpret_cast<const c8*>(shaders->data() + offset);
    auto length = 0uz;
    while (length < 64 && name[length] != '\0') {
      ++length;
    }

    bsp.shaders.emplace_back(
      Q3Shader{
        .name = std::string(name, length),
        .surface_flags = read_i32(*shaders, offset + 64),
        .content_flags = read_i32(*shaders, offset + 68),
      }
    );
  }

  const auto planes = get_lump(file, LUMP_PLANES, 16);
  if (!planes) {
    return std::unexpected(planes.error());
  }

  for (usize offset = 0; offset < planes->size(); offset += 16) {
    const auto normal = glm::dvec3(read_vec3(*planes, offset));
    const auto dist = static_cast<f64>(read_f32(*planes, offset + 12));
    if (!std::isfinite(normal.x) || !std::isfinite(normal.y) || !std::isfinite(normal.z) || !std::isfinite(dist)) {
      return std::unexpected("a plane has a non finite value");
    }

    const auto length = glm::length(normal);
    if (length > 1.0e-6) {
      bsp.planes.emplace_back(Q3Plane{.normal = normal / length, .dist = dist / length});
    } else {
      bsp.planes.emplace_back(Q3Plane{.normal = {}, .dist = dist});
    }
  }

  const auto models = get_lump(file, LUMP_MODELS, 40);
  const auto brushes = get_lump(file, LUMP_BRUSHES, 12);
  const auto sides = get_lump(file, LUMP_BRUSHSIDES, 8);
  const auto verts = get_lump(file, LUMP_DRAWVERTS, 44);
  const auto indexes = get_lump(file, LUMP_DRAWINDEXES, 4);
  const auto surfaces = get_lump(file, LUMP_SURFACES, 104);
  for (const auto* lump : {&models, &brushes, &sides, &verts, &indexes, &surfaces}) {
    if (!*lump) {
      return std::unexpected(lump->error());
    }
  }

  for (usize offset = 0; offset < sides->size(); offset += 8) {
    const auto plane = read_i32(*sides, offset);
    if (plane < 0 || static_cast<usize>(plane) >= bsp.planes.size()) {
      return std::unexpected("a brush side references a missing plane");
    }

    bsp.side_planes.emplace_back(plane);
  }

  for (usize offset = 0; offset < brushes->size(); offset += 12) {
    const auto brush = Q3Brush{
      .first_side = read_i32(*brushes, offset),
      .num_sides = read_i32(*brushes, offset + 4),
      .shader = read_i32(*brushes, offset + 8),
    };
    if (!is_range_valid(brush.first_side, brush.num_sides, bsp.side_planes.size())) {
      return std::unexpected("a brush references sides outside the lump");
    }

    if (brush.shader < 0 || static_cast<usize>(brush.shader) >= bsp.shaders.size()) {
      return std::unexpected("a brush references a missing shader");
    }

    bsp.brushes.emplace_back(brush);
  }

  for (usize offset = 0; offset < verts->size(); offset += 44) {
    const auto position = read_vec3(*verts, offset);
    const auto normal = read_vec3(*verts, offset + 28);
    if (!is_finite(position)) {
      return std::unexpected("a vertex has a non finite or huge position");
    }

    bsp.vertices.emplace_back(
      Q3Vertex{.position = to_game(position), .normal = is_finite(normal) ? to_game_direction(normal) : glm::vec3(0.0f)}
    );
  }

  bsp.indexes.resize(indexes->size() / 4);
  if (!indexes->empty()) {
    std::memcpy(bsp.indexes.data(), indexes->data(), indexes->size());
  }

  for (usize offset = 0; offset < surfaces->size(); offset += 104) {
    const auto surface = Q3Surface{
      .shader = read_i32(*surfaces, offset),
      .type = read_i32(*surfaces, offset + 8),
      .first_vert = read_i32(*surfaces, offset + 12),
      .num_verts = read_i32(*surfaces, offset + 16),
      .first_index = read_i32(*surfaces, offset + 20),
      .num_indexes = read_i32(*surfaces, offset + 24),
      .patch_width = read_i32(*surfaces, offset + 96),
      .patch_height = read_i32(*surfaces, offset + 100),
    };

    if (surface.shader < 0 || static_cast<usize>(surface.shader) >= bsp.shaders.size()) {
      return std::unexpected("a surface references a missing shader");
    }

    const auto is_geometry = surface.type == SURFACE_PLANAR || surface.type == SURFACE_PATCH ||
                             surface.type == SURFACE_SOUP;
    if (is_geometry) {
      if (!is_range_valid(surface.first_vert, surface.num_verts, bsp.vertices.size())) {
        return std::unexpected("a surface references vertices outside the lump");
      }

      if (surface.type != SURFACE_PATCH) {
        if (!is_range_valid(surface.first_index, surface.num_indexes, bsp.indexes.size()) ||
            surface.num_indexes % 3 != 0) {
          return std::unexpected("a surface references indexes outside the lump");
        }

        for (i32 i = 0; i < surface.num_indexes; ++i) {
          const auto index = bsp.indexes[static_cast<usize>(surface.first_index + i)];
          if (index < 0 || index >= surface.num_verts) {
            return std::unexpected("a surface index points outside its vertices");
          }
        }
      } else {
        const auto is_size_valid = [](i32 value) -> bool {
          return value >= 3 && value <= PATCH_MAX_CONTROL && value % 2 == 1;
        };
        if (!is_size_valid(surface.patch_width) || !is_size_valid(surface.patch_height) ||
            surface.patch_width * surface.patch_height > surface.num_verts) {
          return std::unexpected("a patch has an invalid control grid");
        }
      }
    }

    bsp.surfaces.emplace_back(surface);
  }

  for (usize offset = 0; offset < models->size(); offset += 40) {
    const auto model = Q3Model{
      .mins = read_vec3(*models, offset),
      .maxs = read_vec3(*models, offset + 12),
      .first_surface = read_i32(*models, offset + 24),
      .num_surfaces = read_i32(*models, offset + 28),
      .first_brush = read_i32(*models, offset + 32),
      .num_brushes = read_i32(*models, offset + 36),
    };

    if (!is_finite(model.mins) || !is_finite(model.maxs)) {
      return std::unexpected("a model has non finite bounds");
    }

    if (!is_range_valid(model.first_surface, model.num_surfaces, bsp.surfaces.size()) ||
        !is_range_valid(model.first_brush, model.num_brushes, bsp.brushes.size())) {
      return std::unexpected("a model references surfaces or brushes outside the lumps");
    }

    bsp.models.emplace_back(model);
  }

  if (bsp.models.empty()) {
    return std::unexpected("the map has no world model");
  }

  return bsp;
}

static auto parse_entities(std::string_view text) -> std::vector<Entity> {
  auto entities = std::vector<Entity>();
  auto pos = usize(0);

  const auto skip_space = [&]() -> void {
    while (pos < text.size() && (text[pos] == ' ' || text[pos] == '\t' || text[pos] == '\r' || text[pos] == '\n')) {
      ++pos;
    }
  };

  const auto read_quoted = [&](std::string& out) -> bool {
    if (pos >= text.size() || text[pos] != '"') {
      return false;
    }

    const auto end = text.find('"', pos + 1);
    if (end == std::string_view::npos) {
      return false;
    }

    out.assign(text.substr(pos + 1, end - pos - 1));
    pos = end + 1;
    return true;
  };

  while (entities.size() < MAX_ENTITIES) {
    skip_space();
    if (pos >= text.size() || text[pos] != '{') {
      break;
    }

    ++pos;
    auto entity = Entity{};
    auto is_closed = false;
    while (entity.fields.size() < MAX_ENTITY_FIELDS) {
      skip_space();
      if (pos < text.size() && text[pos] == '}') {
        ++pos;
        is_closed = true;
        break;
      }

      auto key = std::string();
      auto value = std::string();
      skip_space();
      if (!read_quoted(key)) {
        break;
      }

      skip_space();
      if (!read_quoted(value)) {
        break;
      }

      entity.fields.emplace_back(std::move(key), std::move(value));
    }

    if (!is_closed) {
      break;
    }

    entities.emplace_back(std::move(entity));
  }

  return entities;
}

static auto parse_float(std::string_view text) -> option<f32> {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }

  auto value = 0.0f;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
  if (result.ec != std::errc{} || !std::isfinite(value)) {
    return nullopt;
  }

  return value;
}

static auto parse_vec3(std::string_view text) -> option<glm::vec3> {
  auto result = glm::vec3(0.0f);
  for (i32 i = 0; i < 3; ++i) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
      text.remove_prefix(1);
    }

    const auto end = text.find_first_of(" \t");
    const auto value = parse_float(text.substr(0, end));
    if (!value.has_value()) {
      return nullopt;
    }

    result[i] = value.value();
    if (end == std::string_view::npos) {
      if (i != 2) {
        return nullopt;
      }

      break;
    }

    text.remove_prefix(end);
  }

  if (!is_finite(result)) {
    return nullopt;
  }

  return result;
}

static auto parse_model_index(std::string_view text, usize model_count) -> option<usize> {
  if (text.size() < 2 || text.front() != '*') {
    return nullopt;
  }

  auto value = 0u;
  const auto digits = text.substr(1);
  const auto result = std::from_chars(digits.data(), digits.data() + digits.size(), value);
  if (result.ec != std::errc{} || result.ptr != digits.data() + digits.size() || value == 0 || value >= model_count) {
    return nullopt;
  }

  return static_cast<usize>(value);
}

static auto starts_with_any(std::string_view text, std::span<const std::string_view> prefixes) -> bool {
  return std::ranges::any_of(prefixes, [&](std::string_view prefix) -> bool { return text.starts_with(prefix); });
}

static auto to_lower(std::string_view text) -> std::string {
  auto out = std::string(text);
  std::ranges::transform(out, out.begin(), [](c8 c) -> c8 {
    return c >= 'A' && c <= 'Z' ? static_cast<c8>(c - 'A' + 'a') : c;
  });
  return out;
}

static auto material_for_shader(std::string_view name) -> MaterialKind {
  constexpr auto lamps = std::array<std::string_view, 9>{
    "demonlt", "skulllight", "pentagram_light", "ql_pentlight", "flame", "storch", "pj_light", "ironcrossltbkgrd",
    "bouncepad",
  };
  constexpr auto rusts = std::array<std::string_view, 4>{"pitted_rust", "deeprust", "rustred", "metalciclesrust"};
  constexpr auto metals = std::array<std::string_view, 12>{
    "q1metal", "metalbridge", "metaltech", "metalsupport", "ceilingtech", "atech",
    "plate",   "pipecolumn",  "support",   "metalcicles",  "flat1_1",      "border",
  };
  constexpr auto bricks = std::array<std::string_view, 12>{
    "killblock", "blocks18c", "demon_block", "blood",       "backtower",      "sidetower",     "jumptower",
    "slateroof", "meaty_skull", "xian_tourneyarch", "skullarch", "km_arena1arch",
  };

  if (name.starts_with("textures/")) {
    name.remove_prefix(9);
  }

  const auto slash = name.rfind('/');
  const auto folder = slash == std::string_view::npos ? std::string_view() : name.substr(0, slash);
  const auto base = slash == std::string_view::npos ? name : name.substr(slash + 1);

  if (name.starts_with("liquids/lava") || base.starts_with("lava")) {
    return MaterialKind::HellLava;
  }

  if (starts_with_any(base, lamps) || base.ends_with("_bounce")) {
    return MaterialKind::HellLamp;
  }

  if (folder.starts_with("cross")) {
    return MaterialKind::HellGold;
  }

  if (starts_with_any(base, rusts) || base.contains("rust")) {
    return MaterialKind::HellRust;
  }

  if (starts_with_any(base, metals)) {
    return MaterialKind::HellMetal;
  }

  if (base.starts_with("wood")) {
    return MaterialKind::HellWood;
  }

  if (starts_with_any(base, bricks)) {
    return MaterialKind::HellBrick;
  }

  return MaterialKind::HellStone;
}

static auto tile_size(MaterialKind kind) -> f32 {
  switch (kind) {
    case MaterialKind::HellStone:
    case MaterialKind::HellBrick: return 2.0f;
    case MaterialKind::HellLava : return 4.0f;
    default                     : return 1.0f;
  }
}

static auto material_name(MaterialKind kind) -> std::string_view {
  switch (kind) {
    case MaterialKind::HellStone: return "HellStone";
    case MaterialKind::HellBrick: return "HellBrick";
    case MaterialKind::HellRust : return "HellRust";
    case MaterialKind::HellMetal: return "HellMetal";
    case MaterialKind::HellWood : return "HellWood";
    case MaterialKind::HellGold : return "HellGold";
    case MaterialKind::HellLava : return "HellLava";
    case MaterialKind::HellLamp : return "HellLamp";
    default                     : return "Other";
  }
}

static auto classify_shader(const Q3Shader& shader) -> ShaderInfo {
  const auto name = to_lower(shader.name);
  const auto is_fog = (shader.content_flags & CONTENTS_FOG) != 0 || name.contains("fog");
  const auto is_hidden = name.starts_with("textures/common/") || name.starts_with("common/") ||
                         name.contains("noshader") || name.contains("sky") || (shader.surface_flags & SURF_SKY) != 0 ||
                         (shader.surface_flags & SURF_NODRAW) != 0 || (shader.content_flags & CONTENTS_TRIGGER) != 0 ||
                         name.empty();
  const auto is_solid = (shader.content_flags & (CONTENTS_SOLID | CONTENTS_PLAYERCLIP)) != 0 &&
                        (shader.content_flags & (CONTENTS_LAVA | CONTENTS_FOG | CONTENTS_TRIGGER)) == 0 &&
                        (shader.surface_flags & SURF_NONSOLID) == 0;

  return ShaderInfo{
    .is_drawn = !is_hidden && !is_fog,
    .is_solid = is_solid,
    .is_fog = is_fog,
    .material = material_for_shader(name),
  };
}

static auto model_bounds(const Q3Model& model) -> std::pair<glm::vec3, glm::vec3> {
  const auto a = to_game(model.mins);
  const auto b = to_game(model.maxs);
  return {glm::min(a, b), glm::max(a, b)};
}

static auto cell_key(glm::vec3 position, f32 size) -> std::array<i32, 3> {
  return {
    static_cast<i32>(std::floor(position.x / size)),
    static_cast<i32>(std::floor(position.y / size)),
    static_cast<i32>(std::floor(position.z / size)),
  };
}

static auto bezier_weights(f32 t) -> std::array<f32, 3> {
  const auto u = 1.0f - t;
  return {u * u, 2.0f * u * t, t * t};
}

static auto tessellate_patch(std::span<const Q3Vertex> control, i32 width, i32 height) -> PatchGrid {
  const auto sub_x = (width - 1) / 2;
  const auto sub_y = (height - 1) / 2;

  auto grid = PatchGrid{.columns = sub_x * PATCH_STEPS + 1, .rows = sub_y * PATCH_STEPS + 1};
  grid.positions.resize(static_cast<usize>(grid.columns) * static_cast<usize>(grid.rows));
  grid.normals.resize(grid.positions.size());

  for (i32 row = 0; row < grid.rows; ++row) {
    const auto sy = std::min(row / PATCH_STEPS, sub_y - 1);
    const auto wy = bezier_weights(static_cast<f32>(row - sy * PATCH_STEPS) / static_cast<f32>(PATCH_STEPS));

    for (i32 column = 0; column < grid.columns; ++column) {
      const auto sx = std::min(column / PATCH_STEPS, sub_x - 1);
      const auto wx = bezier_weights(static_cast<f32>(column - sx * PATCH_STEPS) / static_cast<f32>(PATCH_STEPS));

      auto point = glm::vec3(0.0f);
      for (i32 a = 0; a < 3; ++a) {
        for (i32 b = 0; b < 3; ++b) {
          const auto index = static_cast<usize>((sy * 2 + a) * width + sx * 2 + b);
          point += control[index].position * (wy[static_cast<usize>(a)] * wx[static_cast<usize>(b)]);
        }
      }

      grid.positions[static_cast<usize>(row * grid.columns + column)] = point;
    }
  }

  const auto at = [&](i32 row, i32 column) -> glm::vec3 {
    return grid.positions[static_cast<usize>(row * grid.columns + column)];
  };

  auto normal_sum = glm::vec3(0.0f);
  for (i32 row = 0; row < grid.rows; ++row) {
    for (i32 column = 0; column < grid.columns; ++column) {
      const auto du = at(row, std::min(column + 1, grid.columns - 1)) - at(row, std::max(column - 1, 0));
      const auto dv = at(std::min(row + 1, grid.rows - 1), column) - at(std::max(row - 1, 0), column);
      const auto cross = glm::cross(du, dv);
      const auto length = glm::length(cross);
      const auto normal = length > 1.0e-12f ? cross / length : glm::vec3(0.0f);
      grid.normals[static_cast<usize>(row * grid.columns + column)] = normal;
      normal_sum += normal;
    }
  }

  auto reference = glm::vec3(0.0f);
  for (i32 i = 0; i < width * height; ++i) {
    reference += control[static_cast<usize>(i)].normal;
  }

  if (glm::length(reference) > 1.0e-3f && glm::dot(normal_sum, reference) < 0.0f) {
    for (auto& normal : grid.normals) {
      normal = -normal;
    }
  }

  return grid;
}

static auto patch_triangles(const PatchGrid& grid) -> std::vector<Triangle> {
  auto triangles = std::vector<Triangle>();
  triangles.reserve(static_cast<usize>(grid.columns - 1) * static_cast<usize>(grid.rows - 1) * 2);

  const auto vertex = [&](i32 row, i32 column) -> usize { return static_cast<usize>(row * grid.columns + column); };
  const auto make = [&](usize a, usize b, usize c) -> Triangle {
    return Triangle{
      .positions = {grid.positions[a], grid.positions[b], grid.positions[c]},
      .normals = {grid.normals[a], grid.normals[b], grid.normals[c]},
    };
  };

  for (i32 row = 0; row + 1 < grid.rows; ++row) {
    for (i32 column = 0; column + 1 < grid.columns; ++column) {
      const auto p00 = vertex(row, column);
      const auto p01 = vertex(row, column + 1);
      const auto p10 = vertex(row + 1, column);
      const auto p11 = vertex(row + 1, column + 1);
      triangles.emplace_back(make(p00, p10, p11));
      triangles.emplace_back(make(p00, p11, p01));
    }
  }

  return triangles;
}

// fixes the winding so cross(b - a, c - a) follows the vertex normals, false for degenerate triangles
static auto orient_triangle(Triangle& tri) -> bool {
  const auto cross = glm::cross(tri.positions[1] - tri.positions[0], tri.positions[2] - tri.positions[0]);
  if (glm::length(cross) < DEGENERATE_AREA) {
    return false;
  }

  const auto reference = tri.normals[0] + tri.normals[1] + tri.normals[2];
  if (glm::length(reference) > 1.0e-4f && glm::dot(cross, reference) < 0.0f) {
    std::swap(tri.positions[1], tri.positions[2]);
    std::swap(tri.normals[1], tri.normals[2]);
  }

  return true;
}

struct MeshBuilder {
  std::string stem = {};
  std::vector<ImportedMesh> meshes = {};
  std::map<std::array<i32, 4>, OpenChunk> open = {};
  std::map<std::array<i32, 3>, LightCluster> lava = {};
  std::map<std::array<i32, 3>, LightCluster> lamps = {};
  glm::vec3 bounds_min = glm::vec3(std::numeric_limits<f32>::max());
  glm::vec3 bounds_max = glm::vec3(std::numeric_limits<f32>::lowest());

  auto add(this MeshBuilder& self, MaterialKind kind, Triangle tri) -> void {
    if (!orient_triangle(tri)) {
      return;
    }

    const auto cross = glm::cross(tri.positions[1] - tri.positions[0], tri.positions[2] - tri.positions[0]);
    const auto length = glm::length(cross);
    const auto face_normal = cross / length;
    const auto centroid = (tri.positions[0] + tri.positions[1] + tri.positions[2]) / 3.0f;
    const auto cell = cell_key(centroid, MESH_CELL_METERS);
    const auto key = std::array<i32, 4>{static_cast<i32>(kind), cell[0], cell[1], cell[2]};

    const auto found = self.open.find(key);
    const auto is_new = found == self.open.end() ||
                        self.meshes[found->second.mesh].request.vertices.size() + 3 > MESH_VERTEX_CAP;
    if (is_new) {
      const auto part = found == self.open.end() ? 0u : found->second.part + 1;
      auto name = std::format("{} {} {},{},{}", self.stem, material_name(kind), cell[0], cell[1], cell[2]);
      if (part > 0) {
        name += std::format(" part {}", part);
      }

      self.open[key] = OpenChunk{.mesh = self.meshes.size(), .part = part};
      self.meshes.emplace_back(
        ImportedMesh{
          .material = kind,
          .request = ProceduralMesh{.name = std::move(name)},
          .bounds_min = glm::vec3(std::numeric_limits<f32>::max()),
          .bounds_max = glm::vec3(std::numeric_limits<f32>::lowest()),
        }
      );
    }

    auto& mesh = self.meshes[self.open[key].mesh];
    const auto tile = tile_size(kind);
    const auto abs_normal = glm::abs(face_normal);

    auto base = static_cast<u32>(mesh.request.vertices.size());
    for (usize i = 0; i < 3; ++i) {
      const auto& p = tri.positions[i];
      auto normal = tri.normals[i];
      normal = glm::length(normal) > 1.0e-4f ? glm::normalize(normal) : face_normal;

      auto uv = glm::vec2(p.x, p.y);
      if (abs_normal.y >= abs_normal.x && abs_normal.y >= abs_normal.z) {
        uv = {p.x, p.z};
      } else if (abs_normal.x >= abs_normal.z) {
        uv = {p.z, p.y};
      }

      uv /= tile;
      mesh.request.vertices.emplace_back(
        MeshVertex{
          .position = {p.x, p.y, p.z},
          .normal = {normal.x, normal.y, normal.z},
          .uv = {uv.x, uv.y},
        }
      );

      mesh.bounds_min = glm::min(mesh.bounds_min, p);
      mesh.bounds_max = glm::max(mesh.bounds_max, p);
      self.bounds_min = glm::min(self.bounds_min, p);
      self.bounds_max = glm::max(self.bounds_max, p);
    }

    mesh.request.indices.emplace_back(base);
    mesh.request.indices.emplace_back(base + 1);
    mesh.request.indices.emplace_back(base + 2);

    const auto area = length * 0.5f;
    if (kind == MaterialKind::HellLava) {
      auto& cluster = self.lava[cell_key(centroid, LAVA_CLUSTER_METERS)];
      cluster.weighted += centroid * area;
      cluster.normal += face_normal * area;
      cluster.area += area;
    } else if (kind == MaterialKind::HellLamp) {
      auto& cluster = self.lamps[cell_key(centroid, LAMP_CLUSTER_METERS)];
      cluster.weighted += centroid * area;
      cluster.normal += face_normal * area;
      cluster.area += area;
    }
  }
};

static auto surface_triangles(const Q3Bsp& bsp, const Q3Surface& surface) -> std::vector<Triangle> {
  auto triangles = std::vector<Triangle>();
  const auto verts = std::span<const Q3Vertex>(bsp.vertices).subspan(
    static_cast<usize>(surface.first_vert), static_cast<usize>(surface.num_verts)
  );

  if (surface.type == SURFACE_PATCH) {
    return patch_triangles(tessellate_patch(verts, surface.patch_width, surface.patch_height));
  }

  triangles.reserve(static_cast<usize>(surface.num_indexes / 3));
  for (i32 i = 0; i + 3 <= surface.num_indexes; i += 3) {
    const auto base = static_cast<usize>(surface.first_index + i);
    const auto& a = verts[static_cast<usize>(bsp.indexes[base])];
    const auto& b = verts[static_cast<usize>(bsp.indexes[base + 1])];
    const auto& c = verts[static_cast<usize>(bsp.indexes[base + 2])];
    triangles.emplace_back(
      Triangle{.positions = {a.position, b.position, c.position}, .normals = {a.normal, b.normal, c.normal}}
    );
  }

  return triangles;
}

static auto brush_points(const Q3Bsp& bsp, const Q3Brush& brush) -> ankerl::svector<glm::dvec3, 32> {
  auto points = ankerl::svector<glm::dvec3, 32>();
  if (brush.num_sides < 4 || brush.num_sides > MAX_BRUSH_SIDES) {
    return points;
  }

  auto planes = ankerl::svector<Q3Plane, 32>();
  for (i32 i = 0; i < brush.num_sides; ++i) {
    const auto& plane = bsp.planes[static_cast<usize>(bsp.side_planes[static_cast<usize>(brush.first_side + i)])];
    if (glm::length(plane.normal) > 0.5) {
      planes.emplace_back(plane);
    }
  }

  for (usize i = 0; i < planes.size(); ++i) {
    for (usize j = i + 1; j < planes.size(); ++j) {
      const auto cross_jk_base = glm::cross(planes[i].normal, planes[j].normal);
      if (glm::dot(cross_jk_base, cross_jk_base) < 1.0e-12) {
        continue;
      }

      for (usize k = j + 1; k < planes.size(); ++k) {
        const auto& p1 = planes[i];
        const auto& p2 = planes[j];
        const auto& p3 = planes[k];
        const auto det = glm::dot(p1.normal, glm::cross(p2.normal, p3.normal));
        if (std::abs(det) < 1.0e-9) {
          continue;
        }

        const auto point = (p1.dist * glm::cross(p2.normal, p3.normal) + p2.dist * glm::cross(p3.normal, p1.normal) +
                            p3.dist * glm::cross(p1.normal, p2.normal)) /
                           det;

        const auto is_inside = std::ranges::all_of(planes, [&](const Q3Plane& plane) -> bool {
          return glm::dot(plane.normal, point) - plane.dist <= HULL_EPSILON;
        });
        if (!is_inside) {
          continue;
        }

        const auto is_duplicate = std::ranges::any_of(points, [&](const glm::dvec3& other) -> bool {
          return glm::length(other - point) < HULL_EPSILON;
        });
        if (!is_duplicate) {
          points.emplace_back(point);
        }
      }
    }
  }

  return points;
}

static auto hull_volume(std::span<const glm::vec3> points) -> f32 {
  if (points.size() < 4) {
    return 0.0f;
  }

  const auto p0 = points[0];
  auto p1 = points[0];
  for (const auto& p : points) {
    if (glm::length(p - p0) > glm::length(p1 - p0)) {
      p1 = p;
    }
  }

  auto p2 = p0;
  auto best_area = 0.0f;
  for (const auto& p : points) {
    const auto area = glm::length(glm::cross(p1 - p0, p - p0));
    if (area > best_area) {
      best_area = area;
      p2 = p;
    }
  }

  const auto normal = glm::cross(p1 - p0, p2 - p0);
  auto best = 0.0f;
  for (const auto& p : points) {
    best = std::max(best, std::abs(glm::dot(normal, p - p0)));
  }

  return best / 6.0f;
}

static auto item_kind(std::string_view classname) -> option<ItemKind> {
  if (classname == "item_health_small") {
    return ItemKind::HealthSmall;
  }

  if (classname == "item_health" || classname == "item_health_large") {
    return ItemKind::HealthMedium;
  }

  if (classname == "item_health_mega") {
    return ItemKind::MegaHealth;
  }

  if (classname == "item_armor_shard") {
    return ItemKind::ArmorShard;
  }

  if (classname == "item_armor_combat" || classname == "item_armor_body") {
    return ItemKind::HeavyArmor;
  }

  if (classname == "weapon_shotgun") {
    return ItemKind::Shotgun;
  }

  if (classname == "weapon_rocketlauncher") {
    return ItemKind::RocketLauncher;
  }

  if (classname == "weapon_railgun") {
    return ItemKind::Railgun;
  }

  if (classname == "weapon_lightning") {
    return ItemKind::LightningGun;
  }

  if (classname == "weapon_grenadelauncher") {
    return ItemKind::GrenadeLauncher;
  }

  if (classname == "weapon_plasmagun") {
    return ItemKind::PlasmaGun;
  }

  return nullopt;
}

static auto add_nav_point(std::vector<glm::vec3>& points, glm::vec3 point) -> void {
  const auto is_duplicate = std::ranges::any_of(points, [&](const glm::vec3& other) -> bool {
    return glm::length(other - point) < NAV_DEDUPE_METERS;
  });
  if (!is_duplicate) {
    points.emplace_back(point);
  }
}

static auto build_lights(const MeshBuilder& builder) -> std::vector<ImportedLight> {
  auto lights = std::vector<ImportedLight>();

  for (const auto& [key, cluster] : builder.lava) {
    if (cluster.area < 1.0f) {
      continue;
    }

    lights.emplace_back(
      ImportedLight{
        .position = cluster.weighted / cluster.area + glm::vec3(0.0f, 1.2f, 0.0f),
        .color = {1.0f, 0.35f, 0.08f},
        .intensity = std::clamp(3.0f + 1.4f * std::sqrt(cluster.area), 4.0f, 16.0f),
        .radius = 9.0f,
      }
    );
  }

  for (const auto& [key, cluster] : builder.lamps) {
    if (cluster.area < 0.05f) {
      continue;
    }

    const auto length = glm::length(cluster.normal);
    const auto normal = length > 1.0e-6f ? cluster.normal / length : glm::vec3(0.0f, 1.0f, 0.0f);
    lights.emplace_back(
      ImportedLight{
        .position = cluster.weighted / cluster.area + normal * 0.4f,
        .color = {1.0f, 0.55f, 0.15f},
        .intensity = std::clamp(2.0f + 2.0f * std::sqrt(cluster.area), 2.5f, 8.0f),
        .radius = 6.0f,
      }
    );
  }

  std::ranges::stable_sort(lights, [](const ImportedLight& a, const ImportedLight& b) -> bool {
    return a.intensity > b.intensity;
  });
  if (lights.size() > MAX_LIGHTS) {
    lights.resize(MAX_LIGHTS);
  }

  return lights;
}

auto load_q3_map(const std::filesystem::path& path) -> std::expected<ImportedMap, std::string> {
  auto stream = std::ifstream(path, std::ios::binary | std::ios::ate);
  if (!stream) {
    return std::unexpected(std::format("couldn't open '{}'", path.string()));
  }

  const auto size = static_cast<usize>(std::max<std::streamoff>(stream.tellg(), 0));
  if (size == 0 || size > MAX_FILE_SIZE) {
    return std::unexpected(std::format("'{}' has an unreasonable size of {} bytes", path.string(), size));
  }

  auto file = std::vector<u8>(size);
  stream.seekg(0);
  if (!stream.read(reinterpret_cast<c8*>(file.data()), static_cast<std::streamsize>(size))) {
    return std::unexpected(std::format("couldn't read '{}'", path.string()));
  }

  auto parsed = parse_bsp(file);
  if (!parsed) {
    return std::unexpected(std::format("'{}': {}", path.string(), parsed.error()));
  }

  const auto& bsp = parsed.value();
  const auto entities = parse_entities(bsp.entities);

  auto map = ImportedMap{.title = path.stem().string()};

  auto roles = std::vector<ModelRole>(bsp.models.size(), ModelRole::None);
  roles[0] = ModelRole::Render;
  auto target_names = ankerl::unordered_dense::map<std::string_view, usize>();

  for (usize i = 0; i < entities.size(); ++i) {
    const auto classname = entities[i].get("classname");
    const auto targetname = entities[i].get("targetname");
    if (!targetname.empty() && !target_names.contains(targetname)) {
      target_names.emplace(targetname, i);
    }

    const auto model = parse_model_index(entities[i].get("model"), bsp.models.size());
    if (!model.has_value()) {
      continue;
    }

    if (classname.starts_with("trigger_")) {
      roles[model.value()] = ModelRole::Trigger;
    } else if (classname == "func_static" && roles[model.value()] == ModelRole::None) {
      roles[model.value()] = ModelRole::Render;
    }
  }

  auto shader_infos = std::vector<ShaderInfo>();
  shader_infos.reserve(bsp.shaders.size());
  for (const auto& shader : bsp.shaders) {
    shader_infos.emplace_back(classify_shader(shader));
  }

  auto builder = MeshBuilder{.stem = map.title};
  for (usize m = 0; m < bsp.models.size(); ++m) {
    if (roles[m] != ModelRole::Render) {
      continue;
    }

    const auto& model = bsp.models[m];
    for (i32 s = 0; s < model.num_surfaces; ++s) {
      const auto& surface = bsp.surfaces[static_cast<usize>(model.first_surface + s)];
      if (surface.type != SURFACE_PLANAR && surface.type != SURFACE_PATCH && surface.type != SURFACE_SOUP) {
        continue;
      }

      const auto& info = shader_infos[static_cast<usize>(surface.shader)];
      const auto is_collider = m == 0 && surface.type == SURFACE_PATCH && info.is_solid;
      if (!info.is_drawn && !is_collider) {
        continue;
      }

      auto triangles = surface_triangles(bsp, surface);
      for (auto& tri : triangles) {
        if (!orient_triangle(tri)) {
          continue;
        }

        if (is_collider) {
          for (const auto& p : tri.positions) {
            map.patch_collision.emplace_back(p);
          }
        }

        if (info.is_drawn) {
          builder.add(info.material, tri);
        }
      }
    }
  }

  if (builder.meshes.empty()) {
    return std::unexpected(std::format("'{}' has no renderable geometry", path.string()));
  }

  map.meshes = std::move(builder.meshes);
  map.bounds_min = builder.bounds_min;
  map.bounds_max = builder.bounds_max;
  map.lights = build_lights(builder);

  for (const auto& brush : std::span<const Q3Brush>(bsp.brushes).subspan(
         static_cast<usize>(bsp.models[0].first_brush), static_cast<usize>(bsp.models[0].num_brushes)
       )) {
    const auto& info = shader_infos[static_cast<usize>(brush.shader)];
    if (!info.is_solid) {
      continue;
    }

    const auto points = brush_points(bsp, brush);
    auto hull = ImportedHull{};
    hull.points.reserve(points.size());
    for (const auto& point : points) {
      hull.points.emplace_back(to_game(glm::vec3(point)));
    }

    if (hull.points.size() < 4 || hull_volume(hull.points) < HULL_MIN_VOLUME) {
      continue;
    }

    map.hulls.emplace_back(std::move(hull));
  }

  for (usize m = 0; m < bsp.models.size(); ++m) {
    if (roles[m] != ModelRole::Render) {
      continue;
    }

    const auto& model = bsp.models[m];
    for (const auto& brush : std::span<const Q3Brush>(bsp.brushes).subspan(
           static_cast<usize>(model.first_brush), static_cast<usize>(model.num_brushes)
         )) {
      if (!shader_infos[static_cast<usize>(brush.shader)].is_fog) {
        continue;
      }

      const auto points = brush_points(bsp, brush);
      if (points.size() < 4) {
        continue;
      }

      auto volume = ImportedVolume{
        .min = glm::vec3(std::numeric_limits<f32>::max()),
        .max = glm::vec3(std::numeric_limits<f32>::lowest()),
      };
      for (const auto& point : points) {
        const auto p = to_game(glm::vec3(point));
        volume.min = glm::min(volume.min, p);
        volume.max = glm::max(volume.max, p);
      }

      map.fog_volumes.emplace_back(volume);
    }
  }

  for (const auto& entity : entities) {
    const auto classname = entity.get("classname");
    const auto origin = parse_vec3(entity.get("origin"));

    if (classname == "worldspawn") {
      if (const auto message = entity.get("message"); !message.empty()) {
        map.title = std::string(message);
      }

      continue;
    }

    if (classname == "info_player_deathmatch" && origin.has_value()) {
      const auto parsed_angle = parse_float(entity.get("angle"));
      const auto angle = parsed_angle.has_value() ? parsed_angle.value() : 0.0f;
      const auto feet = to_game(origin.value() - glm::vec3(0.0f, 0.0f, PLAYER_FEET_UNITS));
      map.spawns.emplace_back(SpawnPoint{.position = feet, .yaw = glm::radians(angle - 90.0f)});
      add_nav_point(map.nav_points, feet);
      continue;
    }

    if (const auto kind = item_kind(classname); kind.has_value() && origin.has_value()) {
      const auto floor = to_game(origin.value() - glm::vec3(0.0f, 0.0f, ITEM_FLOOR_UNITS));
      map.items.emplace_back(ItemSpawnerInfo{.kind = kind.value(), .position = floor});
      add_nav_point(map.nav_points, floor);
      continue;
    }

    if (classname == "target_location" && origin.has_value()) {
      add_nav_point(map.nav_points, to_game(origin.value()));
      continue;
    }

    const auto model = parse_model_index(entity.get("model"), bsp.models.size());
    if (classname == "trigger_hurt" && model.has_value()) {
      const auto [low, high] = model_bounds(bsp.models[model.value()]);
      map.hurt_volumes.emplace_back(ImportedVolume{.min = low, .max = high});
      continue;
    }

    if (classname == "trigger_push" && model.has_value()) {
      const auto target = target_names.find(entity.get("target"));
      if (target == target_names.end()) {
        continue;
      }

      const auto destination_origin = parse_vec3(entities[target->second].get("origin"));
      if (!destination_origin.has_value()) {
        continue;
      }

      const auto [low, high] = model_bounds(bsp.models[model.value()]);
      const auto position = glm::vec3((low.x + high.x) * 0.5f, low.y, (low.z + high.z) * 0.5f);
      const auto destination = to_game(destination_origin.value());

      const auto height = destination.y - position.y;
      auto flight_time = 0.0f;
      if (height > 0.0f) {
        flight_time = std::sqrt(2.0f * height / ARENA_GRAVITY);
      } else {
        flight_time = glm::length(glm::vec2(destination.x - position.x, destination.z - position.z)) /
                      PAD_HORIZONTAL_SPEED;
      }

      map.jump_pads.emplace_back(
        JumpPadInfo{
          .position = position,
          .destination = destination,
          .flight_time = std::max(flight_time, PAD_MIN_FLIGHT_TIME),
        }
      );
      add_nav_point(map.nav_points, position);
      add_nav_point(map.nav_points, destination);
    }
  }

  OX_LOG_INFO(
    "Q3 map '{}': {} meshes, {} hulls, {} patch triangles, {} spawns, {} items, {} jump pads, {} hurt, {} fog, {} lights",
    map.title,
    map.meshes.size(),
    map.hulls.size(),
    map.patch_collision.size() / 3,
    map.spawns.size(),
    map.items.size(),
    map.jump_pads.size(),
    map.hurt_volumes.size(),
    map.fog_volumes.size(),
    map.lights.size()
  );

  return map;
}
} // namespace ox::shooter
