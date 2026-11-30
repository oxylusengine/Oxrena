#include "ProceduralMesh.hpp"

#include <algorithm>
#include <ankerl/svector.h>
#include <array>
#include <bit>
#include <cmath>
#include <format>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/vec2.hpp>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

#include "Asset/MeshBuilder.hpp"

namespace ox::shooter {
struct UvBasis {
  glm::vec3 tangent = {};
  glm::vec3 bitangent = {};
};

static auto hash_u32(u32 value) -> u32 {
  value ^= value >> 16;
  value *= 0x7feb352dU;
  value ^= value >> 15;
  value *= 0x846ca68bU;
  value ^= value >> 16;
  return value;
}

static auto to_unit(u32 hash) -> f32 {
  return static_cast<f32>(hash >> 8) * (1.0f / 16777216.0f);
}

static auto to_vertex(glm::vec3 position, glm::vec3 normal, glm::vec2 uv) -> MeshVertex {
  return MeshVertex{
    .position = {position.x, position.y, position.z},
    .normal = {normal.x, normal.y, normal.z},
    .uv = {uv.x, uv.y},
  };
}

// corners run counter-clockwise seen from outside, `u` x `v` points along `normal`
static auto add_quad(
  ProceduralMesh& request,
  glm::vec3 center,
  glm::vec3 normal,
  glm::vec3 u_axis,
  f32 u_extent,
  glm::vec3 v_axis,
  f32 v_extent,
  f32 tile_size
) -> void {
  const auto base = static_cast<u32>(request.vertices.size());
  const auto u_size = u_extent * 2.0f / tile_size;
  const auto v_size = v_extent * 2.0f / tile_size;

  request.vertices.emplace_back(to_vertex(center - u_axis * u_extent - v_axis * v_extent, normal, {0.0f, 0.0f}));
  request.vertices.emplace_back(to_vertex(center + u_axis * u_extent - v_axis * v_extent, normal, {u_size, 0.0f}));
  request.vertices.emplace_back(to_vertex(center + u_axis * u_extent + v_axis * v_extent, normal, {u_size, v_size}));
  request.vertices.emplace_back(to_vertex(center - u_axis * u_extent + v_axis * v_extent, normal, {0.0f, v_size}));

  for (const auto index : std::array<u32, 6>{0, 1, 2, 0, 2, 3}) {
    request.indices.emplace_back(base + index);
  }
}

static auto uv_basis(glm::vec3 normal) -> UvBasis {
  if (std::abs(normal.y) > 0.9f) {
    return UvBasis{.tangent = {1.0f, 0.0f, 0.0f}, .bitangent = {0.0f, 0.0f, normal.y > 0.0f ? -1.0f : 1.0f}};
  }

  const auto tangent = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), normal));
  return UvBasis{.tangent = tangent, .bitangent = glm::cross(normal, tangent)};
}

// flat polygon from convex points in any order, wound counter-clockwise around `hint` and mapped in world meters
static auto add_polygon(
  ProceduralMesh& request, std::span<const glm::vec3> points, glm::vec3 hint, f32 tile_size
) -> void {
  auto normal = glm::cross(points[1] - points[0], points[2] - points[0]);
  if (glm::length(normal) < 1.0e-9f) {
    return;
  }

  normal = glm::normalize(normal);
  const auto is_flipped = glm::dot(normal, hint) < 0.0f;
  if (is_flipped) {
    normal = -normal;
  }

  const auto basis = uv_basis(glm::normalize(hint));
  const auto base = static_cast<u32>(request.vertices.size());
  for (const auto& point : points) {
    const auto uv = glm::vec2(glm::dot(point, basis.tangent), glm::dot(point, basis.bitangent)) / tile_size;
    request.vertices.emplace_back(to_vertex(point, normal, uv));
  }

  for (u32 i = 1; i + 1 < points.size(); ++i) {
    request.indices.emplace_back(base);
    request.indices.emplace_back(base + (is_flipped ? i + 1 : i));
    request.indices.emplace_back(base + (is_flipped ? i : i + 1));
  }
}

// convex xz outline extruded between two heights, `open_edge` skips the wall of one outline edge
static auto add_prism(
  ProceduralMesh& request,
  std::span<const glm::vec2> outline,
  f32 y_min,
  f32 y_max,
  i32 open_edge,
  f32 tile_size
) -> void {
  auto top = ankerl::svector<glm::vec3, 8>();
  auto bottom = ankerl::svector<glm::vec3, 8>();
  auto center = glm::vec2(0.0f);
  for (const auto& point : outline) {
    top.emplace_back(point.x, y_max, point.y);
    bottom.emplace_back(point.x, y_min, point.y);
    center += point;
  }

  center /= static_cast<f32>(outline.size());
  add_polygon(request, std::span<const glm::vec3>(top.data(), top.size()), {0.0f, 1.0f, 0.0f}, tile_size);
  add_polygon(request, std::span<const glm::vec3>(bottom.data(), bottom.size()), {0.0f, -1.0f, 0.0f}, tile_size);

  for (usize i = 0; i < outline.size(); ++i) {
    if (static_cast<i32>(i) == open_edge) {
      continue;
    }

    const auto next = (i + 1) % outline.size();
    const auto outward = (outline[i] + outline[next]) * 0.5f - center;
    const auto wall = std::array<glm::vec3, 4>{bottom[i], bottom[next], top[next], top[i]};
    add_polygon(request, wall, {outward.x, 0.0f, outward.y}, tile_size);
  }
}

static auto add_box(ProceduralMesh& request, glm::vec3 center, glm::vec3 half, f32 tile_size) -> void {
  for (i32 axis = 0; axis < 3; ++axis) {
    for (const auto sign : {-1.0f, 1.0f}) {
      const auto b = (axis + 1) % 3;
      const auto c = (axis + 2) % 3;
      auto hint = glm::vec3(0.0f);
      hint[axis] = sign;

      auto corners = std::array<glm::vec3, 4>{};
      const auto signs = std::array<glm::vec2, 4>{{{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}}};
      for (usize i = 0; i < 4; ++i) {
        corners[i][axis] = center[axis] + sign * half[axis];
        corners[i][b] = center[b] + signs[i].x * half[b];
        corners[i][c] = center[c] + signs[i].y * half[c];
      }

      add_polygon(request, corners, hint, tile_size);
    }
  }
}

