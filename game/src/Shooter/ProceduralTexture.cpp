#include "ProceduralTexture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>
#include <vulkan/vulkan_core.h>

namespace ox::shooter {
struct Scratch {
  glm::vec2 from = {};
  glm::vec2 to = {};
  f32 strength = 0.0f;
};

struct Pixel {
  f32 u = 0.0f;
  f32 v = 0.0f;
  f32 px = 0.0f;
  u32 x = 0;
  u32 y = 0;
  u32 seed = 0;
  std::span<const Scratch> scratches = {};
};

struct Texel {
  glm::vec3 albedo = {};
  f32 height = 0.5f;
  f32 roughness = 0.8f;
  f32 metallic = 0.0f;
  f32 occlusion = 1.0f;
  glm::vec3 emission = {};
};

struct PatternParams {
  f32 normal_strength = 8.0f;
  f32 ao_gain = 4.0f;
};

struct VoronoiCell {
  f32 nearest = 0.0f;
  f32 second = 0.0f;
  u32 hash = 0;
};

struct HexCell {
  f32 edge = 0.0f;
  u32 hash = 0;
};

enum class MapKind : u8 { Color, Normal, Data };

static auto hash_u32(u32 value) -> u32 {
  value ^= value >> 16;
  value *= 0x7feb352dU;
  value ^= value >> 15;
  value *= 0x846ca68bU;
  value ^= value >> 16;
  return value;
}

static auto hash_cell(u32 x, u32 y, u32 seed) -> u32 {
  return hash_u32(x * 0x9e3779b1U ^ hash_u32(y + seed * 0x85ebca6bU + 0x165667b1U));
}

static auto to_unit(u32 hash) -> f32 {
  return static_cast<f32>(hash >> 8) * (1.0f / 16777216.0f);
}

static auto saturate(f32 value) -> f32 {
  return std::clamp(value, 0.0f, 1.0f);
}

static auto smooth_step(f32 edge0, f32 edge1, f32 value) -> f32 {
  const auto t = saturate((value - edge0) / (edge1 - edge0));
  return t * t * (3.0f - 2.0f * t);
}

static auto fract(f32 value) -> f32 {
  return value - std::floor(value);
}

static auto line_mask(f32 distance, f32 half_width, f32 px) -> f32 {
  return saturate((half_width - distance) / px + 0.5f);
}

static auto tile_distance(f32 t, f32 cells) -> f32 {
  const auto f = fract(t * cells);
  return std::min(f, 1.0f - f) / cells;
}

static auto edge_distance(const Pixel& p) -> f32 {
  return std::min(std::min(p.u, 1.0f - p.u), std::min(p.v, 1.0f - p.v));
}

static auto pixel_noise(const Pixel& p, u32 salt) -> f32 {
  return to_unit(hash_cell(p.x, p.y, p.seed + salt)) - 0.5f;
}

static auto value_noise(f32 x, f32 y, u32 period_x, u32 period_y, u32 seed) -> f32 {
  const auto floor_x = std::floor(x);
  const auto floor_y = std::floor(y);
  const auto tx = x - floor_x;
  const auto ty = y - floor_y;

  const auto x0 = static_cast<u32>(floor_x) % period_x;
  const auto y0 = static_cast<u32>(floor_y) % period_y;
  const auto x1 = (x0 + 1) % period_x;
  const auto y1 = (y0 + 1) % period_y;

  const auto sx = tx * tx * (3.0f - 2.0f * tx);
  const auto sy = ty * ty * (3.0f - 2.0f * ty);

  const auto top = glm::mix(to_unit(hash_cell(x0, y0, seed)), to_unit(hash_cell(x1, y0, seed)), sx);
  const auto bottom = glm::mix(to_unit(hash_cell(x0, y1, seed)), to_unit(hash_cell(x1, y1, seed)), sx);
  return glm::mix(top, bottom, sy);
}

static auto stretched_noise(const Pixel& p, u32 period_x, u32 period_y, u32 salt) -> f32 {
  return value_noise(
    p.u * static_cast<f32>(period_x), p.v * static_cast<f32>(period_y), period_x, period_y, p.seed + salt
  );
}

static auto fbm(const Pixel& p, u32 period_x, u32 period_y, u32 octaves, u32 salt) -> f32 {
  auto sum = 0.0f;
  auto total = 0.0f;
  auto amplitude = 0.5f;

  for (u32 octave = 0; octave < octaves; ++octave) {
    const auto octave_period_x = period_x << octave;
    const auto octave_period_y = period_y << octave;
    const auto noise = value_noise(
      p.u * static_cast<f32>(octave_period_x),
      p.v * static_cast<f32>(octave_period_y),
      octave_period_x,
      octave_period_y,
      p.seed + salt + octave * 131
    );

    sum += noise * amplitude;
    total += amplitude;
    amplitude *= 0.5f;
  }

  return sum / total;
}

static auto ridged(f32 noise) -> f32 {
  return 1.0f - std::abs(noise * 2.0f - 1.0f);
}

static auto dot_field(const Pixel& p, i32 cells, f32 radius, f32 density, u32 salt) -> f32 {
  const auto cell_u = p.u * static_cast<f32>(cells);
  const auto cell_v = p.v * static_cast<f32>(cells);
  const auto base_x = static_cast<i32>(std::floor(cell_u));
  const auto base_y = static_cast<i32>(std::floor(cell_v));

  auto coverage = 0.0f;
  for (i32 dy = -1; dy <= 1; ++dy) {
    for (i32 dx = -1; dx <= 1; ++dx) {
      const auto grid_x = base_x + dx;
      const auto grid_y = base_y + dy;
      const auto wrapped_x = static_cast<u32>((grid_x % cells + cells) % cells);
      const auto wrapped_y = static_cast<u32>((grid_y % cells + cells) % cells);

      const auto hash = hash_cell(wrapped_x, wrapped_y, p.seed + salt);
      if (to_unit(hash) > density) {
        continue;
      }

      const auto center_u = static_cast<f32>(grid_x) + 0.2f + 0.6f * to_unit(hash_u32(hash + 1));
      const auto center_v = static_cast<f32>(grid_y) + 0.2f + 0.6f * to_unit(hash_u32(hash + 2));
      const auto size = radius * (0.4f + 0.6f * to_unit(hash_u32(hash + 3)));
      const auto distance = glm::length(glm::vec2(cell_u - center_u, cell_v - center_v)) / static_cast<f32>(cells);

      coverage = std::max(coverage, line_mask(distance, size, p.px));
    }
  }

  return coverage;
}

// nearest and second nearest feature point distance in uv units
static auto cell_distances(const Pixel& p, i32 cells, u32 salt) -> glm::vec2 {
  const auto cell_u = p.u * static_cast<f32>(cells);
  const auto cell_v = p.v * static_cast<f32>(cells);
  const auto base_x = static_cast<i32>(std::floor(cell_u));
  const auto base_y = static_cast<i32>(std::floor(cell_v));

  auto nearest = 8.0f;
  auto second = 8.0f;
  for (i32 dy = -1; dy <= 1; ++dy) {
    for (i32 dx = -1; dx <= 1; ++dx) {
      const auto grid_x = base_x + dx;
      const auto grid_y = base_y + dy;
      const auto wrapped_x = static_cast<u32>((grid_x % cells + cells) % cells);
      const auto wrapped_y = static_cast<u32>((grid_y % cells + cells) % cells);

      const auto hash = hash_cell(wrapped_x, wrapped_y, p.seed + salt);
      const auto center_u = static_cast<f32>(grid_x) + to_unit(hash_u32(hash + 1));
      const auto center_v = static_cast<f32>(grid_y) + to_unit(hash_u32(hash + 2));
      const auto distance = glm::length(glm::vec2(cell_u - center_u, cell_v - center_v));

      if (distance < nearest) {
        second = nearest;
        nearest = distance;
      } else if (distance < second) {
        second = distance;
      }
    }
  }

  return glm::vec2(nearest, second) / static_cast<f32>(cells);
}

static auto make_scratches(u32 seed) -> std::array<Scratch, 8> {
  auto scratches = std::array<Scratch, 8>{};

  for (u32 i = 0; i < scratches.size(); ++i) {
    const auto base = hash_cell(i, 7, seed);
    const auto from = glm::vec2(0.1f + 0.8f * to_unit(hash_u32(base + 1)), 0.1f + 0.8f * to_unit(hash_u32(base + 2)));
    const auto angle = to_unit(hash_u32(base + 3)) * 2.0f * std::numbers::pi_v<f32>;
    const auto length = 0.06f + 0.14f * to_unit(hash_u32(base + 4));
    const auto to = glm::clamp(from + glm::vec2(std::cos(angle), std::sin(angle)) * length, 0.02f, 0.98f);

    scratches[i] = Scratch{.from = from, .to = to, .strength = 0.4f + 0.6f * to_unit(hash_u32(base + 5))};
  }

  return scratches;
}

static auto scratch_mask(const Pixel& p, f32 half_width) -> f32 {
  const auto point = glm::vec2(p.u, p.v);
  auto mask = 0.0f;

  for (const auto& scratch : p.scratches) {
    const auto edge = scratch.to - scratch.from;
    const auto t = saturate(glm::dot(point - scratch.from, edge) / glm::dot(edge, edge));
    const auto distance = glm::length(point - (scratch.from + edge * t));

    mask = std::max(mask, line_mask(distance, half_width, p.px) * scratch.strength);
  }

  return mask;
}

// sawtooth streaks that start sharp at the top of each period and fade downwards, v points up
static auto drip(const Pixel& p, u32 columns, u32 salt) -> f32 {
  const auto column_pos = p.u * static_cast<f32>(columns);
  const auto column = static_cast<u32>(std::floor(column_pos));
  const auto hash = hash_cell(column, 5, p.seed + salt);
  if (to_unit(hash) < 0.55f) {
    return 0.0f;
  }

  const auto along = fract(p.v + to_unit(hash_u32(hash + 1)));
  const auto across = std::abs(fract(column_pos) - 0.5f) * 2.0f;
  const auto width = 0.35f + 0.5f * to_unit(hash_u32(hash + 2)) * along;
  const auto wobble = 0.6f + 0.4f * stretched_noise(p, columns, 6, salt + 9);

  return along * along * (1.0f - smooth_step(width * 0.4f, width, across)) * wobble;
}

static auto weave(const Pixel& p, f32 threads) -> f32 {
  const auto cell_u = p.u * threads;
  const auto cell_v = p.v * threads;
  const auto a = fract(cell_u);
  const auto b = fract(cell_v);
  const auto is_odd = ((static_cast<i32>(std::floor(cell_u)) + static_cast<i32>(std::floor(cell_v))) & 1) != 0;
  const auto across_u = std::sin(std::numbers::pi_v<f32> * a);
  const auto across_v = std::sin(std::numbers::pi_v<f32> * b);

  return is_odd ? std::max(across_u, across_v * 0.4f) : std::max(across_v, across_u * 0.4f);
}

static auto thread_tone(const Pixel& p, f32 threads, u32 salt) -> f32 {
  const auto cell_x = static_cast<u32>(std::floor(p.u * threads));
  const auto cell_y = static_cast<u32>(std::floor(p.v * threads));
  return to_unit(hash_cell(cell_x, cell_y, p.seed + salt)) - 0.5f;
}

static auto tactical_floor(const Pixel& p) -> Texel {
  const auto cell_x = static_cast<u32>(std::floor(p.u * 4.0f));
  const auto cell_y = static_cast<u32>(std::floor(p.v * 4.0f));
  const auto tile_tone = (to_unit(hash_cell(cell_x, cell_y, p.seed + 3)) - 0.5f) * 0.04f;
  const auto mottle = fbm(p, 4, 4, 4, 0) - 0.5f;

  const auto base = 0.17f + tile_tone + mottle * 0.08f + pixel_noise(p, 11) * 0.02f;
  auto albedo = glm::vec3(base * 0.97f, base, base * 1.04f);
  auto roughness = 0.32f + (fbm(p, 12, 12, 3, 50) - 0.5f) * 0.2f;

  const auto scuff = smooth_step(0.68f, 0.8f, stretched_noise(p, 32, 5, 60)) * smooth_step(0.5f, 0.65f, fbm(p, 6, 6, 2, 61));
  albedo += glm::vec3(0.05f * scuff);
  roughness += 0.35f * scuff;

  const auto seam_distance = std::min(tile_distance(p.u, 4.0f), tile_distance(p.v, 4.0f));
  const auto groove = std::max(
    line_mask(seam_distance, 0.0032f, p.px), line_mask(edge_distance(p), 0.006f, p.px)
  );
  const auto bevel = 1.0f - smooth_step(0.0f, 0.012f, seam_distance);
  albedo = glm::mix(albedo, albedo * 0.45f, groove);
  roughness = glm::mix(roughness, 0.95f, groove);

  auto height = 0.7f + mottle * 0.1f - groove * 0.55f - bevel * 0.1f;

  const auto row_distance = std::abs(fract(p.v * 4.0f) - 0.5f) / 4.0f;
  const auto is_lane_row = (cell_y & 1) == 1;
  const auto dash = smooth_step(0.0f, 0.03f, 0.25f - std::abs(fract(p.u * 8.0f) - 0.25f));
  const auto worn = smooth_step(0.4f, 0.55f, fbm(p, 10, 10, 3, 70));
  const auto lane = is_lane_row ? line_mask(row_distance, 0.0045f, p.px) * dash * worn * 0.85f : 0.0f;
  albedo = glm::mix(albedo, glm::vec3(0.60f, 0.50f, 0.08f), lane);
  roughness = glm::mix(roughness, 0.85f, lane);
  height += lane * 0.05f;

  const auto du = tile_distance(p.u, 4.0f);
  const auto dv = tile_distance(p.v, 4.0f);
  if (du < 0.02f && dv < 0.02f) {
    const auto tick = std::max(line_mask(du, 0.0035f, p.px), line_mask(dv, 0.0035f, p.px));
    albedo = glm::mix(albedo, glm::vec3(0.55f, 0.46f, 0.08f), tick * 0.4f * worn);
  }

  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f - groove * 0.5f};
}

