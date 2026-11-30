// clang-format off
#include <Jolt/Jolt.h>
#include <Jolt/Core/Array.h>
#include <Jolt/Geometry/Triangle.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
// clang-format on

#include <algorithm>
#include <fmt/format.h>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/vec3.hpp>

#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Character.hpp"
#include "Shooter/Combat.hpp"
#include "Shooter/HellMap.hpp"
#include "Shooter/MapEntities.hpp"
#include "Utils/Log.hpp"

namespace ox::shooter {
constexpr auto MAX_LIGHTS = 256_sz;
constexpr auto ITEM_SNAP_UP = 1.0f;
constexpr auto ITEM_SNAP_DISTANCE = 8.0f;
constexpr auto FOG_LIGHT_COUNT = 3;
constexpr auto FOG_LIGHT_INTENSITY = 5.0f;
constexpr auto FOG_LIGHT_MIN_RADIUS = 4.0f;
constexpr auto FOG_LIGHT_MAX_RADIUS = 14.0f;
constexpr auto FOG_LIGHT_INSET = 0.3f;
constexpr auto MIN_HULL_POINTS = 4_sz;
constexpr auto HULLS_PER_BODY = 512_sz;

static auto add_static_body(Scene& scene, const JPH::Shape* shape, flecs::entity owner) -> bool {
  auto* physics = scene.get_physics_system();
  if (physics == nullptr) {
    return false;
  }

  auto& bodies = physics->GetBodyInterface();
  auto settings = JPH::BodyCreationSettings(
    shape,
    JPH::Vec3::sZero(),
    JPH::Quat::sIdentity(),
    JPH::EMotionType::Static,
    PhysicsLayers::NON_MOVING
  );
  auto* body = bodies.CreateBody(settings);
  if (body == nullptr) {
    return false;
  }

  // raycasts turn the user data back into this entity
  body->SetUserData(static_cast<u64>(owner.id()));
  bodies.AddBody(body->GetID(), JPH::EActivation::DontActivate);
  return true;
}

auto hell_map_file(std::string_view base_dir) -> std::filesystem::path {
  return std::filesystem::path(base_dir) / "Assets" / "Maps" / "13hell.bsp";
}

auto cook_hell_models(AssetLibrary& assets, const ImportedMap& map) -> std::vector<UUID> {
  ZoneScoped;

  auto models = std::vector<UUID>();
  models.reserve(map.meshes.size());
  for (const auto& mesh : map.meshes) {
    models.push_back(assets.custom_model(mesh.request));
  }

  return models;
}

auto spawn_hell_meshes(Scene& scene, AssetLibrary& assets, const ImportedMap& map, std::span<const UUID> models)
  -> void {
  ZoneScoped;

  for (usize i = 0; i < map.meshes.size() && i < models.size(); i++) {
    const auto& mesh = map.meshes[i];
    const auto is_emissive = mesh.material == MaterialKind::HellLava || mesh.material == MaterialKind::HellLamp;
    const auto name = fmt::format("hell_chunk_{}", i);
    const auto entity = assets.spawn_mesh(
      scene,
      MeshSpawnInfo{
        .name = name,
        .model_uuid = models[i],
        .material = mesh.material,
        .half_extents = (mesh.bounds_max - mesh.bounds_min) * 0.5f,
        .cast_shadows = !is_emissive,
      }
    );
    if (!entity.is_valid()) {
      continue;
    }

    // the vertices are in world space under an identity transform, so the box is not centred on the entity
    if (auto* component = entity.try_get_mut<MeshComponent>()) {
      component->baked_aabb = AABB(mesh.bounds_min, mesh.bounds_max);
      component->world_aabb = component->baked_aabb;
    }
  }
}

auto add_hell_collision(Scene& scene, const ImportedMap& map) -> bool {
  ZoneScoped;

  const auto owner = scene.create_entity("map_collision", true);

  // one compound of every brush runs out of sub shape id bits, so the hulls go into batches of their own bodies
  auto compound = JPH::StaticCompoundShapeSettings();
  auto compound_shapes = usize{0};
  auto body_count = usize{0};
  auto is_body_failed = false;
  const auto flush_compound = [&]() -> void {
    if (compound_shapes == 0) {
      return;
    }

    const auto result = compound.Create();
    if (result.HasError()) {
      OX_LOG_ERROR("Hell's Gate collision compound failed: {}", result.GetError().c_str());
      is_body_failed = true;
    } else if (add_static_body(scene, result.Get(), owner)) {
      body_count += 1;
    }

    compound = JPH::StaticCompoundShapeSettings();
    compound_shapes = 0;
  };

  auto hull_count = usize{0};
  auto rejected_count = usize{0};
  for (const auto& hull : map.hulls) {
    if (hull.points.size() < MIN_HULL_POINTS) {
      rejected_count += 1;
      continue;
    }

    auto points = JPH::Array<JPH::Vec3>();
    points.reserve(hull.points.size());
    for (const auto& point : hull.points) {
      points.push_back(JPH::Vec3(point.x, point.y, point.z));
    }

    const auto settings = JPH::ConvexHullShapeSettings(points.data(), static_cast<int>(points.size()), 0.0f);
    const auto result = settings.Create();
    if (result.HasError()) {
      rejected_count += 1;
      continue;
    }

    compound.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), result.Get());
    compound_shapes += 1;
    hull_count += 1;
    if (compound_shapes >= HULLS_PER_BODY) {
      flush_compound();
    }
  }

  flush_compound();

  auto triangles = JPH::TriangleList();
  triangles.reserve(map.patch_collision.size() / 3);
  for (usize i = 0; i + 2 < map.patch_collision.size(); i += 3) {
    const auto& a = map.patch_collision[i];
    const auto& b = map.patch_collision[i + 1];
    const auto& c = map.patch_collision[i + 2];
    triangles.push_back(JPH::Triangle(JPH::Float3(a.x, a.y, a.z), JPH::Float3(b.x, b.y, b.z), JPH::Float3(c.x, c.y, c.z)));
  }

  auto has_mesh = false;
  if (!triangles.empty()) {
    const auto mesh_settings = JPH::MeshShapeSettings(triangles);
    const auto mesh_result = mesh_settings.Create();
    if (mesh_result.HasError()) {
      OX_LOG_WARN("Hell's Gate patch collision was rejected: {}", mesh_result.GetError().c_str());
    } else if (add_static_body(scene, mesh_result.Get(), owner)) {
      body_count += 1;
      has_mesh = true;
    }
  }

  OX_LOG_INFO(
    "Hell's Gate collision: {} of {} hulls accepted ({} rejected), {} patch triangles{}, {} bodies",
    hull_count,
    map.hulls.size(),
    rejected_count,
    triangles.size(),
    has_mesh ? "" : " (no mesh shape)",
    body_count
  );

  return body_count > 0 && !is_body_failed;
}