auto make_box_mesh(glm::vec3 size, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{.name = std::format("box {:.2f}x{:.2f}x{:.2f}", size.x, size.y, size.z)};
  request.vertices.reserve(24);
  request.indices.reserve(36);

  const auto half = size * 0.5f;

  const auto x = glm::vec3(1.0f, 0.0f, 0.0f);
  const auto y = glm::vec3(0.0f, 1.0f, 0.0f);
  const auto z = glm::vec3(0.0f, 0.0f, 1.0f);

  add_quad(request, x * half.x, x, -z, half.z, y, half.y, tile_size);
  add_quad(request, -x * half.x, -x, z, half.z, y, half.y, tile_size);
  add_quad(request, z * half.z, z, x, half.x, y, half.y, tile_size);
  add_quad(request, -z * half.z, -z, -x, half.x, y, half.y, tile_size);
  add_quad(request, y * half.y, y, x, half.x, -z, half.z, tile_size);
  add_quad(request, -y * half.y, -y, x, half.x, z, half.z, tile_size);

  return request;
}

auto make_cylinder_mesh(f32 radius, f32 height, u32 segments, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{.name = std::format("cylinder r{:.2f} h{:.2f}", radius, height)};
  segments = std::max(segments, 3u);

  const auto half_height = height * 0.5f;
  const auto angle_step = 2.0f * std::numbers::pi_v<f32> / static_cast<f32>(segments);

  // z runs against the angle so the winding stays counter-clockwise from outside
  const auto ring_direction = [&](u32 index) -> glm::vec3 {
    const auto angle = static_cast<f32>(index) * angle_step;
    return {std::cos(angle), 0.0f, -std::sin(angle)};
  };

  request.vertices.reserve((segments + 1) * 2 + (segments + 2) * 2);
  request.indices.reserve(segments * 12);

  for (u32 i = 0; i <= segments; ++i) {
    const auto direction = ring_direction(i % segments);
    const auto u = static_cast<f32>(i) * angle_step * radius / tile_size;

    request.vertices.emplace_back(
      to_vertex(direction * radius + glm::vec3(0.0f, -half_height, 0.0f), direction, {u, -half_height / tile_size})
    );
    request.vertices.emplace_back(
      to_vertex(direction * radius + glm::vec3(0.0f, half_height, 0.0f), direction, {u, half_height / tile_size})
    );
  }

  for (u32 i = 0; i < segments; ++i) {
    const auto bottom_a = i * 2;
    const auto top_a = bottom_a + 1;
    const auto bottom_b = bottom_a + 2;
    const auto top_b = bottom_a + 3;

    for (const auto index : std::array<u32, 6>{bottom_a, bottom_b, top_b, bottom_a, top_b, top_a}) {
      request.indices.emplace_back(index);
    }
  }

  for (const auto is_top : {true, false}) {
    const auto y = is_top ? half_height : -half_height;
    const auto normal = glm::vec3(0.0f, is_top ? 1.0f : -1.0f, 0.0f);
    const auto center_index = static_cast<u32>(request.vertices.size());

    request.vertices.emplace_back(to_vertex({0.0f, y, 0.0f}, normal, {0.0f, 0.0f}));
    for (u32 i = 0; i < segments; ++i) {
      const auto position = ring_direction(i) * radius;
      request.vertices.emplace_back(
        to_vertex({position.x, y, position.z}, normal, {position.x / tile_size, position.z / tile_size})
      );
    }

    for (u32 i = 0; i < segments; ++i) {
      const auto current = center_index + 1 + i;
      const auto next = center_index + 1 + (i + 1) % segments;

      request.indices.emplace_back(center_index);
      request.indices.emplace_back(is_top ? current : next);
      request.indices.emplace_back(is_top ? next : current);
    }
  }

  return request;
}

auto make_ramp_mesh(glm::vec3 size, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{.name = std::format("ramp {:.2f}x{:.2f}x{:.2f}", size.x, size.y, size.z)};
  request.vertices.reserve(18);
  request.indices.reserve(24);

  const auto half = size * 0.5f;

  const auto x = glm::vec3(1.0f, 0.0f, 0.0f);
  const auto y = glm::vec3(0.0f, 1.0f, 0.0f);
  const auto z = glm::vec3(0.0f, 0.0f, 1.0f);

  add_quad(request, -y * half.y, -y, x, half.x, z, half.z, tile_size);
  add_quad(request, z * half.z, z, x, half.x, y, half.y, tile_size);

  const auto slope_length = std::sqrt(size.y * size.y + size.z * size.z);
  const auto slope_normal = glm::normalize(glm::vec3(0.0f, size.z, -size.y));
  const auto low_left = glm::vec3(-half.x, -half.y, -half.z);
  const auto low_right = glm::vec3(half.x, -half.y, -half.z);
  const auto high_left = glm::vec3(-half.x, half.y, half.z);
  const auto high_right = glm::vec3(half.x, half.y, half.z);
  const auto u_end = size.x / tile_size;
  const auto v_end = slope_length / tile_size;

  const auto slope_base = static_cast<u32>(request.vertices.size());
  request.vertices.emplace_back(to_vertex(low_left, slope_normal, {0.0f, 0.0f}));
  request.vertices.emplace_back(to_vertex(low_right, slope_normal, {u_end, 0.0f}));
  request.vertices.emplace_back(to_vertex(high_right, slope_normal, {u_end, v_end}));
  request.vertices.emplace_back(to_vertex(high_left, slope_normal, {0.0f, v_end}));
  for (const auto index : std::array<u32, 6>{0, 2, 1, 0, 3, 2}) {
    request.indices.emplace_back(slope_base + index);
  }

  const auto add_side = [&](f32 side_x, f32 normal_x) -> void {
    const auto base = static_cast<u32>(request.vertices.size());
    const auto normal = glm::vec3(normal_x, 0.0f, 0.0f);
    // u follows the box convention for the side: -z on +x, +z on -x
    const auto u_of = [&](f32 pz) -> f32 { return (normal_x > 0.0f ? half.z - pz : pz + half.z) / tile_size; };
    const auto v_of = [&](f32 py) -> f32 { return (py + half.y) / tile_size; };

    request.vertices.emplace_back(to_vertex({side_x, -half.y, -half.z}, normal, {u_of(-half.z), v_of(-half.y)}));
    request.vertices.emplace_back(to_vertex({side_x, -half.y, half.z}, normal, {u_of(half.z), v_of(-half.y)}));
    request.vertices.emplace_back(to_vertex({side_x, half.y, half.z}, normal, {u_of(half.z), v_of(half.y)}));

    const auto order = normal_x > 0.0f ? std::array<u32, 3>{0, 2, 1} : std::array<u32, 3>{0, 1, 2};
    for (const auto index : order) {
      request.indices.emplace_back(base + index);
    }
  };

  add_side(half.x, 1.0f);
  add_side(-half.x, -1.0f);

  return request;
}