static auto weathered_concrete(const Pixel& p) -> Texel {
  const auto blotch = fbm(p, 3, 3, 4, 0) - 0.5f;
  const auto fine = fbm(p, 24, 24, 3, 10) - 0.5f;
  const auto base = 0.58f + blotch * 0.26f + fine * 0.10f + pixel_noise(p, 11) * 0.04f;
  auto albedo = glm::vec3(base * 1.02f, base, base * 0.95f);

  const auto aggregate = dot_field(p, 96, 0.0042f, 0.55f, 31);
  const auto pores = dot_field(p, 64, 0.0030f, 0.28f, 21);
  auto height = 0.55f + blotch * 0.2f + fine * 0.5f + aggregate * 0.3f - pores * 0.55f;
  albedo *= (1.0f + aggregate * 0.12f) * (1.0f - pores * 0.4f);

  const auto cells = cell_distances(p, 5, 41);
  const auto crack_gate = smooth_step(0.5f, 0.6f, fbm(p, 3, 3, 2, 80));
  const auto crack = line_mask((cells.y - cells.x) * 0.5f, 0.0028f, p.px) * crack_gate;
  height -= crack * 0.9f;
  albedo *= 1.0f - crack * 0.55f;

  const auto stain = std::max(drip(p, 12, 120), drip(p, 20, 121) * 0.6f);
  albedo = glm::mix(albedo, albedo * glm::vec3(0.78f, 0.82f, 0.76f), stain * 0.6f);

  const auto chip = smooth_step(0.45f, 0.55f, stretched_noise(p, 24, 4, 90));
  const auto seam_distance = std::min(tile_distance(p.v, 4.0f), tile_distance(p.u, 2.0f));
  const auto seam = line_mask(seam_distance, 0.0016f, p.px) * (1.0f - chip * 0.8f);
  height -= seam * 0.5f;
  albedo *= 1.0f - seam * 0.25f;

  const auto roughness = std::clamp(0.88f + fine * 0.1f - aggregate * 0.03f, 0.0f, 1.0f);
  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f};
}

static auto rusted_metal(const Pixel& p) -> Texel {
  const auto streaks = stretched_noise(p, 3, 256, 5) - 0.5f;
  const auto paint_tone = 0.33f + streaks * 0.05f + (fbm(p, 6, 6, 3, 8) - 0.5f) * 0.08f + pixel_noise(p, 11) * 0.015f;
  auto albedo = glm::vec3(paint_tone * 0.95f, paint_tone * 1.05f, paint_tone * 0.9f);
  auto roughness = 0.55f;
  auto metallic = 0.1f;
  auto height = 0.7f;

  const auto seam_distance = std::min(tile_distance(p.u, 2.0f), tile_distance(p.v, 2.0f));
  const auto seam = line_mask(seam_distance, 0.003f, p.px);
  const auto bevel = line_mask(std::abs(seam_distance - 0.006f), 0.003f, p.px);
  albedo = glm::mix(albedo, albedo * 1.2f, bevel * (1.0f - seam));
  albedo = glm::mix(albedo, albedo * 0.3f, seam);
  height += bevel * 0.1f - seam * 0.6f;

  const auto plate_u = fract(p.u * 2.0f);
  const auto plate_v = fract(p.v * 2.0f);
  const auto snap = [](f32 t) -> f32 { return t < 0.3f ? 0.09f : (t < 0.7f ? 0.5f : 0.91f); };
  const auto rivet_u = snap(plate_u);
  const auto rivet_v = snap(plate_v);
  const auto is_center = rivet_u == 0.5f && rivet_v == 0.5f;
  auto rivet = 0.0f;
  if (!is_center) {
    const auto distance = glm::length(glm::vec2(plate_u - rivet_u, plate_v - rivet_v)) * 0.5f;
    rivet = line_mask(distance, 0.011f, p.px);
    height += rivet * 0.35f;
    albedo = glm::mix(albedo, albedo * 1.2f, rivet);
  }

  const auto scratch = scratch_mask(p, 0.0012f);
  const auto rust_noise = fbm(p, 4, 4, 5, 200);
  const auto edge_bias = (1.0f - smooth_step(0.0f, 0.03f, seam_distance)) * 0.12f + rivet * 0.1f + scratch * 0.15f;
  const auto rust = smooth_step(0.53f, 0.63f, rust_noise + edge_bias + drip(p, 10, 210) * 0.08f);
  const auto rust_tone = fbm(p, 16, 16, 3, 220);
  const auto rust_color = glm::mix(glm::vec3(0.25f, 0.09f, 0.04f), glm::vec3(0.45f, 0.19f, 0.07f), rust_tone);

  albedo = glm::mix(albedo, rust_color, rust);
  roughness = glm::mix(roughness, 0.88f, rust);
  metallic = glm::mix(metallic, 0.0f, rust);
  height += -rust * (0.32f + rust_tone * 0.12f);

  const auto bare = scratch * (1.0f - rust);
  albedo = glm::mix(albedo, glm::vec3(0.55f, 0.55f, 0.56f), bare);
  roughness = glm::mix(roughness, 0.4f, bare);
  metallic = glm::mix(metallic, 0.95f, bare);
  height -= bare * 0.15f;

  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = metallic, .occlusion = 1.0f - seam * 0.5f};
}