auto make_hell_arena(const ImportedMap& map) -> Arena {
  auto arena = Arena{};
  arena.player_spawns = map.spawns;
  if (arena.player_spawns.empty()) {
    const auto center = (map.bounds_min + map.bounds_max) * 0.5f;
    arena.player_spawns.push_back(SpawnPoint{.position = glm::vec3(center.x, map.bounds_max.y, center.z)});
  }

  arena.bot_spawns = arena.player_spawns;
  arena.nav_points = map.nav_points;
  return arena;
}

static auto spawn_light(Scene& scene, glm::vec3 position, glm::vec3 color, f32 intensity, f32 radius) -> void {
  const auto entity = scene.create_entity("hell_light", true);
  entity.set<TransformComponent>({.position = position});
  entity.set<LightComponent>(
    {.type = LightComponent::LightType::Point,
     .color = color,
     .intensity = intensity,
     .radius = radius,
     .cast_shadows = false}
  );
}

auto spawn_hell_entities(Scene& scene, AssetLibrary& assets, const ImportedMap& map, Arena& arena) -> void {
  ZoneScoped;

  for (auto info : map.items) {
    const auto hit = raycast_static(
      scene,
      info.position + glm::vec3(0.0f, ITEM_SNAP_UP, 0.0f),
      glm::vec3(0.0f, -1.0f, 0.0f),
      ITEM_SNAP_DISTANCE
    );
    if (hit.has_value()) {
      info.position.y = hit->point.y;
    }

    arena.pieces.push_back(spawn_item_spawner(scene, assets, info));
  }

  for (const auto& info : map.jump_pads) {
    arena.pieces.push_back(spawn_jump_pad(scene, assets, info));

    const auto from = static_cast<u32>(arena.nav_points.size());
    arena.nav_points.push_back(info.position);
    arena.nav_points.push_back(info.destination);
    arena.jump_links.push_back({from, from + 1});
  }

  const auto light_count = std::min(map.lights.size(), MAX_LIGHTS);
  for (usize i = 0; i < light_count; i++) {
    const auto& light = map.lights[i];
    spawn_light(scene, light.position, light.color, light.intensity, light.radius);
  }

  if (map.lights.size() > MAX_LIGHTS) {
    OX_LOG_WARN("Hell's Gate has {} lights, only the first {} are placed", map.lights.size(), MAX_LIGHTS);
  }

  // a few dim red lights near the top of every lava pit stand in for its fog
  for (const auto& fog : map.fog_volumes) {
    const auto center = (fog.min + fog.max) * 0.5f;
    const auto size = fog.max - fog.min;
    const auto radius = glm::clamp(std::max(size.x, size.z) * 0.5f, FOG_LIGHT_MIN_RADIUS, FOG_LIGHT_MAX_RADIUS);
    const auto top = fog.max.y - FOG_LIGHT_INSET;
    for (i32 i = 0; i < FOG_LIGHT_COUNT; i++) {
      const auto offset = static_cast<f32>(i - 1) * 0.25f;
      spawn_light(
        scene,
        glm::vec3(center.x + size.x * offset, top, center.z + size.z * offset),
        glm::vec3(1.0f, 0.16f, 0.06f),
        FOG_LIGHT_INTENSITY,
        radius
      );
    }
  }
}
} // namespace ox::shooter