auto make_beveled_box_mesh(glm::vec3 size, f32 bevel, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{
    .name = std::format("beveled box {:.2f}x{:.2f}x{:.2f} b{:.3f}", size.x, size.y, size.z, bevel)
  };
  request.vertices.reserve(26 * 4);
  request.indices.reserve(44 * 3);

  const auto half = size * 0.5f;
  const auto width = std::clamp(bevel, 0.001f, std::min(std::min(half.x, half.y), half.z) * 0.95f);
  const auto inner = half - glm::vec3(width);
  const auto corner_signs = std::array<glm::vec2, 4>{{{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}}};

  for (i32 axis = 0; axis < 3; ++axis) {
    for (const auto sign : {-1.0f, 1.0f}) {
      const auto axis_b = (axis + 1) % 3;
      const auto axis_c = (axis + 2) % 3;
      auto hint = glm::vec3(0.0f);
      hint[axis] = sign;

      auto corners = std::array<glm::vec3, 4>{};
      for (usize i = 0; i < 4; ++i) {
        corners[i][axis] = sign * half[axis];
        corners[i][axis_b] = corner_signs[i].x * inner[axis_b];
        corners[i][axis_c] = corner_signs[i].y * inner[axis_c];
      }

      add_polygon(request, corners, hint, tile_size);
    }
  }

  for (i32 axis_a = 0; axis_a < 3; ++axis_a) {
    for (i32 axis_b = axis_a + 1; axis_b < 3; ++axis_b) {
      const auto axis_c = 3 - axis_a - axis_b;
      for (const auto sign_a : {-1.0f, 1.0f}) {
        for (const auto sign_b : {-1.0f, 1.0f}) {
          auto hint = glm::vec3(0.0f);
          hint[axis_a] = sign_a;
          hint[axis_b] = sign_b;

          auto corners = std::array<glm::vec3, 4>{};
          corners[0][axis_a] = sign_a * half[axis_a];
          corners[0][axis_b] = sign_b * inner[axis_b];
          corners[0][axis_c] = -inner[axis_c];
          corners[1] = corners[0];
          corners[1][axis_c] = inner[axis_c];
          corners[2][axis_a] = sign_a * inner[axis_a];
          corners[2][axis_b] = sign_b * half[axis_b];
          corners[2][axis_c] = inner[axis_c];
          corners[3] = corners[2];
          corners[3][axis_c] = -inner[axis_c];

          add_polygon(request, corners, hint, tile_size);
        }
      }
    }
  }

  for (const auto sign_x : {-1.0f, 1.0f}) {
    for (const auto sign_y : {-1.0f, 1.0f}) {
      for (const auto sign_z : {-1.0f, 1.0f}) {
        const auto corner = std::array<glm::vec3, 3>{
          glm::vec3(sign_x * half.x, sign_y * inner.y, sign_z * inner.z),
          glm::vec3(sign_x * inner.x, sign_y * half.y, sign_z * inner.z),
          glm::vec3(sign_x * inner.x, sign_y * inner.y, sign_z * half.z),
        };

        add_polygon(request, corner, glm::vec3(sign_x, sign_y, sign_z), tile_size);
      }
    }
  }

  return request;
}

auto make_capsule_mesh(f32 radius, f32 length, u32 segments, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{.name = std::format("capsule r{:.2f} l{:.2f}", radius, length)};
  segments = std::max(segments, 6u);

  const auto cap_radius = std::min(radius, length * 0.5f);
  const auto half_cylinder = std::max(length * 0.5f - cap_radius, 0.0f);
  const auto hemisphere_rings = std::max(segments / 4, 3u);
  const auto angle_step = 2.0f * std::numbers::pi_v<f32> / static_cast<f32>(segments);

  struct Row {
    f32 y = 0.0f;
    f32 ring_radius = 0.0f;
    f32 normal_y = 0.0f;
    f32 normal_radius = 0.0f;
  };

  auto rows = std::vector<Row>();
  rows.reserve((hemisphere_rings + 1) * 2);
  for (const auto is_top : {true, false}) {
    for (u32 i = 0; i <= hemisphere_rings; ++i) {
      const auto t = static_cast<f32>(i) / static_cast<f32>(hemisphere_rings);
      const auto phi = (is_top ? 0.0f : std::numbers::pi_v<f32> * 0.5f) + std::numbers::pi_v<f32> * 0.5f * t;
      const auto center_y = is_top ? half_cylinder : -half_cylinder;

      rows.push_back(
        Row{
          .y = center_y + cap_radius * std::cos(phi),
          .ring_radius = cap_radius * std::sin(phi),
          .normal_y = std::cos(phi),
          .normal_radius = std::sin(phi),
        }
      );
    }
  }

  for (const auto& row : rows) {
    for (u32 i = 0; i <= segments; ++i) {
      const auto angle = static_cast<f32>(i % segments) * angle_step;
      const auto direction = glm::vec3(std::cos(angle), 0.0f, -std::sin(angle));
      const auto position = glm::vec3(direction.x * row.ring_radius, row.y, direction.z * row.ring_radius);
      const auto normal = glm::vec3(direction.x * row.normal_radius, row.normal_y, direction.z * row.normal_radius);
      const auto uv = glm::vec2(static_cast<f32>(i) * angle_step * cap_radius, row.y + length * 0.5f) / tile_size;

      request.vertices.emplace_back(to_vertex(position, normal, uv));
    }
  }

  const auto stride = segments + 1;
  for (u32 row = 0; row + 1 < rows.size(); ++row) {
    for (u32 i = 0; i < segments; ++i) {
      const auto upper_a = row * stride + i;
      const auto lower_a = (row + 1) * stride + i;

      for (const auto index : std::array<u32, 6>{lower_a, lower_a + 1, upper_a + 1, lower_a, upper_a + 1, upper_a}) {
        request.indices.emplace_back(index);
      }
    }
  }

  return request;
}