static auto corrugated_paint(const Pixel& p) -> Texel {
  const auto dents = fbm(p, 3, 3, 3, 0) - 0.5f;
  const auto bubbles = fbm(p, 32, 32, 3, 12) - 0.5f;
  auto albedo = glm::vec3(0.92f - dents * 0.06f - bubbles * 0.03f + pixel_noise(p, 11) * 0.015f);
  albedo.z -= 0.015f;
  auto roughness = 0.5f + bubbles * 0.1f;
  auto metallic = 0.0f;
  auto height = 0.7f + dents * 0.5f + bubbles * 0.12f;

  const auto grime = fbm(p, 5, 5, 4, 30);
  albedo *= 0.86f + grime * 0.2f;

  const auto streak = std::max(drip(p, 16, 300), drip(p, 28, 301) * 0.7f);
  const auto rust_spots = smooth_step(0.6f, 0.72f, fbm(p, 8, 8, 4, 310) + streak * 0.25f);
  const auto scratch = scratch_mask(p, 0.0012f);
  const auto rust = std::max(rust_spots, streak * 0.45f);
  const auto rust_color = glm::mix(glm::vec3(0.30f, 0.14f, 0.07f), glm::vec3(0.52f, 0.26f, 0.11f), fbm(p, 20, 20, 3, 320));

  albedo = glm::mix(albedo, rust_color, rust);
  roughness = glm::mix(roughness, 0.9f, rust);
  height -= rust * 0.3f;

  const auto bare = scratch * (1.0f - rust);
  albedo = glm::mix(albedo, glm::vec3(0.55f, 0.55f, 0.56f), bare);
  roughness = glm::mix(roughness, 0.45f, bare);
  metallic = glm::mix(metallic, 0.9f, bare);
  height -= bare * 0.12f;

  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = metallic, .occlusion = 1.0f};
}

static auto military_crate(const Pixel& p) -> Texel {
  const auto plank_coord = p.v * 5.0f;
  const auto plank_index = static_cast<u32>(std::floor(plank_coord));
  const auto plank_local = fract(plank_coord);

  const auto tone = (to_unit(hash_u32(plank_index * 977 + p.seed)) - 0.5f) * 0.12f;
  const auto grain = value_noise(p.u * 3.0f, p.v * 200.0f, 3, 200, p.seed + 31 + plank_index) - 0.5f;
  const auto wide_grain = value_noise(p.u * 2.0f, p.v * 20.0f, 2, 20, p.seed + 41 + plank_index) - 0.5f;
  const auto shade = 1.0f + tone + grain * 0.30f + wide_grain * 0.20f + pixel_noise(p, 11) * 0.04f;

  auto albedo = glm::vec3(0.30f, 0.33f, 0.18f) * shade;
  auto roughness = 0.7f;
  auto height = 0.65f + grain * 0.2f;

  const auto gap_distance = std::min(plank_local, 1.0f - plank_local) / 5.0f;
  const auto gap = line_mask(gap_distance, 0.006f, p.px);

  const auto border_distance = edge_distance(p);
  const auto frame = line_mask(border_distance, 0.055f, p.px);
  const auto frame_edge = line_mask(std::abs(border_distance - 0.055f), 0.004f, p.px);

  // stencil: a block of random bars stands in for the lettering
  const auto text_u = (p.u - 0.18f) / 0.64f;
  const auto text_v = (p.v - 0.36f) / 0.28f;
  auto stencil = 0.0f;
  if (text_u >= 0.0f && text_u < 1.0f && text_v >= 0.0f && text_v < 1.0f) {
    const auto glyph_x = text_u * 16.0f;
    const auto glyph_y = text_v * 3.0f;
    const auto glyph_hash = hash_cell(static_cast<u32>(glyph_x), static_cast<u32>(glyph_y), p.seed + 51);
    const auto inside_u = fract(glyph_x);
    const auto inside_v = fract(glyph_y);
    const auto is_glyph = to_unit(glyph_hash) > 0.4f && inside_u > 0.2f && inside_u < 0.8f && inside_v > 0.18f &&
                          inside_v < 0.82f;
    const auto is_bar = to_unit(hash_u32(glyph_hash + 7)) > 0.5f;
    const auto is_filled = is_glyph && (is_bar || inside_v < 0.4f || inside_u < 0.4f);
    stencil = is_filled ? 1.0f : 0.0f;
  }

  const auto wear = smooth_step(0.5f, 0.62f, fbm(p, 12, 12, 4, 60));
  stencil *= 1.0f - wear * 0.7f;
  albedo = glm::mix(albedo, glm::vec3(0.80f, 0.77f, 0.58f), stencil * 0.85f);

  const auto edge_wear = (1.0f - smooth_step(0.0f, 0.012f, gap_distance)) * smooth_step(0.4f, 0.55f, fbm(p, 24, 24, 3, 62));
  const auto frame_wear = (1.0f - smooth_step(0.0f, 0.02f, std::abs(border_distance - 0.055f))) * wear;
  const auto chipped = std::max(edge_wear, frame_wear * 0.7f);
  albedo = glm::mix(albedo, glm::vec3(0.46f, 0.33f, 0.19f) * (0.8f + grain), chipped);
  roughness = glm::mix(roughness, 0.92f, chipped);
  height -= chipped * 0.25f;

  albedo *= 1.0f - gap * 0.75f;
  albedo *= 1.0f - frame * 0.35f;
  albedo *= 1.0f - frame_edge * 0.35f;
  height -= gap * 0.6f + frame_edge * 0.15f;

  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f - gap * 0.4f};
}

static auto sandbag_cloth(const Pixel& p) -> Texel {
  const auto threads = 48.0f;
  const auto cloth = weave(p, threads);
  const auto tone = thread_tone(p, threads, 400);
  const auto dust = fbm(p, 4, 4, 4, 410);
  const auto dirt = smooth_step(0.5f, 0.7f, fbm(p, 6, 6, 4, 420));

  auto albedo = glm::vec3(0.56f, 0.47f, 0.32f) * (0.85f + cloth * 0.2f + tone * 0.18f);
  albedo = glm::mix(albedo, glm::vec3(0.66f, 0.59f, 0.46f), smooth_step(0.45f, 0.65f, dust) * 0.5f);
  albedo = glm::mix(albedo, albedo * 0.55f, dirt * 0.6f);
  albedo *= 1.0f + pixel_noise(p, 11) * 0.08f;

  const auto fibers = stretched_noise(p, 96, 96, 430) - 0.5f;
  const auto height = 0.2f + cloth * 0.6f + fibers * 0.1f;

  return Texel{.albedo = albedo, .height = height, .roughness = 0.95f, .metallic = 0.0f, .occlusion = 1.0f};
}

static auto polymer(const Pixel& p) -> Texel {
  const auto stipple = dot_field(p, 128, 0.0035f, 0.9f, 5);
  const auto patch = smooth_step(0.58f, 0.7f, fbm(p, 3, 3, 3, 500));
  auto albedo = glm::vec3(0.045f, 0.045f, 0.05f) * (1.0f + pixel_noise(p, 11) * 0.3f);
  albedo = glm::mix(albedo, glm::vec3(0.20f, 0.16f, 0.10f), patch * 0.7f);
  albedo *= 1.0f - stipple * 0.2f;

  const auto height = 0.4f + stipple * 0.5f + (fbm(p, 24, 24, 2, 510) - 0.5f) * 0.15f;
  const auto roughness = 0.55f + stipple * 0.1f + pixel_noise(p, 12) * 0.06f;

  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f};
}

static auto hazard_stripes(const Pixel& p) -> Texel {
  constexpr auto STRIPES = 4.0f;

  const auto s = fract((p.u + p.v) * STRIPES);
  const auto stripe_edge = std::min(std::min(s, std::abs(s - 0.5f)), 1.0f - s);
  const auto aa = p.px * STRIPES * 1.4f;
  const auto yellow_stripe = std::max(smooth_step(0.0f, aa, s) * (1.0f - smooth_step(0.5f - aa, 0.5f, s)), 0.0f);

  auto albedo = glm::mix(glm::vec3(0.06f), glm::vec3(0.90f, 0.70f, 0.05f), yellow_stripe);

  const auto edge_proximity = 1.0f - smooth_step(0.0f, 0.08f, stripe_edge);
  const auto wear_threshold = 0.68f - edge_proximity * 0.10f;
  const auto wear = smooth_step(wear_threshold, wear_threshold + 0.04f, fbm(p, 8, 8, 3, 300));
  albedo = glm::mix(albedo, glm::vec3(0.36f, 0.35f, 0.33f), wear * 0.6f);

  const auto grime = fbm(p, 3, 3, 4, 400);
  albedo *= 0.75f + grime * 0.5f;
  albedo *= 1.0f + pixel_noise(p, 11) * 0.06f;

  const auto height = 0.7f - wear * 0.45f + (grime - 0.5f) * 0.1f + pixel_noise(p, 13) * 0.03f;
  const auto roughness = glm::mix(0.65f, 0.92f, wear);

  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f};
}

static auto gun_metal(const Pixel& p) -> Texel {
  const auto noise = fbm(p, 16, 16, 3, 0) - 0.5f;
  const auto base = 0.07f + noise * 0.04f + pixel_noise(p, 11) * 0.015f;
  auto albedo = glm::vec3(base * 0.88f, base * 0.97f, base * 1.2f);
  auto roughness = 0.55f + noise * 0.1f;
  auto metallic = 0.8f;

  const auto wear = smooth_step(0.66f, 0.74f, fbm(p, 6, 6, 3, 500)) * 0.6f + scratch_mask(p, 0.0008f) * 0.7f;
  albedo = glm::mix(albedo, glm::vec3(0.30f, 0.31f, 0.33f), saturate(wear));
  roughness = glm::mix(roughness, 0.35f, saturate(wear));
  metallic = glm::mix(metallic, 1.0f, saturate(wear));

  const auto height = 0.5f + noise * 0.2f + pixel_noise(p, 12) * 0.08f - wear * 0.1f;
  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = metallic, .occlusion = 1.0f};
}