auto make_shipping_container_mesh(glm::vec3 size, f32 rib_depth, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{
    .name = std::format("container {:.2f}x{:.2f}x{:.2f}", size.x, size.y, size.z)
  };

  const auto box = [&request, tile_size](glm::vec3 center, glm::vec3 extent) -> void {
    add_box(request, center, extent, tile_size);
  };

  constexpr auto post = 0.16f;
  constexpr auto rail_top = 0.1f;
  constexpr auto rail_bottom = 0.14f;
  constexpr auto rail_width = 0.12f;
  constexpr auto rib_pitch = 0.25f;

  const auto half = size * 0.5f;
  const auto panel_half = half.x - post;

  for (const auto sign_x : {-1.0f, 1.0f}) {
    for (const auto sign_z : {-1.0f, 1.0f}) {
      box({sign_x * (half.x - post * 0.5f), 0.0f, sign_z * (half.z - post * 0.5f)}, {post * 0.5f, half.y, post * 0.5f});
    }

    box({sign_x * (half.x - post * 0.5f), half.y - rail_top * 0.5f, 0.0f}, {post * 0.5f, rail_top * 0.5f, half.z});
  }

  for (const auto sign_z : {-1.0f, 1.0f}) {
    const auto rail_z = sign_z * (half.z - rail_width * 0.5f);
    box({0.0f, half.y - rail_top * 0.5f, rail_z}, {half.x, rail_top * 0.5f, rail_width * 0.5f});
    box({0.0f, -half.y + rail_bottom * 0.5f, rail_z}, {half.x, rail_bottom * 0.5f, rail_width * 0.5f});
  }

  box({0.0f, -half.y + 0.05f, 0.0f}, {half.x, 0.05f, half.z});

  const auto end_half = glm::vec3(0.03f, half.y - 0.02f, half.z - post);
  box({-half.x + 0.08f, 0.0f, 0.0f}, end_half);
  box({half.x - 0.08f, 0.0f, 0.0f}, end_half);
  box({half.x - 0.04f, 0.0f, 0.0f}, {0.01f, half.y - 0.05f, 0.015f});

  for (const auto lane : {-0.62f, -0.2f, 0.2f, 0.62f}) {
    const auto bar_z = lane * (half.z - post);
    box({half.x - 0.025f, 0.0f, bar_z}, {0.025f, half.y - 0.35f, 0.02f});

    for (const auto sign_y : {-1.0f, 1.0f}) {
      box({half.x - 0.03f, sign_y * (half.y - 0.25f), bar_z}, {0.03f, 0.04f, 0.045f});
    }
  }

  using ProfilePoint = glm::vec2;
  const auto profile = std::array<ProfilePoint, 5>{
    {{0.0f, 0.0f}, {0.15f, 1.0f}, {0.5f, 1.0f}, {0.65f, 0.0f}, {1.0f, 0.0f}}
  };

  const auto side_ribs = std::max(1, static_cast<i32>(std::lround(panel_half * 2.0f / rib_pitch)));
  const auto side_pitch = panel_half * 2.0f / static_cast<f32>(side_ribs);
  const auto side_crest = half.z - 0.01f;
  const auto side_y0 = -half.y + rail_bottom;
  const auto side_y1 = half.y - rail_top;

  for (const auto sign_z : {-1.0f, 1.0f}) {
    for (i32 rib = 0; rib < side_ribs; ++rib) {
      for (usize i = 0; i < 4; ++i) {
        const auto x_a = -panel_half + (static_cast<f32>(rib) + profile[i].x) * side_pitch;
        const auto x_b = -panel_half + (static_cast<f32>(rib) + profile[i + 1].x) * side_pitch;
        const auto z_a = sign_z * (side_crest - rib_depth * (1.0f - profile[i].y));
        const auto z_b = sign_z * (side_crest - rib_depth * (1.0f - profile[i + 1].y));

        const auto strip = std::array<glm::vec3, 4>{
          glm::vec3(x_a, side_y0, z_a),
          glm::vec3(x_b, side_y0, z_b),
          glm::vec3(x_b, side_y1, z_b),
          glm::vec3(x_a, side_y1, z_a),
        };
        add_polygon(request, strip, {0.0f, 0.0f, sign_z}, tile_size);
      }
    }
  }

  const auto roof_half = half.z - rail_width;
  const auto roof_ribs = std::max(1, static_cast<i32>(std::lround(roof_half * 2.0f / rib_pitch)));
  const auto roof_pitch = roof_half * 2.0f / static_cast<f32>(roof_ribs);
  const auto roof_crest = half.y - 0.01f;

  for (i32 rib = 0; rib < roof_ribs; ++rib) {
    for (usize i = 0; i < 4; ++i) {
      const auto z_a = -roof_half + (static_cast<f32>(rib) + profile[i].x) * roof_pitch;
      const auto z_b = -roof_half + (static_cast<f32>(rib) + profile[i + 1].x) * roof_pitch;
      const auto y_a = roof_crest - rib_depth * (1.0f - profile[i].y);
      const auto y_b = roof_crest - rib_depth * (1.0f - profile[i + 1].y);

      const auto strip = std::array<glm::vec3, 4>{
        glm::vec3(-panel_half, y_a, z_a),
        glm::vec3(-panel_half, y_b, z_b),
        glm::vec3(panel_half, y_b, z_b),
        glm::vec3(panel_half, y_a, z_a),
      };
      add_polygon(request, strip, {0.0f, 1.0f, 0.0f}, tile_size);
    }
  }

  return request;
}

auto make_jersey_barrier_mesh(glm::vec3 size, f32 top_width, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{
    .name = std::format("jersey barrier {:.2f}x{:.2f}x{:.2f}", size.x, size.y, size.z)
  };

  const auto half_length = size.x * 0.5f;
  const auto height = size.y;
  const auto base_half = size.z * 0.5f;
  const auto top_half = std::clamp(top_width * 0.5f, 0.02f, base_half * 0.9f);
  const auto bottom_y = -height * 0.5f;
  const auto knee_z = top_half + (base_half - top_half) * 0.45f;

  constexpr auto PROFILE_SIZE = usize{8};
  const auto profile = std::array<glm::vec2, PROFILE_SIZE>{{
    {base_half, bottom_y},
    {base_half, bottom_y + 0.12f * height},
    {knee_z, bottom_y + 0.45f * height},
    {top_half, bottom_y + height},
    {-top_half, bottom_y + height},
    {-knee_z, bottom_y + 0.45f * height},
    {-base_half, bottom_y + 0.12f * height},
    {-base_half, bottom_y},
  }};

  const auto chamfer = std::min(0.07f, half_length * 0.2f);
  const auto segments = std::max(4u, static_cast<u32>(std::lround(size.x / 0.3f)));
  const auto ring_count = segments + 3;

  const auto ring_x = [&](u32 ring) -> f32 {
    if (ring == 0) {
      return -half_length;
    }

    if (ring == ring_count - 1) {
      return half_length;
    }

    const auto t = static_cast<f32>(ring - 1) / static_cast<f32>(segments);
    return -half_length + chamfer + (half_length - chamfer) * 2.0f * t;
  };

  auto positions = std::vector<glm::vec3>(static_cast<usize>(ring_count) * PROFILE_SIZE);
  for (u32 ring = 0; ring < ring_count; ++ring) {
    const auto is_end = ring == 0 || ring == ring_count - 1;
    for (usize i = 0; i < PROFILE_SIZE; ++i) {
      const auto z = profile[i].x * (is_end ? 0.88f : 1.0f);
      const auto y = is_end ? bottom_y + (profile[i].y - bottom_y) * 0.94f : profile[i].y;
      positions[ring * PROFILE_SIZE + i] = glm::vec3(ring_x(ring), y, z);
    }
  }

  const auto seed = hash_u32(
    std::bit_cast<u32>(size.x) ^ hash_u32(std::bit_cast<u32>(size.y)) ^ hash_u32(std::bit_cast<u32>(size.z) + 17)
  );
  const auto chip_count = 4 + seed % 3;
  const auto chip_vertices = std::array<usize, 4>{3, 4, 1, 6};
  const auto core_y = bottom_y + 0.4f * height;
  for (u32 chip = 0; chip < chip_count; ++chip) {
    const auto hash = hash_u32(seed + chip * 7919);
    const auto ring = 2 + hash % (ring_count - 4);
    const auto vertex = chip_vertices[(hash >> 8) % chip_vertices.size()];
    const auto depth = 0.015f + 0.03f * to_unit(hash_u32(hash + 1));

    for (i32 offset = -1; offset <= 1; ++offset) {
      auto& point = positions[(static_cast<i32>(ring) + offset) * PROFILE_SIZE + vertex];
      const auto direction = glm::normalize(glm::vec3(0.0f, core_y - point.y, -point.z));
      point += direction * (offset == 0 ? depth : depth * 0.45f);
    }
  }

  for (u32 ring = 0; ring + 1 < ring_count; ++ring) {
    for (usize i = 0; i < PROFILE_SIZE; ++i) {
      const auto next = (i + 1) % PROFILE_SIZE;
      const auto delta = profile[next] - profile[i];
      auto hint = glm::vec3(0.0f, -delta.x, delta.y);
      if (ring == 0) {
        hint.x = -0.7f * glm::length(delta);
      } else if (ring + 2 == ring_count) {
        hint.x = 0.7f * glm::length(delta);
      }

      const auto a = positions[ring * PROFILE_SIZE + i];
      const auto b = positions[(ring + 1) * PROFILE_SIZE + i];
      const auto c = positions[(ring + 1) * PROFILE_SIZE + next];
      const auto d = positions[ring * PROFILE_SIZE + next];
      add_polygon(request, std::array<glm::vec3, 3>{a, b, c}, hint, tile_size);
      add_polygon(request, std::array<glm::vec3, 3>{a, c, d}, hint, tile_size);
    }
  }

  for (const auto ring : {0u, ring_count - 1}) {
    const auto base = ring * PROFILE_SIZE;
    const auto hint = glm::vec3(ring == 0 ? -1.0f : 1.0f, 0.0f, 0.0f);
    for (usize k = 0; k < 3; ++k) {
      const auto trapezoid = std::array<glm::vec3, 4>{
        positions[base + k], positions[base + k + 1], positions[base + 6 - k], positions[base + 7 - k]
      };
      add_polygon(request, trapezoid, hint, tile_size);
    }
  }

  return request;
}