static auto spawn_marker(const Pixel& p) -> Texel {
  const auto x = p.u - 0.5f;
  const auto y = p.v - 0.5f;
  const auto radius = std::sqrt(x * x + y * y);

  auto value = 0.94f;
  auto paint = 0.0f;

  const auto ring_distance = std::abs(radius - 0.45f);
  const auto ring = line_mask(ring_distance, 0.022f, p.px);
  value = glm::mix(value, 0.22f, ring);
  paint = std::max(paint, ring);

  const auto along = (0.2f - std::abs(x)) - y;
  const auto chevron_distance = std::abs(along - 0.06f) * 0.7071f;
  const auto is_within_arm = std::abs(x) < 0.28f;
  if (is_within_arm) {
    const auto chevron = line_mask(chevron_distance, 0.06f * 0.7071f, p.px);
    value = glm::mix(value, 0.18f, chevron);
    paint = std::max(paint, chevron);
  }

  const auto scuff = smooth_step(0.55f, 0.7f, fbm(p, 8, 8, 3, 700));
  value *= 1.0f - scuff * 0.08f;

  const auto height = 0.45f + paint * 0.25f + (fbm(p, 24, 24, 2, 710) - 0.5f) * 0.08f;
  const auto roughness = glm::mix(0.8f, 0.5f, paint);

  return Texel{.albedo = glm::vec3(value), .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f};
}

static auto voronoi_cell(const Pixel& p, i32 cells, u32 salt) -> VoronoiCell {
  const auto cell_u = p.u * static_cast<f32>(cells);
  const auto cell_v = p.v * static_cast<f32>(cells);
  const auto base_x = static_cast<i32>(std::floor(cell_u));
  const auto base_y = static_cast<i32>(std::floor(cell_v));

  auto result = VoronoiCell{.nearest = 8.0f, .second = 8.0f};
  for (i32 dy = -1; dy <= 1; ++dy) {
    for (i32 dx = -1; dx <= 1; ++dx) {
      const auto grid_x = base_x + dx;
      const auto grid_y = base_y + dy;
      const auto wrapped_x = static_cast<u32>((grid_x % cells + cells) % cells);
      const auto wrapped_y = static_cast<u32>((grid_y % cells + cells) % cells);

      const auto hash = hash_cell(wrapped_x, wrapped_y, p.seed + salt);
      const auto center_u = static_cast<f32>(grid_x) + to_unit(hash_u32(hash + 1));
      const auto center_v = static_cast<f32>(grid_y) + to_unit(hash_u32(hash + 2));
      const auto distance = glm::length(glm::vec2(cell_u - center_u, cell_v - center_v));

      if (distance < result.nearest) {
        result.second = result.nearest;
        result.nearest = distance;
        result.hash = hash;
      } else if (distance < result.second) {
        result.second = distance;
      }
    }
  }

  result.nearest /= static_cast<f32>(cells);
  result.second /= static_cast<f32>(cells);
  return result;
}

// pointy-top hexagons on a triangular lattice, `columns` per row and as many rows so the texture tiles
static auto hex_cell(const Pixel& p, i32 columns, u32 salt) -> HexCell {
  constexpr auto ROW_SPACING = 0.8660254f;

  const auto x = p.u * static_cast<f32>(columns);
  const auto y = p.v * static_cast<f32>(columns);
  const auto base_row = static_cast<i32>(std::floor(y));

  auto nearest = 8.0f;
  auto second = 8.0f;
  auto hash = 0u;
  for (i32 row = base_row - 1; row <= base_row + 1; ++row) {
    const auto offset = (row & 1) != 0 ? 0.5f : 0.0f;
    const auto first = static_cast<i32>(std::floor(x - offset - 0.5f));
    for (i32 column = first; column <= first + 1; ++column) {
      const auto dx = x - (static_cast<f32>(column) + 0.5f + offset);
      const auto dy = (y - (static_cast<f32>(row) + 0.5f)) * ROW_SPACING;
      const auto distance = std::sqrt(dx * dx + dy * dy);

      if (distance < nearest) {
        const auto wrapped_column = static_cast<u32>((column % columns + columns) % columns);
        const auto wrapped_row = static_cast<u32>((row % columns + columns) % columns);
        second = nearest;
        nearest = distance;
        hash = hash_cell(wrapped_column, wrapped_row, p.seed + salt);
      } else if (distance < second) {
        second = distance;
      }
    }
  }

  const auto inv_columns = 1.0f / static_cast<f32>(columns);
  return HexCell{.edge = (second - nearest) * 0.5f * inv_columns, .hash = hash};
}

static auto obsidian_glass(const Pixel& p) -> Texel {
  const auto facet = voronoi_cell(p, 7, 800);
  const auto level = to_unit(hash_u32(facet.hash + 3));
  const auto ripple = std::cos(facet.nearest * 7.0f * 14.0f) * 0.5f + 0.5f;
  const auto fracture_edge = line_mask((facet.second - facet.nearest) * 0.5f, 0.0022f, p.px);

  auto height = 0.5f + (level - 0.5f) * 0.3f + ripple * 0.05f * (1.0f - saturate(facet.nearest * 7.0f)) -
                fracture_edge * 0.12f;
  height += (fbm(p, 16, 16, 2, 805) - 0.5f) * 0.03f;

  const auto base = 0.03f + level * 0.012f + (fbm(p, 4, 4, 3, 801) - 0.5f) * 0.012f;
  auto albedo = glm::vec3(base * 0.95f, base * 0.98f, base * 1.12f);
  auto roughness = 0.11f + level * 0.05f + fracture_edge * 0.08f;

  const auto vein_noise = ridged(fbm(p, 3, 3, 3, 810));
  const auto vein = smooth_step(0.94f, 0.985f, vein_noise) * smooth_step(0.4f, 0.6f, fbm(p, 4, 4, 2, 811));
  albedo = glm::mix(albedo, glm::vec3(0.06f, 0.05f, 0.13f), vein * 0.85f);
  roughness += vein * 0.2f;
  height -= vein * 0.04f;

  const auto low_spot = 1.0f - level;
  const auto dust = smooth_step(0.5f, 0.72f, fbm(p, 5, 5, 4, 820)) * low_spot * 0.55f;
  albedo = glm::mix(albedo, glm::vec3(0.12f, 0.115f, 0.125f), dust);
  roughness = glm::mix(roughness, 0.65f, dust);

  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f};
}

static auto basalt_columns(const Pixel& p) -> Texel {
  const auto cell = hex_cell(p, 4, 840);
  const auto cell_tone = to_unit(hash_u32(cell.hash + 1)) - 0.5f;
  const auto cell_lift = to_unit(hash_u32(cell.hash + 2)) - 0.5f;
  const auto grain = fbm(p, 48, 48, 2, 850) - 0.5f;
  const auto mottle = fbm(p, 6, 6, 3, 851) - 0.5f;

  const auto base = 0.13f + cell_tone * 0.04f + mottle * 0.03f + grain * 0.03f + pixel_noise(p, 11) * 0.01f;
  auto albedo = glm::vec3(base * 0.98f, base, base * 1.04f);

  const auto joint = line_mask(cell.edge, 0.007f, p.px);
  const auto rim = 1.0f - smooth_step(0.0f, 0.03f, cell.edge);
  albedo *= 1.0f - joint * 0.6f - rim * 0.15f;

  const auto height = 0.6f + cell_lift * 0.2f + grain * 0.12f - rim * 0.12f - joint * 0.5f;
  const auto roughness = std::clamp(0.82f + grain * 0.15f + joint * 0.1f, 0.0f, 1.0f);

  return Texel{
    .albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f - joint * 0.6f
  };
}

static auto ash_tile(const Pixel& p) -> Texel {
  const auto slab_x = static_cast<u32>(std::floor(p.u * 2.0f));
  const auto slab_y = static_cast<u32>(std::floor(p.v * 2.0f));
  const auto slab_hash = hash_cell(slab_x, slab_y, p.seed + 900);
  const auto slab_tone = to_unit(hash_u32(slab_hash + 1)) - 0.5f;

  const auto soot = smooth_step(0.5f, 0.75f, fbm(p, 4, 4, 4, 905));
  const auto seam_distance = std::min(tile_distance(p.u, 2.0f), tile_distance(p.v, 2.0f));
  const auto seam_soot = (1.0f - smooth_step(0.0f, 0.03f, seam_distance)) * 0.3f;

  const auto base = 0.62f + slab_tone * 0.05f + (fbm(p, 12, 12, 3, 906) - 0.5f) * 0.05f + pixel_noise(p, 11) * 0.015f;
  auto albedo = glm::vec3(base * 1.03f, base, base * 0.88f);
  albedo = glm::mix(albedo, albedo * glm::vec3(0.55f, 0.53f, 0.52f), saturate(soot * 0.6f + seam_soot));

  const auto roughness = 0.55f + soot * 0.1f + (fbm(p, 24, 24, 2, 907) - 0.5f) * 0.1f;
  auto height = 0.7f + slab_tone * 0.06f + (fbm(p, 20, 20, 2, 908) - 0.5f) * 0.04f;

  const auto local_x = fract(p.u * 2.0f) - 0.5f;
  const auto local_y = fract(p.v * 2.0f) - 0.5f;
  const auto is_arc = (slab_hash & 0x100U) != 0;
  auto inlay_distance = 8.0f;
  if (is_arc) {
    const auto radius = std::sqrt(local_x * local_x + local_y * local_y);
    const auto is_outer_gap = local_x > 0.0f && local_y < 0.0f;
    const auto is_inner_gap = local_x < 0.0f && local_y > 0.0f;
    if (!is_outer_gap) {
      inlay_distance = std::abs(radius - 0.34f) * 0.5f;
    }

    if (!is_inner_gap) {
      inlay_distance = std::min(inlay_distance, std::abs(radius - 0.22f) * 0.5f);
    }
  } else {
    const auto is_swapped = (slab_hash & 0x200U) != 0;
    const auto along = std::abs(is_swapped ? local_y : local_x);
    const auto across = (is_swapped ? local_x : local_y) - 0.12f;
    const auto overshoot = std::max(along - 0.36f, 0.0f);
    inlay_distance = std::sqrt(overshoot * overshoot + across * across) * 0.5f;
  }

  const auto engrave = line_mask(inlay_distance, 0.0022f, p.px);
  albedo = glm::mix(albedo, albedo * glm::vec3(0.62f, 0.52f, 0.42f), engrave * 0.8f);
  height -= engrave * 0.3f;

  const auto seam = line_mask(seam_distance, 0.0025f, p.px);
  albedo = glm::mix(albedo, albedo * 0.3f, seam * 0.85f);
  height -= seam * 0.5f;

  return Texel{
    .albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f - seam * 0.5f
  };
}