auto make_sandbag_mesh(glm::vec3 size, u32 seed, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{
    .name = std::format("sandbag {:.2f}x{:.2f}x{:.2f} #{}", size.x, size.y, size.z, seed)
  };

  constexpr auto RINGS = 14u;
  constexpr auto SEGMENTS = 26u;
  constexpr auto FLATTEN = 0.78f;

  const auto half = size * 0.5f;
  const auto fold_amplitude = 0.08f * std::min(size.y, size.z);
  const auto perimeter = 2.0f * (size.y + size.z) * 0.85f;
  const auto angle_step = 2.0f * std::numbers::pi_v<f32> / static_cast<f32>(SEGMENTS);

  const auto signed_pow = [](f32 value, f32 exponent) -> f32 {
    return std::copysign(std::pow(std::abs(value), exponent), value);
  };

  auto phases = std::array<f32, 3>{};
  for (u32 i = 0; i < phases.size(); ++i) {
    phases[i] = to_unit(hash_u32(seed * 2654435761U + i * 40503U + 1)) * 2.0f * std::numbers::pi_v<f32>;
  }

  const auto stride = SEGMENTS + 1;
  auto positions = std::vector<glm::vec3>(static_cast<usize>(RINGS + 1) * stride);
  auto uvs = std::vector<glm::vec2>(positions.size());
  for (u32 ring = 0; ring <= RINGS; ++ring) {
    const auto phi = -std::numbers::pi_v<f32> * 0.5f + std::numbers::pi_v<f32> * static_cast<f32>(ring) / RINGS;
    const auto along = signed_pow(std::sin(phi), 0.85f);
    const auto ring_scale = signed_pow(std::cos(phi), 0.6f);
    const auto pinch = 1.0f - 0.3f * glm::smoothstep(0.75f, 1.0f, std::abs(along));

    for (u32 i = 0; i <= SEGMENTS; ++i) {
      const auto angle = static_cast<f32>(i % SEGMENTS) * angle_step;
      auto y = half.y * signed_pow(std::cos(angle), 0.75f) * ring_scale * pinch;
      const auto z = -half.z * signed_pow(std::sin(angle), 0.75f) * ring_scale * pinch;

      y = std::max(y, -FLATTEN * half.y);
      y = -half.y + (y + FLATTEN * half.y) / ((1.0f + FLATTEN) * half.y) * size.y;

      auto position = glm::vec3(half.x * along, y, z);
      const auto direction = glm::normalize(position / half + glm::vec3(1.0e-4f));
      const auto fold = 0.5f * std::sin(7.0f * position.x + phases[0] + 3.0f * position.z) +
                        0.35f * std::sin(11.0f * position.y + phases[1] - 5.0f * position.x) +
                        0.25f * std::sin(9.0f * position.z + phases[2] + 4.0f * position.y);
      position += direction * (fold * fold_amplitude * ring_scale);

      const auto index = ring * stride + i;
      positions[index] = position;
      const auto around = static_cast<f32>(i) * angle_step / (2.0f * std::numbers::pi_v<f32>) * perimeter;
      uvs[index] = glm::vec2(position.x + half.x, around) / tile_size;
    }
  }

  auto indices = std::vector<u32>();
  indices.reserve(static_cast<usize>(RINGS) * SEGMENTS * 6);
  auto normals = std::vector<glm::vec3>(positions.size(), glm::vec3(0.0f));
  const auto unique_of = [&](u32 index) -> u32 {
    const auto ring = index / stride;
    return ring * stride + (index % stride) % SEGMENTS;
  };

  for (u32 ring = 0; ring < RINGS; ++ring) {
    for (u32 i = 0; i < SEGMENTS; ++i) {
      const auto a = ring * stride + i;
      const auto b = a + 1;
      const auto c = (ring + 1) * stride + i + 1;
      const auto d = (ring + 1) * stride + i;

      for (auto triangle : {std::array<u32, 3>{a, b, c}, std::array<u32, 3>{a, c, d}}) {
        const auto edge_a = positions[triangle[1]] - positions[triangle[0]];
        const auto edge_b = positions[triangle[2]] - positions[triangle[0]];
        const auto cross = glm::cross(edge_a, edge_b);
        const auto centroid = (positions[triangle[0]] + positions[triangle[1]] + positions[triangle[2]]) / 3.0f;
        if (glm::dot(cross, centroid) < 0.0f) {
          std::swap(triangle[1], triangle[2]);
        }

        const auto face = glm::dot(cross, centroid) < 0.0f ? -cross : cross;
        for (const auto index : triangle) {
          normals[unique_of(index)] += face;
          indices.emplace_back(index);
        }
      }
    }
  }

  request.vertices.reserve(positions.size());
  for (u32 index = 0; index < positions.size(); ++index) {
    const auto normal = normals[unique_of(index)];
    const auto is_valid = glm::length(normal) > 1.0e-12f;
    const auto unit_normal = is_valid ? glm::normalize(normal) : glm::vec3(0.0f, 1.0f, 0.0f);
    request.vertices.emplace_back(to_vertex(positions[index], unit_normal, uvs[index]));
  }

  request.indices = std::move(indices);
  return request;
}