static constexpr auto TAU = 2.0f * std::numbers::pi_v<f32>;

struct StripSample {
  f32 coverage = 0.0f;
  f32 across = 0.0f;
  f32 edge = 0.0f;
  u32 hash = 0;
};

static auto segment_distance(glm::vec2 point, glm::vec2 from, glm::vec2 to) -> f32 {
  const auto edge = to - from;
  const auto t = saturate(glm::dot(point - from, edge) / std::max(glm::dot(edge, edge), 1.0e-6f));
  return glm::length(point - (from + edge * t));
}

static auto strip_sample(f32 coordinate, f32 width, u32 seed) -> StripSample {
  const auto cell = std::floor(coordinate * 0.5f);
  const auto local = coordinate - cell * 2.0f;
  const auto cell_index = static_cast<u32>((static_cast<i32>(cell) % 3 + 3) % 3);
  const auto edge = std::min(local, width - local);

  return StripSample{
    .coverage = saturate(edge / 0.04f + 0.5f),
    .across = saturate(local / width),
    .edge = edge,
    .hash = hash_cell(cell_index, 3, seed),
  };
}

static auto strip_runes(const Pixel& p, const StripSample& strip) -> f32 {
  const auto along = (p.u - p.v) * 3.0f;
  const auto cell_index = static_cast<u32>((static_cast<i32>(std::floor(along)) % 3 + 3) % 3);
  const auto cell_hash = hash_u32(strip.hash + cell_index * 977 + 13);
  if (to_unit(cell_hash) > 0.55f) {
    return 0.0f;
  }

  const auto point = glm::vec2(fract(along) * 2.1f, strip.across);
  auto mask = 0.0f;
  for (u32 i = 0; i < 2; ++i) {
    const auto stroke_hash = hash_u32(cell_hash + i * 131 + 1);
    const auto center = glm::vec2(
      0.45f + 1.2f * to_unit(hash_u32(stroke_hash + 1)), 0.3f + 0.4f * to_unit(hash_u32(stroke_hash + 2))
    );
    const auto angle = static_cast<f32>(stroke_hash & 3U) * std::numbers::pi_v<f32> * 0.25f;
    const auto half = glm::vec2(std::cos(angle), std::sin(angle)) * (0.14f + 0.14f * to_unit(hash_u32(stroke_hash + 3)));

    mask = std::max(mask, line_mask(segment_distance(point, center - half, center + half), 0.03f, p.px * 9.0f));
  }

  return mask;
}

static auto void_weave(const Pixel& p) -> Texel {
  const auto base = (p.u + p.v) * 6.0f;
  const auto shear = 0.2f * std::sin(TAU * (p.u - p.v) * 2.0f);
  const auto warp = (fbm(p, 4, 4, 3, 1000) - 0.5f) * 0.4f;
  const auto fray = (fbm(p, 16, 16, 3, 1010) - 0.5f) * 0.4f;
  const auto even = strip_sample(base + shear + warp, 1.05f + fray, p.seed + 1020);
  const auto odd = strip_sample(base - shear + warp - 1.0f, 1.05f + fray, p.seed + 1021);
  const auto is_odd_top = odd.coverage > 0.5f;
  const auto& top = is_odd_top ? odd : even;
  const auto cover = std::max(even.coverage, odd.coverage);

  const auto cloth = weave(p, 96.0f);
  const auto thread = thread_tone(p, 96.0f, 1030);
  const auto edge_noise = fbm(p, 32, 32, 2, 1040);
  const auto frayed = 1.0f - smooth_step(0.0f, 0.14f + 0.14f * edge_noise, top.edge);

  const auto tone = 0.28f + 0.12f * to_unit(hash_u32(top.hash + 1)) + (fbm(p, 6, 6, 3, 1050) - 0.5f) * 0.06f;
  auto albedo = glm::vec3(tone * 1.02f, tone, tone * 0.96f) * (0.82f + cloth * 0.28f + thread * 0.2f);
  albedo *= 1.0f - frayed * 0.6f;

  const auto rune = strip_runes(p, top) * cover;
  albedo = glm::mix(albedo, albedo * 0.4f, rune);
  albedo = glm::mix(glm::vec3(0.02f), albedo, cover);

  const auto height = 0.15f + cover * (0.45f + (is_odd_top ? 0.12f : 0.0f) + cloth * 0.1f) - frayed * 0.1f * cover -
                      rune * 0.08f;
  const auto roughness = std::clamp(0.9f + thread * 0.1f, 0.85f, 0.95f);

  return Texel{
    .albedo = albedo,
    .height = height,
    .roughness = roughness,
    .metallic = 0.0f,
    .occlusion = 1.0f - (1.0f - cover) * 0.7f,
    .emission = glm::vec3(1.0f, 0.08f, 0.05f) * rune,
  };
}

static auto rune_plate(const Pixel& p) -> Texel {
  const auto cell_x = static_cast<u32>(std::floor(p.u * 3.0f));
  const auto cell_y = static_cast<u32>(std::floor(p.v * 3.0f));
  const auto glyph_hash = hash_cell(cell_x, cell_y, p.seed + 1100);
  const auto local = glm::vec2(fract(p.u * 3.0f), fract(p.v * 3.0f));
  const auto stroke_count = 3U + ((glyph_hash >> 24) & 1U);

  auto glyph = 0.0f;
  for (u32 i = 0; i < stroke_count; ++i) {
    const auto stroke_hash = hash_u32(glyph_hash + i * 101 + 1);
    const auto from = stroke_hash % 9U;
    const auto to = (from + 1U + hash_u32(stroke_hash + 7) % 8U) % 9U;
    const auto from_point = glm::vec2(0.2f + 0.3f * static_cast<f32>(from % 3U), 0.2f + 0.3f * static_cast<f32>(from / 3U));
    const auto to_point = glm::vec2(0.2f + 0.3f * static_cast<f32>(to % 3U), 0.2f + 0.3f * static_cast<f32>(to / 3U));

    glyph = std::max(glyph, line_mask(segment_distance(local, from_point, to_point), 0.028f, p.px * 3.0f));
  }

  const auto chisel = fbm(p, 96, 96, 2, 1110) - 0.5f;
  const auto base = std::max(0.015f + 0.015f * fbm(p, 6, 6, 3, 1120) + chisel * 0.006f, 0.01f);
  const auto albedo = glm::vec3(base * 0.95f, base, base * 1.1f);

  const auto seam_distance = std::min(tile_distance(p.u, 3.0f), tile_distance(p.v, 3.0f));
  const auto seam = line_mask(seam_distance, 0.002f, p.px);

  const auto roughness = glm::mix(0.35f + 0.15f * fbm(p, 24, 24, 3, 1130), 0.6f, glyph);
  const auto height = 0.65f + chisel * 0.1f - glyph * 0.45f - seam * 0.3f;
  const auto glow = 0.75f + 0.25f * fbm(p, 8, 8, 2, 1140);

  return Texel{
    .albedo = albedo,
    .height = height,
    .roughness = roughness,
    .metallic = 0.0f,
    .occlusion = 1.0f - seam * 0.4f,
    .emission = glm::vec3(1.0f, 0.08f, 0.05f) * glyph * glow,
  };
}

static auto scallop_edge(f32 u, u32 band) -> f32 {
  const auto shifted = u * 8.0f + ((band & 1U) != 0 ? 0.5f : 0.0f);
  const auto x = fract(shifted) * 2.0f - 1.0f;
  return 1.0f + 0.3f * std::sqrt(saturate(1.0f - x * x));
}

static auto chitin_basalt(const Pixel& p) -> Texel {
  const auto band_pos = p.v * 6.0f;
  const auto band = static_cast<u32>(std::floor(band_pos));
  const auto local_v = fract(band_pos);
  const auto prev_band = (band + 5U) % 6U;

  const auto own_edge = scallop_edge(p.u, band);
  const auto prev_edge = scallop_edge(p.u, prev_band) - 1.0f;
  const auto is_under_prev = local_v < prev_edge;
  const auto owner = is_under_prev ? prev_band : band;
  const auto plate_edge = is_under_prev ? prev_edge - local_v : own_edge - local_v;
  const auto crevice = is_under_prev ? 0.0f : 1.0f - smooth_step(0.0f, 0.1f, local_v - prev_edge);
  const auto ridge = 1.0f - smooth_step(0.0f, 0.18f, plate_edge);

  const auto column = static_cast<u32>(std::floor(p.u * 8.0f + ((owner & 1U) != 0 ? 0.5f : 0.0f))) % 8U;
  const auto tone = to_unit(hash_cell(column, owner, p.seed + 1200));
  const auto pores = dot_field(p, 96, 0.003f, 0.5f, 1210);

  const auto base = 0.04f + 0.04f * tone + ridge * 0.01f;
  auto albedo = glm::vec3(base * 0.97f, base, base * 1.05f);
  albedo = glm::mix(albedo, glm::vec3(0.25f, 0.03f, 0.02f), crevice * 0.9f);
  albedo *= 1.0f - pores * 0.5f;

  auto roughness = glm::mix(0.5f, 0.35f, ridge);
  roughness = glm::mix(roughness, 0.9f, crevice);
  roughness = std::min(roughness + pores * 0.2f, 1.0f);

  const auto height = 0.45f + 0.25f * smooth_step(0.0f, 0.5f, plate_edge) + ridge * 0.1f - crevice * 0.35f -
                      pores * 0.12f;

  return Texel{
    .albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f - crevice * 0.6f
  };
}

static auto dark_bronze(const Pixel& p) -> Texel {
  const auto brushed = stretched_noise(p, 3, 256, 1300) - 0.5f;
  const auto fine = stretched_noise(p, 2, 512, 1301) - 0.5f;
  const auto oxide = smooth_step(0.5f, 0.66f, fbm(p, 4, 4, 4, 1310));
  const auto cells = cell_distances(p, 8, 1320);
  const auto dimple = 1.0f - smooth_step(0.0f, 0.04f, cells.x);
  const auto dimple_rim = line_mask(std::abs(cells.x - 0.04f), 0.004f, p.px);

  auto albedo = glm::vec3(0.32f, 0.2f, 0.09f) * (0.9f + brushed * 0.25f + fine * 0.15f);
  albedo *= 1.0f - dimple * 0.12f;
  albedo = glm::mix(albedo, glm::vec3(0.035f, 0.05f, 0.04f), oxide * 0.75f);

  const auto polished = std::clamp(0.32f + brushed * 0.14f + fine * 0.08f + dimple * 0.03f, 0.25f, 0.4f);
  const auto roughness = glm::mix(polished, 0.7f, oxide);
  const auto height = 0.6f - dimple * 0.25f + dimple_rim * 0.06f + brushed * 0.04f - oxide * 0.05f;

  return Texel{.albedo = albedo, .height = height, .roughness = roughness, .metallic = 1.0f, .occlusion = 1.0f};
}

static auto abyss_chitin(const Pixel& p) -> Texel {
  const auto plate = voronoi_cell(p, 6, 1400);
  const auto level = to_unit(hash_u32(plate.hash + 3));
  const auto seam = line_mask((plate.second - plate.nearest) * 0.5f, 0.0035f, p.px);
  const auto sheen = fbm(p, 6, 6, 3, 1410);

  const auto vein_major = smooth_step(0.95f, 0.985f, ridged(fbm(p, 4, 4, 4, 1420)));
  const auto vein_minor = smooth_step(0.955f, 0.99f, ridged(fbm(p, 9, 9, 3, 1430))) * 0.7f;
  const auto vein = std::max(vein_major, vein_minor);

  auto albedo = glm::vec3(0.035f, 0.02f, 0.06f) * (0.8f + level * 0.5f + (sheen - 0.5f) * 0.4f);
  albedo *= 1.0f - seam * 0.5f;
  albedo = glm::mix(albedo, glm::vec3(0.12f, 0.01f, 0.03f), vein * 0.6f);

  const auto roughness = std::min(0.25f + 0.15f * sheen + seam * 0.15f + vein * 0.1f, 0.5f);
  const auto height = 0.6f + level * 0.08f - seam * 0.2f + vein * 0.12f;

  return Texel{
    .albedo = albedo,
    .height = height,
    .roughness = roughness,
    .metallic = 0.0f,
    .occlusion = 1.0f - seam * 0.3f,
    .emission = glm::vec3(1.0f, 0.06f, 0.1f) * vein,
  };
}

static auto bone(const Pixel& p) -> Texel {
  const auto grain = stretched_noise(p, 96, 4, 1500) - 0.5f;
  const auto fine_grain = stretched_noise(p, 192, 8, 1501) - 0.5f;
  const auto pits = dot_field(p, 48, 0.006f, 0.45f, 1510);
  const auto stain_noise = fbm(p, 5, 5, 4, 1520);
  const auto stain = 1.0f - smooth_step(0.35f, 0.6f, stain_noise);

  auto albedo = glm::vec3(0.78f, 0.74f, 0.64f) * (0.92f + grain * 0.18f + fine_grain * 0.1f + pixel_noise(p, 11) * 0.03f);
  albedo = glm::mix(albedo, glm::vec3(0.45f, 0.33f, 0.16f), stain * 0.6f);
  albedo = glm::mix(albedo, glm::vec3(0.28f, 0.2f, 0.1f), pits * 0.7f);

  const auto roughness = std::clamp(0.55f + stain_noise * 0.2f + pits * 0.1f, 0.55f, 0.75f);
  const auto height = 0.6f - pits * 0.4f + grain * 0.1f - stain * 0.04f;

  return Texel{
    .albedo = albedo, .height = height, .roughness = roughness, .metallic = 0.0f, .occlusion = 1.0f - pits * 0.5f
  };
}

static auto shade_pixel(SurfacePattern pattern, const Pixel& p) -> Texel {
  switch (pattern) {
    case SurfacePattern::TacticalFloor    : return tactical_floor(p);
    case SurfacePattern::WeatheredConcrete: return weathered_concrete(p);
    case SurfacePattern::RustedMetal      : return rusted_metal(p);
    case SurfacePattern::CorrugatedPaint  : return corrugated_paint(p);
    case SurfacePattern::MilitaryCrate    : return military_crate(p);
    case SurfacePattern::SandbagCloth     : return sandbag_cloth(p);
    case SurfacePattern::Polymer          : return polymer(p);
    case SurfacePattern::GunMetal         : return gun_metal(p);
    case SurfacePattern::HazardStripes    : return hazard_stripes(p);
    case SurfacePattern::ObsidianGlass    : return obsidian_glass(p);
    case SurfacePattern::BasaltColumns    : return basalt_columns(p);
    case SurfacePattern::AshTile          : return ash_tile(p);
    case SurfacePattern::VoidWeave        : return void_weave(p);
    case SurfacePattern::RunePlate        : return rune_plate(p);
    case SurfacePattern::ChitinBasalt     : return chitin_basalt(p);
    case SurfacePattern::DarkBronze       : return dark_bronze(p);
    case SurfacePattern::AbyssChitin      : return abyss_chitin(p);
    case SurfacePattern::Bone             : return bone(p);
    case SurfacePattern::SpawnMarker      : return spawn_marker(p);
  }

  return Texel{};
}

static auto pattern_params(SurfacePattern pattern) -> PatternParams {
  switch (pattern) {
    case SurfacePattern::TacticalFloor    : return {.normal_strength = 5.0f, .ao_gain = 6.0f};
    case SurfacePattern::WeatheredConcrete: return {.normal_strength = 9.0f, .ao_gain = 7.0f};
    case SurfacePattern::RustedMetal      : return {.normal_strength = 8.0f, .ao_gain = 5.0f};
    case SurfacePattern::CorrugatedPaint  : return {.normal_strength = 5.0f, .ao_gain = 3.0f};
    case SurfacePattern::MilitaryCrate    : return {.normal_strength = 6.0f, .ao_gain = 4.0f};
    case SurfacePattern::SandbagCloth     : return {.normal_strength = 12.0f, .ao_gain = 8.0f};
    case SurfacePattern::Polymer          : return {.normal_strength = 7.0f, .ao_gain = 3.0f};
    case SurfacePattern::GunMetal         : return {.normal_strength = 3.0f, .ao_gain = 2.0f};
    case SurfacePattern::HazardStripes    : return {.normal_strength = 6.0f, .ao_gain = 3.0f};
    case SurfacePattern::ObsidianGlass    : return {.normal_strength = 4.0f, .ao_gain = 2.0f};
    case SurfacePattern::BasaltColumns    : return {.normal_strength = 6.0f, .ao_gain = 5.0f};
    case SurfacePattern::AshTile          : return {.normal_strength = 5.0f, .ao_gain = 4.0f};
    case SurfacePattern::VoidWeave        : return {.normal_strength = 10.0f, .ao_gain = 6.0f};
    case SurfacePattern::RunePlate        : return {.normal_strength = 5.0f, .ao_gain = 3.0f};
    case SurfacePattern::ChitinBasalt     : return {.normal_strength = 7.0f, .ao_gain = 5.0f};
    case SurfacePattern::DarkBronze       : return {.normal_strength = 4.0f, .ao_gain = 3.0f};
    case SurfacePattern::AbyssChitin      : return {.normal_strength = 5.0f, .ao_gain = 3.0f};
    case SurfacePattern::Bone             : return {.normal_strength = 5.0f, .ao_gain = 4.0f};
    case SurfacePattern::SpawnMarker      : return {.normal_strength = 4.0f, .ao_gain = 2.0f};
  }

  return {};
}

static auto pattern_name(SurfacePattern pattern) -> const char* {
  switch (pattern) {
    case SurfacePattern::TacticalFloor    : return "tactical_floor";
    case SurfacePattern::WeatheredConcrete: return "weathered_concrete";
    case SurfacePattern::RustedMetal      : return "rusted_metal";
    case SurfacePattern::CorrugatedPaint  : return "corrugated_paint";
    case SurfacePattern::MilitaryCrate    : return "military_crate";
    case SurfacePattern::SandbagCloth     : return "sandbag_cloth";
    case SurfacePattern::Polymer          : return "polymer";
    case SurfacePattern::GunMetal         : return "gun_metal";
    case SurfacePattern::HazardStripes    : return "hazard_stripes";
    case SurfacePattern::ObsidianGlass    : return "obsidian_glass";
    case SurfacePattern::BasaltColumns    : return "basalt_columns";
    case SurfacePattern::AshTile          : return "ash_tile";
    case SurfacePattern::VoidWeave        : return "void_weave";
    case SurfacePattern::RunePlate        : return "rune_plate";
    case SurfacePattern::ChitinBasalt     : return "chitin_basalt";
    case SurfacePattern::DarkBronze       : return "dark_bronze";
    case SurfacePattern::AbyssChitin      : return "abyss_chitin";
    case SurfacePattern::Bone             : return "bone";
    case SurfacePattern::SpawnMarker      : return "spawn_marker";
  }

  return "surface";
}