auto make_window_frame_mesh(glm::vec3 size, f32 border, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{
    .name = std::format("window frame {:.2f}x{:.2f}x{:.2f}", size.x, size.y, size.z)
  };

  const auto half = size * 0.5f;
  const auto width = std::clamp(border, 0.01f, std::min(half.x, half.y) * 0.8f);

  add_box(request, {0.0f, half.y - width * 0.5f, 0.0f}, {half.x, width * 0.5f, half.z}, tile_size);
  add_box(request, {0.0f, -half.y + width * 0.5f, 0.0f}, {half.x, width * 0.5f, half.z}, tile_size);
  for (const auto sign_x : {-1.0f, 1.0f}) {
    add_box(request, {sign_x * (half.x - width * 0.5f), 0.0f, 0.0f}, {width * 0.5f, half.y - width, half.z}, tile_size);
  }

  const auto overhang = 0.07f;
  const auto slope_drop = width * 0.55f;
  const auto bar_top = -half.y + width;
  const auto front_z = half.z + overhang;
  const auto sill_end = [&](f32 x) -> std::array<glm::vec3, 4> {
    return {
      glm::vec3(x, bar_top, half.z),
      glm::vec3(x, bar_top - slope_drop, front_z),
      glm::vec3(x, -half.y, front_z),
      glm::vec3(x, -half.y, half.z),
    };
  };
  const auto sill_ends = std::array<std::array<glm::vec3, 4>, 2>{sill_end(-half.x), sill_end(half.x)};
  add_polygon(request, sill_ends[0], {-1.0f, 0.0f, 0.0f}, tile_size);
  add_polygon(request, sill_ends[1], {1.0f, 0.0f, 0.0f}, tile_size);

  const auto sill_slope = std::array<glm::vec3, 4>{
    sill_ends[0][0], sill_ends[0][1], sill_ends[1][1], sill_ends[1][0]
  };
  const auto sill_front = std::array<glm::vec3, 4>{
    sill_ends[0][1], sill_ends[0][2], sill_ends[1][2], sill_ends[1][1]
  };
  const auto sill_bottom = std::array<glm::vec3, 4>{
    sill_ends[0][2], sill_ends[0][3], sill_ends[1][3], sill_ends[1][2]
  };
  add_polygon(request, sill_slope, {0.0f, overhang, slope_drop}, tile_size);
  add_polygon(request, sill_front, {0.0f, 0.0f, 1.0f}, tile_size);
  add_polygon(request, sill_bottom, {0.0f, -1.0f, 0.0f}, tile_size);

  const auto mullion = width * 0.2f;
  add_box(request, {0.0f, 0.0f, 0.0f}, {mullion, half.y - width, half.z * 0.35f}, tile_size);
  add_box(request, {0.0f, 0.0f, 0.0f}, {half.x - width, mullion, half.z * 0.35f}, tile_size);

  return request;
}

auto make_hex_column_mesh(f32 radius, f32 height, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{.name = std::format("hex column r{:.2f} h{:.2f}", radius, height)};
  request.vertices.reserve(6 * 4 + 12);
  request.indices.reserve(6 * 6 + 12);

  auto outline = std::array<glm::vec2, 6>{};
  for (usize i = 0; i < outline.size(); ++i) {
    const auto angle = static_cast<f32>(i) * std::numbers::pi_v<f32> / 3.0f;
    outline[i] = glm::vec2(std::cos(angle), -std::sin(angle)) * radius;
  }

  add_prism(request, outline, -height * 0.5f, height * 0.5f, -1, tile_size);
  return request;
}

auto make_obelisk_mesh(glm::vec3 size, f32 top_scale, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{
    .name = std::format("obelisk {:.2f}x{:.2f}x{:.2f} t{:.2f}", size.x, size.y, size.z, top_scale)
  };
  request.vertices.reserve(4 * 4 + 4 * 3 + 4);
  request.indices.reserve(4 * 6 + 4 * 3 + 6);

  constexpr auto SHAFT_FRACTION = 0.88f;

  const auto half = size * 0.5f;
  const auto taper = std::clamp(top_scale, 0.05f, 1.0f);
  const auto shaft_y = -half.y + size.y * SHAFT_FRACTION;
  const auto corner_signs = std::array<glm::vec2, 4>{{{-1.0f, -1.0f}, {1.0f, -1.0f}, {1.0f, 1.0f}, {-1.0f, 1.0f}}};

  auto base = std::array<glm::vec3, 4>{};
  auto shoulder = std::array<glm::vec3, 4>{};
  for (usize i = 0; i < corner_signs.size(); ++i) {
    base[i] = glm::vec3(corner_signs[i].x * half.x, -half.y, corner_signs[i].y * half.z);
    shoulder[i] = glm::vec3(corner_signs[i].x * half.x * taper, shaft_y, corner_signs[i].y * half.z * taper);
  }

  const auto apex = glm::vec3(0.0f, half.y, 0.0f);
  add_polygon(request, base, {0.0f, -1.0f, 0.0f}, tile_size);

  for (usize i = 0; i < base.size(); ++i) {
    const auto next = (i + 1) % base.size();
    const auto mid = (base[i] + base[next]) * 0.5f;
    const auto outward = glm::vec3(mid.x, 0.0f, mid.z);

    const auto wall = std::array<glm::vec3, 4>{base[i], base[next], shoulder[next], shoulder[i]};
    const auto cap = std::array<glm::vec3, 3>{shoulder[i], shoulder[next], apex};
    add_polygon(request, wall, outward, tile_size);
    add_polygon(request, cap, outward + glm::vec3(0.0f, 0.2f, 0.0f), tile_size);
  }

  return request;
}

auto make_crystal_mesh(glm::vec3 size, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{
    .name = std::format("crystal {:.2f}x{:.2f}x{:.2f}", size.x, size.y, size.z)
  };
  request.vertices.reserve(8 * 3);
  request.indices.reserve(8 * 3);

  const auto half = size * 0.5f;
  const auto equator = std::array<glm::vec3, 4>{
    glm::vec3(half.x, 0.0f, 0.0f),
    glm::vec3(0.0f, 0.0f, half.z),
    glm::vec3(-half.x, 0.0f, 0.0f),
    glm::vec3(0.0f, 0.0f, -half.z),
  };

  for (const auto sign : {-1.0f, 1.0f}) {
    const auto apex = glm::vec3(0.0f, sign * half.y, 0.0f);
    for (usize i = 0; i < equator.size(); ++i) {
      const auto face = std::array<glm::vec3, 3>{apex, equator[i], equator[(i + 1) % equator.size()]};
      add_polygon(request, face, (face[0] + face[1] + face[2]) / 3.0f, tile_size);
    }
  }

  return request;
}