static auto has_emission(SurfacePattern pattern) -> bool {
  return pattern == SurfacePattern::VoidWeave || pattern == SurfacePattern::RunePlate ||
         pattern == SurfacePattern::AbyssChitin;
}

static auto srgb_to_linear(f32 value) -> f32 {
  return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

static auto linear_to_srgb(f32 value) -> f32 {
  return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
}

static auto to_byte(f32 value) -> u8 {
  return static_cast<u8>(std::lround(saturate(value) * 255.0f));
}

static auto encode_normal(glm::vec3 normal) -> glm::vec3 {
  return normal * 0.5f + glm::vec3(0.5f);
}

static auto downsample(const TextureMipData& source, MapKind kind, std::span<const f32> decode) -> TextureMipData {
  auto mip = TextureMipData{
    .width = std::max(source.width / 2, 1u),
    .height = std::max(source.height / 2, 1u),
  };
  mip.pixels.resize(static_cast<usize>(mip.width) * mip.height * 4);

  for (u32 y = 0; y < mip.height; ++y) {
    for (u32 x = 0; x < mip.width; ++x) {
      const auto x0 = std::min(x * 2, source.width - 1);
      const auto x1 = std::min(x * 2 + 1, source.width - 1);
      const auto y0 = std::min(y * 2, source.height - 1);
      const auto y1 = std::min(y * 2 + 1, source.height - 1);
      const auto offsets = std::array<usize, 4>{
        (static_cast<usize>(y0) * source.width + x0) * 4,
        (static_cast<usize>(y0) * source.width + x1) * 4,
        (static_cast<usize>(y1) * source.width + x0) * 4,
        (static_cast<usize>(y1) * source.width + x1) * 4,
      };

      auto* destination = &mip.pixels[(static_cast<usize>(y) * mip.width + x) * 4];

      if (kind == MapKind::Normal) {
        auto sum = glm::vec3(0.0f);
        for (const auto offset : offsets) {
          sum += glm::vec3(
            static_cast<f32>(source.pixels[offset]),
            static_cast<f32>(source.pixels[offset + 1]),
            static_cast<f32>(source.pixels[offset + 2])
          ) * (2.0f / 255.0f) - glm::vec3(1.0f);
        }

        const auto length = glm::length(sum);
        const auto normal = length > 1.0e-4f ? sum / length : glm::vec3(0.0f, 0.0f, 1.0f);
        const auto encoded = encode_normal(normal);
        destination[0] = to_byte(encoded.x);
        destination[1] = to_byte(encoded.y);
        destination[2] = to_byte(encoded.z);
        destination[3] = 255;
        continue;
      }

      for (usize channel = 0; channel < 3; ++channel) {
        auto sum = 0.0f;
        for (const auto offset : offsets) {
          const auto byte = source.pixels[offset + channel];
          sum += kind == MapKind::Color ? decode[byte] : static_cast<f32>(byte) / 255.0f;
        }

        const auto average = sum * 0.25f;
        destination[channel] = to_byte(kind == MapKind::Color ? linear_to_srgb(average) : average);
      }

      auto alpha = 0.0f;
      for (const auto offset : offsets) {
        alpha += static_cast<f32>(source.pixels[offset + 3]);
      }

      destination[3] = static_cast<u8>(std::lround(alpha * 0.25f));
    }
  }

  return mip;
}

static auto make_texture(std::string name, VkFormat format, MapKind kind, TextureMipData base) -> TextureData {
  auto decode = std::array<f32, 256>{};
  for (usize i = 0; i < decode.size(); ++i) {
    decode[i] = srgb_to_linear(static_cast<f32>(i) / 255.0f);
  }

  auto data = TextureData{
    .name = std::move(name),
    .vk_format = static_cast<u32>(format),
    .width = base.width,
    .height = base.height,
    .layer_count = 1,
  };

  data.mips.reserve(16);
  data.mips.emplace_back(std::move(base));
  while (data.mips.back().width > 1 || data.mips.back().height > 1) {
    data.mips.emplace_back(downsample(data.mips.back(), kind, decode));
  }

  return data;
}

auto generate_surface(SurfacePattern pattern, u32 size, u32 seed) -> SurfaceTextures {
  size = std::max(size, 8u);

  const auto count = static_cast<usize>(size) * size;
  const auto scratches = make_scratches(seed);
  const auto inv_size = 1.0f / static_cast<f32>(size);

  auto texels = std::vector<Texel>(count);
  auto p = Pixel{.px = inv_size, .seed = seed, .scratches = scratches};
  for (u32 y = 0; y < size; ++y) {
    for (u32 x = 0; x < size; ++x) {
      p.x = x;
      p.y = y;
      p.u = (static_cast<f32>(x) + 0.5f) * inv_size;
      p.v = (static_cast<f32>(y) + 0.5f) * inv_size;
      texels[static_cast<usize>(y) * size + x] = shade_pixel(pattern, p);
    }
  }

  const auto wrap = [size](i32 value) -> u32 {
    const auto n = static_cast<i32>(size);
    return static_cast<u32>((value % n + n) % n);
  };
  const auto height_at = [&](i32 x, i32 y) -> f32 {
    return texels[static_cast<usize>(wrap(y)) * size + wrap(x)].height;
  };

  const auto params = pattern_params(pattern);
  const auto slope_scale = params.normal_strength * static_cast<f32>(size) / 512.0f / 8.0f;
  const auto cavity_radius = std::max(2, static_cast<i32>(size) / 128);

  auto albedo = TextureMipData{.width = size, .height = size};
  auto normal = TextureMipData{.width = size, .height = size};
  auto orm = TextureMipData{.width = size, .height = size};
  albedo.pixels.resize(count * 4);
  normal.pixels.resize(count * 4);
  orm.pixels.resize(count * 4);

  const auto has_emissive = has_emission(pattern);
  auto emissive = TextureMipData{.width = size, .height = size};
  if (has_emissive) {
    emissive.pixels.resize(count * 4);
  }

  for (u32 uy = 0; uy < size; ++uy) {
    for (u32 ux = 0; ux < size; ++ux) {
      const auto x = static_cast<i32>(ux);
      const auto y = static_cast<i32>(uy);
      const auto index = (static_cast<usize>(uy) * size + ux) * 4;
      const auto& texel = texels[static_cast<usize>(uy) * size + ux];

      const auto gradient_x = (height_at(x + 1, y - 1) + 2.0f * height_at(x + 1, y) + height_at(x + 1, y + 1)) -
                              (height_at(x - 1, y - 1) + 2.0f * height_at(x - 1, y) + height_at(x - 1, y + 1));
      const auto gradient_y = (height_at(x - 1, y + 1) + 2.0f * height_at(x, y + 1) + height_at(x + 1, y + 1)) -
                              (height_at(x - 1, y - 1) + 2.0f * height_at(x, y - 1) + height_at(x + 1, y - 1));
      const auto surface_normal = glm::normalize(glm::vec3(-gradient_x * slope_scale, gradient_y * slope_scale, 1.0f));
      const auto encoded = encode_normal(surface_normal);

      const auto r = cavity_radius;
      const auto neighbours = height_at(x + r, y) + height_at(x - r, y) + height_at(x, y + r) + height_at(x, y - r) +
                              height_at(x + r, y + r) + height_at(x - r, y - r) + height_at(x + r, y - r) +
                              height_at(x - r, y + r);
      const auto cavity = neighbours * 0.125f - texel.height;
      const auto occlusion = texel.occlusion * (1.0f - saturate(cavity * params.ao_gain));

      albedo.pixels[index + 0] = to_byte(texel.albedo.x);
      albedo.pixels[index + 1] = to_byte(texel.albedo.y);
      albedo.pixels[index + 2] = to_byte(texel.albedo.z);
      albedo.pixels[index + 3] = 255;

      normal.pixels[index + 0] = to_byte(encoded.x);
      normal.pixels[index + 1] = to_byte(encoded.y);
      normal.pixels[index + 2] = to_byte(encoded.z);
      normal.pixels[index + 3] = 255;

      orm.pixels[index + 0] = to_byte(occlusion);
      orm.pixels[index + 1] = to_byte(texel.roughness);
      orm.pixels[index + 2] = to_byte(texel.metallic);
      orm.pixels[index + 3] = 255;

      if (has_emissive) {
        emissive.pixels[index + 0] = to_byte(texel.emission.x);
        emissive.pixels[index + 1] = to_byte(texel.emission.y);
        emissive.pixels[index + 2] = to_byte(texel.emission.z);
        emissive.pixels[index + 3] = 255;
      }
    }
  }

  const auto name = std::string(pattern_name(pattern));
  return SurfaceTextures{
    .albedo = make_texture(name + "_albedo", VK_FORMAT_R8G8B8A8_SRGB, MapKind::Color, std::move(albedo)),
    .normal = make_texture(name + "_normal", VK_FORMAT_R8G8B8A8_UNORM, MapKind::Normal, std::move(normal)),
    .orm = make_texture(name + "_orm", VK_FORMAT_R8G8B8A8_UNORM, MapKind::Data, std::move(orm)),
    .emissive = has_emissive
                  ? make_texture(name + "_emissive", VK_FORMAT_R8G8B8A8_SRGB, MapKind::Color, std::move(emissive))
                  : TextureData{},
    .has_emissive = has_emissive,
  };
}

static constexpr auto DEGREES = std::numbers::pi_v<f32> / 180.0f;
static constexpr auto SKY_STAR_ELEVATION = 13.0f * DEGREES;
static constexpr auto SKY_STAR_RADIUS = 11.0f;
static constexpr auto SKY_BODY_RADIUS = 6.0f;
static constexpr auto SKY_BODY_OFFSET = 4.25f * DEGREES;

static auto direction_from(f32 azimuth, f32 elevation) -> glm::vec3 {
  return glm::vec3(
    std::cos(elevation) * std::cos(azimuth), std::sin(elevation), std::cos(elevation) * std::sin(azimuth)
  );
}

static auto angle_between(glm::vec3 a, glm::vec3 b) -> f32 {
  return std::acos(std::clamp(glm::dot(a, b), -1.0f, 1.0f));
}

static auto wrap_angle(f32 angle) -> f32 {
  return angle - TAU * std::floor((angle + std::numbers::pi_v<f32>) / TAU);
}

static auto sky_gradient(f32 elevation_deg) -> glm::vec3 {
  const auto below = glm::vec3(0.01f, 0.004f, 0.006f);
  const auto horizon = glm::vec3(0.55f, 0.13f, 0.04f);
  const auto crimson = glm::vec3(0.17f, 0.02f, 0.028f);
  const auto zenith = glm::vec3(0.028f, 0.007f, 0.022f);

  if (elevation_deg < 0.0f) {
    return glm::mix(horizon, below, smooth_step(0.0f, 8.0f, -elevation_deg));
  }

  if (elevation_deg < 20.0f) {
    return glm::mix(horizon, crimson, std::pow(smooth_step(0.0f, 20.0f, elevation_deg), 0.6f));
  }

  return glm::mix(crimson, zenith, smooth_step(20.0f, 85.0f, elevation_deg));
}

static auto sky_stars(const Pixel& p, f32 elevation) -> f32 {
  const auto cell_x = p.u * 256.0f;
  const auto cell_y = p.v * 128.0f;
  const auto hash = hash_cell(static_cast<u32>(std::floor(cell_x)), static_cast<u32>(std::floor(cell_y)), p.seed + 3200);
  if (to_unit(hash) > 0.03f * std::cos(elevation)) {
    return 0.0f;
  }

  const auto center = glm::vec2(0.25f + 0.5f * to_unit(hash_u32(hash + 1)), 0.25f + 0.5f * to_unit(hash_u32(hash + 2)));
  const auto offset = (glm::vec2(fract(cell_x), fract(cell_y)) - center) * 8.0f;
  const auto brightness = 0.3f + 0.6f * to_unit(hash_u32(hash + 3));

  return brightness * saturate(1.3f - glm::length(offset));
}

static auto cloud_density(const Pixel& p) -> f32 {
  const auto elevation_deg = (0.5f - p.v) * 180.0f;
  const auto band = smooth_step(1.0f, 5.0f, elevation_deg) * (1.0f - smooth_step(26.0f, 38.0f, elevation_deg));
  if (band <= 0.0f) {
    return 0.0f;
  }

  const auto ridge = ridged(fbm(p, 10, 20, 5, 3000));
  const auto breakup = fbm(p, 4, 8, 3, 3010);
  return smooth_step(0.9f, 1.0f, ridge * 0.7f + breakup * 0.5f) * band;
}

static auto shade_sky(const Pixel& p, glm::vec3 star_dir, glm::vec3 body_dir) -> glm::vec3 {
  const auto azimuth = p.u * TAU;
  const auto elevation = (0.5f - p.v) * std::numbers::pi_v<f32>;
  const auto elevation_deg = elevation / DEGREES;
  const auto dir = direction_from(azimuth, elevation);

  auto color = sky_gradient(elevation_deg);

  const auto star_angle = angle_between(dir, star_dir) / DEGREES;
  const auto body_angle = angle_between(dir, body_dir) / DEGREES;
  const auto body = 1.0f - smooth_step(SKY_BODY_RADIUS - 0.12f, SKY_BODY_RADIUS + 0.12f, body_angle);

  const auto nebula_mask = smooth_step(26.0f, 42.0f, elevation_deg) * (1.0f - smooth_step(70.0f, 86.0f, elevation_deg));
  if (nebula_mask > 0.0f) {
    const auto violet = smooth_step(0.4f, 0.75f, fbm(p, 6, 3, 5, 3100));
    const auto crimson = smooth_step(0.45f, 0.8f, fbm(p, 9, 4, 4, 3110));
    color += (glm::vec3(0.18f, 0.05f, 0.3f) * violet * 0.7f + glm::vec3(0.3f, 0.03f, 0.08f) * crimson * 0.6f) * 0.4f *
             nebula_mask;
  }

  const auto luminance = glm::dot(color, glm::vec3(0.3f, 0.5f, 0.2f));
  const auto star_visibility = smooth_step(8.0f, 40.0f, star_angle) * smooth_step(0.0f, 6.0f, elevation_deg) *
                               (1.0f - saturate(luminance * 3.0f));
  color += glm::vec3(0.85f, 0.9f, 1.0f) * sky_stars(p, elevation) * star_visibility;

  const auto corona = std::pow(saturate(1.0f - star_angle / 35.0f), 2.5f);
  const auto halo = std::exp(-std::max(star_angle - SKY_STAR_RADIUS, 0.0f) / 3.5f);
  color += glm::vec3(0.9f, 0.3f, 0.07f) * corona * 0.45f + glm::vec3(1.0f, 0.35f, 0.08f) * halo * 0.35f;

  const auto radius = star_angle / SKY_STAR_RADIUS;
  const auto disc = 1.0f - smooth_step(0.97f, 1.0f, radius);
  if (disc > 0.0f) {
    const auto mu = std::sqrt(saturate(1.0f - radius * radius));
    const auto granule = fbm(p, 192, 96, 3, 2000) - 0.5f;
    const auto cells = fbm(p, 48, 24, 3, 2010) - 0.5f;
    auto surface = glm::mix(glm::vec3(0.8f, 0.1f, 0.03f), glm::vec3(1.0f, 0.72f, 0.38f), std::pow(mu, 0.7f));
    surface *= std::max(0.85f + granule * 0.8f + cells * 0.5f, 0.4f);
    color = glm::mix(color, surface, disc);
  }

  color = glm::mix(color, glm::vec3(0.0f), body);

  const auto rim_offset = std::max(body_angle - SKY_BODY_RADIUS, 0.0f) / 0.4f;
  const auto rim = std::exp(-rim_offset * rim_offset) * (1.0f - body) * disc;
  color += glm::vec3(1.0f, 0.6f, 0.22f) * rim * 0.9f;

  const auto cloud = cloud_density(p);
  if (cloud > 0.0f) {
    const auto to_star = glm::vec2(
      wrap_angle(SKY_STAR_AZIMUTH - azimuth) * std::max(std::cos(elevation), 0.2f), SKY_STAR_ELEVATION - elevation
    );
    const auto to_star_length = glm::length(to_star);
    const auto step = to_star_length > 1.0e-5f ? to_star / to_star_length : glm::vec2(0.0f);
    constexpr auto SHIFT = 1.6f * DEGREES;

    auto shifted = p;
    shifted.u = fract(p.u + step.x * SHIFT / std::max(std::cos(elevation), 0.2f) / TAU);
    shifted.v = std::clamp(p.v - step.y * SHIFT / std::numbers::pi_v<f32>, 0.0f, 1.0f);
    const auto cloud_toward = cloud_density(shifted);

    const auto lit = cloud * (1.0f - cloud_toward);
    const auto deep = cloud * cloud_toward;
    const auto proximity = saturate(1.0f - star_angle / 80.0f);

    color *= 1.0f - 0.9f * cloud;
    color += glm::vec3(0.95f, 0.22f, 0.05f) * lit * proximity * 0.8f;
    color += glm::vec3(0.05f, 0.015f, 0.09f) * deep * (1.0f - proximity * 0.5f) * 0.35f;
  }

  return color;
}

auto generate_sky_texture(u32 width, u32 height, u32 seed) -> TextureData {
  width = std::max(width, 8u);
  height = std::max(height, 8u);

  const auto star_dir = direction_from(SKY_STAR_AZIMUTH, SKY_STAR_ELEVATION);
  const auto body_azimuth = SKY_STAR_AZIMUTH - SKY_BODY_OFFSET / std::cos(SKY_STAR_ELEVATION);
  const auto body_dir = direction_from(body_azimuth, SKY_STAR_ELEVATION + SKY_BODY_OFFSET);

  auto base = TextureMipData{.width = width, .height = height};
  base.pixels.resize(static_cast<usize>(width) * height * 4);

  auto p = Pixel{.px = 1.0f / static_cast<f32>(width), .seed = seed};
  for (u32 y = 0; y < height; ++y) {
    for (u32 x = 0; x < width; ++x) {
      p.x = x;
      p.y = y;
      p.u = (static_cast<f32>(x) + 0.5f) / static_cast<f32>(width);
      p.v = (static_cast<f32>(y) + 0.5f) / static_cast<f32>(height);

      const auto color = shade_sky(p, star_dir, body_dir);
      const auto index = (static_cast<usize>(y) * width + x) * 4;
      for (u32 channel = 0; channel < 3; ++channel) {
        const auto encoded = linear_to_srgb(std::max(color[static_cast<glm::length_t>(channel)], 0.0f));
        base.pixels[index + channel] = to_byte(encoded + pixel_noise(p, 90 + channel) / 255.0f);
      }

      base.pixels[index + 3] = 255;
    }
  }

  return make_texture("sky_panorama", VK_FORMAT_R8G8B8A8_SRGB, MapKind::Color, std::move(base));
}
} // namespace ox::shooter