auto make_ring_mesh(f32 outer_radius, f32 thickness, f32 inner_ratio, u32 segments, f32 tile_size)
  -> ProceduralMesh {
  auto request = ProceduralMesh{
    .name = std::format("ring r{:.2f} t{:.2f} i{:.2f}", outer_radius, thickness, inner_ratio)
  };
  segments = std::max(segments, 3u);
  request.vertices.reserve(segments * 16);
  request.indices.reserve(segments * 24);

  const auto inner_radius = outer_radius * std::clamp(inner_ratio, 0.05f, 0.95f);
  const auto half_thickness = thickness * 0.5f;
  const auto angle_step = 2.0f * std::numbers::pi_v<f32> / static_cast<f32>(segments);

  const auto ring_direction = [&](u32 index) -> glm::vec3 {
    const auto angle = static_cast<f32>(index) * angle_step;
    return {std::cos(angle), 0.0f, -std::sin(angle)};
  };
  const auto at = [](glm::vec3 direction, f32 radius, f32 y) -> glm::vec3 {
    return {direction.x * radius, y, direction.z * radius};
  };

  for (u32 i = 0; i < segments; ++i) {
    const auto a = ring_direction(i);
    const auto b = ring_direction((i + 1) % segments);
    const auto outward = a + b;

    for (const auto sign : {-1.0f, 1.0f}) {
      const auto y = sign * half_thickness;
      const auto cap = std::array<glm::vec3, 4>{
        at(a, inner_radius, y), at(a, outer_radius, y), at(b, outer_radius, y), at(b, inner_radius, y)
      };
      add_polygon(request, cap, {0.0f, sign, 0.0f}, tile_size);
    }

    const auto outer_wall = std::array<glm::vec3, 4>{
      at(a, outer_radius, -half_thickness),
      at(b, outer_radius, -half_thickness),
      at(b, outer_radius, half_thickness),
      at(a, outer_radius, half_thickness),
    };
    add_polygon(request, outer_wall, outward, tile_size);

    const auto inner_wall = std::array<glm::vec3, 4>{
      at(a, inner_radius, -half_thickness),
      at(b, inner_radius, -half_thickness),
      at(b, inner_radius, half_thickness),
      at(a, inner_radius, half_thickness),
    };
    add_polygon(request, inner_wall, -outward, tile_size);
  }

  return request;
}

auto make_chevron_mesh(glm::vec3 size, f32 arm_width, f32 tile_size) -> ProceduralMesh {
  auto request = ProceduralMesh{
    .name = std::format("chevron {:.2f}x{:.2f}x{:.2f} w{:.2f}", size.x, size.y, size.z, arm_width)
  };
  request.vertices.reserve(2 * 6 * 4);
  request.indices.reserve(2 * 6 * 6);

  const auto half = size * 0.5f;
  const auto width = std::clamp(arm_width, 0.01f, size.z * 0.9f);

  for (const auto sign : {-1.0f, 1.0f}) {
    const auto arm = std::array<glm::vec2, 4>{
      glm::vec2(0.0f, -half.z),
      glm::vec2(sign * half.x, half.z - width),
      glm::vec2(sign * half.x, half.z),
      glm::vec2(0.0f, -half.z + width),
    };

    add_prism(request, arm, -half.y, half.y, 3, tile_size);
  }

  return request;
}

auto make_sky_dome_mesh(f32 radius, u32 segments, u32 rings) -> ProceduralMesh {
  auto request = ProceduralMesh{.name = std::format("sky dome r{:.1f}", radius)};
  segments = std::max(segments, 8u);
  rings = std::max(rings, 4u);

  const auto stride = segments + 1;
  request.vertices.reserve(static_cast<usize>(stride) * (rings + 1));
  request.indices.reserve(static_cast<usize>(segments) * rings * 6);

  for (u32 ring = 0; ring <= rings; ++ring) {
    const auto v = static_cast<f32>(ring) / static_cast<f32>(rings);
    const auto polar = v * std::numbers::pi_v<f32>;

    for (u32 i = 0; i <= segments; ++i) {
      const auto u = static_cast<f32>(i) / static_cast<f32>(segments);
      const auto azimuth = u * 2.0f * std::numbers::pi_v<f32>;
      const auto direction = glm::vec3(
        std::sin(polar) * std::cos(azimuth), std::cos(polar), std::sin(polar) * std::sin(azimuth)
      );

      request.vertices.emplace_back(to_vertex(direction * radius, -direction, {u, v}));
    }
  }

  for (u32 ring = 0; ring < rings; ++ring) {
    for (u32 i = 0; i < segments; ++i) {
      const auto upper = ring * stride + i;
      const auto lower = (ring + 1) * stride + i;

      for (const auto index : std::array<u32, 6>{upper, lower, upper + 1, upper + 1, lower, lower + 1}) {
        request.indices.emplace_back(index);
      }
    }
  }

  return request;
}
auto build_model(const ProceduralMesh& mesh) -> option<ModelData> {
  auto source = MeshSource{.name = mesh.name, .indices = mesh.indices};
  source.positions.reserve(mesh.vertices.size());
  source.normals.reserve(mesh.vertices.size());
  source.texcoords.reserve(mesh.vertices.size());
  for (const auto& vertex : mesh.vertices) {
    source.positions.emplace_back(vertex.position[0], vertex.position[1], vertex.position[2]);
    source.normals.emplace_back(vertex.normal[0], vertex.normal[1], vertex.normal[2]);
    source.texcoords.emplace_back(vertex.uv[0], vertex.uv[1]);
  }

  auto built = build_mesh(source);
  if (!built.has_value()) {
    return nullopt;
  }

  auto model = ModelData{};
  model.name = mesh.name;
  model.meshes.push_back(std::move(built.value()));

  auto& root_group = model.mesh_groups.emplace_back();
  root_group.name = "Root";
  root_group.mesh_indices.push_back(0);

  return model;
}
} // namespace ox::shooter
