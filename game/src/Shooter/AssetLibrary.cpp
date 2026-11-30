#include "AssetLibrary.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <glm/common.hpp>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "Asset/AssetFile.hpp"
#include "Asset/AssetManager.hpp"
#include "Asset/Material.hpp"
#include "Core/App.hpp"
#include "Core/UUID.hpp"
#include "Core/VFS.hpp"
#include "ProceduralMesh.hpp"
#include "ProceduralTexture.hpp"
#include "Render/BoundingVolume.hpp"
#include "Scene/Components.hpp"
#include "Scene/Scene.hpp"
#include "Shooter/Character.hpp"
#include "Utils/Log.hpp"

namespace ox::shooter {
static constexpr auto TEXTURE_SIZE = 512u;
static constexpr auto SMALL_TEXTURE_SIZE = 256u;
static constexpr auto TEXTURE_SEED = 0x5eed1234U;
static constexpr auto CYLINDER_SEGMENTS = 24u;
static constexpr auto CAPSULE_SEGMENTS = 16u;
static constexpr auto RING_SEGMENTS = 32u;
static constexpr auto SKY_WIDTH = 2048u;
static constexpr auto SKY_HEIGHT = 1024u;
static constexpr auto SKY_SEGMENTS = 64u;
static constexpr auto SKY_RINGS = 32u;
static constexpr auto SURFACE_COUNT = static_cast<usize>(SurfacePattern::SpawnMarker) + 1;

struct SurfaceSet {
  UUID albedo = {};
  UUID normal = {};
  UUID orm = {};
  UUID emissive = {};
};

struct MaterialSpec {
  bool is_textured = false;
  SurfacePattern pattern = SurfacePattern::WeatheredConcrete;
  Material material = {};
};

static auto textured(SurfacePattern pattern, glm::vec4 tint = {1.0f, 1.0f, 1.0f, 1.0f}, glm::vec3 emissive = {})
  -> MaterialSpec {
  return MaterialSpec{
    .is_textured = true,
    .pattern = pattern,
    .material = Material{
      .albedo_color = tint,
      .emissive_color = emissive,
      .roughness_factor = 1.0f,
      .metallic_factor = 1.0f,
    },
  };
}

static auto glow(glm::vec4 albedo, glm::vec3 emissive) -> MaterialSpec {
  return MaterialSpec{
    .material = Material{.albedo_color = albedo, .emissive_color = emissive, .roughness_factor = 1.0f},
  };
}

static auto srgb_to_linear(f32 value) -> f32 {
  return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
}

static auto srgb_color(f32 r, f32 g, f32 b) -> glm::vec3 {
  return {srgb_to_linear(r / 255.0f), srgb_to_linear(g / 255.0f), srgb_to_linear(b / 255.0f)};
}

static auto linear_average(const TextureData& texture) -> glm::vec3 {
  if (texture.mips.empty() || texture.mips.back().pixels.size() < 3) {
    return glm::vec3(1.0f);
  }

  const auto& pixels = texture.mips.back().pixels;
  return srgb_color(static_cast<f32>(pixels[0]), static_cast<f32>(pixels[1]), static_cast<f32>(pixels[2]));
}

struct HellSurface {
  SurfacePattern pattern = SurfacePattern::WeatheredConcrete;
  glm::vec3 target_srgb = {};
  f32 roughness = 0.9f;
  f32 metallic = 0.0f;
};

static auto hell_surface(MaterialKind kind) -> HellSurface {
  switch (kind) {
    case MaterialKind::HellStone: return {SurfacePattern::WeatheredConcrete, {92.0f, 80.0f, 72.0f}, 0.9f, 0.0f};
    case MaterialKind::HellBrick: return {SurfacePattern::Bone, {62.0f, 40.0f, 35.0f}, 0.9f, 0.0f};
    case MaterialKind::HellRust : return {SurfacePattern::RustedMetal, {82.0f, 46.0f, 34.0f}, 0.8f, 0.15f};
    case MaterialKind::HellMetal: return {SurfacePattern::RustedMetal, {60.0f, 53.0f, 49.0f}, 0.55f, 0.6f};
    case MaterialKind::HellWood : return {SurfacePattern::MilitaryCrate, {62.0f, 42.0f, 30.0f}, 0.9f, 0.0f};
    default                     : break;
  }

  return {};
}

static auto calibrated(MaterialKind kind, std::span<const glm::vec3> averages) -> MaterialSpec {
  const auto surface = hell_surface(kind);
  const auto target = srgb_color(surface.target_srgb.r, surface.target_srgb.g, surface.target_srgb.b);
  const auto average = averages[static_cast<usize>(surface.pattern)];
  const auto tint = glm::min(target / glm::max(average, glm::vec3(1.0e-4f)), glm::vec3(1.0f));
  const auto achieved = average * tint;

  OX_LOG_INFO(
    "Hell material {}: pattern average linear ({:.3f}, {:.3f}, {:.3f}), tint ({:.3f}, {:.3f}, {:.3f}), achieved "
    "({:.3f}, {:.3f}, {:.3f}), target ({:.3f}, {:.3f}, {:.3f})",
    static_cast<u32>(kind),
    average.r,
    average.g,
    average.b,
    tint.r,
    tint.g,
    tint.b,
    achieved.r,
    achieved.g,
    achieved.b,
    target.r,
    target.g,
    target.b
  );

  auto spec = textured(surface.pattern, glm::vec4(tint, 1.0f));
  spec.material.roughness_factor = surface.roughness;
  spec.material.metallic_factor = surface.metallic;
  return spec;
}

static auto material_spec(MaterialKind kind, std::span<const glm::vec3> averages) -> MaterialSpec {
  switch (kind) {
    case MaterialKind::Floor        : return textured(SurfacePattern::TacticalFloor);
    case MaterialKind::Wall         : return textured(SurfacePattern::WeatheredConcrete);
    case MaterialKind::Metal        : return textured(SurfacePattern::RustedMetal);
    case MaterialKind::Crate        : return textured(SurfacePattern::MilitaryCrate);
    case MaterialKind::Hazard       : return textured(SurfacePattern::HazardStripes);
    case MaterialKind::GunMetal     : return textured(SurfacePattern::GunMetal);
    case MaterialKind::Sandbag      : return textured(SurfacePattern::SandbagCloth);
    case MaterialKind::Polymer      : return textured(SurfacePattern::Polymer);
    case MaterialKind::ContainerRed : return textured(SurfacePattern::CorrugatedPaint, {0.55f, 0.12f, 0.08f, 1.0f});
    case MaterialKind::ContainerTeal: return textured(SurfacePattern::CorrugatedPaint, {0.08f, 0.32f, 0.33f, 1.0f});
    case MaterialKind::MuzzleFlash:
      return MaterialSpec{
        .material = Material{.albedo_color = {1.0f, 0.8f, 0.45f, 1.0f}, .emissive_color = {20.0f, 11.0f, 3.0f}},
      };
    case MaterialKind::Impact:
      return MaterialSpec{
        .material = Material{.albedo_color = {0.04f, 0.04f, 0.04f, 1.0f}, .roughness_factor = 1.0f},
      };
    case MaterialKind::SpawnBlue:
      return textured(SurfacePattern::SpawnMarker, {0.35f, 0.55f, 1.0f, 1.0f}, {0.05f, 0.12f, 0.35f});
    case MaterialKind::SpawnRed:
      return textured(SurfacePattern::SpawnMarker, {1.0f, 0.35f, 0.3f, 1.0f}, {0.35f, 0.06f, 0.04f});
    case MaterialKind::Obsidian: return textured(SurfacePattern::ObsidianGlass);
    case MaterialKind::Basalt  : return textured(SurfacePattern::BasaltColumns);
    case MaterialKind::AshTile : return textured(SurfacePattern::AshTile);
    case MaterialKind::ArenaFloor: return textured(SurfacePattern::AshTile);
    case MaterialKind::ArenaWall : return textured(SurfacePattern::BasaltColumns);
    case MaterialKind::VoidWeave:
      return textured(SurfacePattern::VoidWeave, {1.0f, 1.0f, 1.0f, 1.0f}, {0.6f, 0.6f, 0.6f});
    case MaterialKind::RunePlate:
      return textured(SurfacePattern::RunePlate, {1.0f, 1.0f, 1.0f, 1.0f}, {2.2f, 2.2f, 2.2f});
    case MaterialKind::VoidBlack:
      return MaterialSpec{
        .material = Material{.albedo_color = {0.004f, 0.004f, 0.006f, 1.0f}, .roughness_factor = 1.0f},
      };
    case MaterialKind::ChitinBasalt: return textured(SurfacePattern::ChitinBasalt);
    case MaterialKind::DarkBronze  : return textured(SurfacePattern::DarkBronze);
    case MaterialKind::AbyssChitin:
      return textured(SurfacePattern::AbyssChitin, {1.0f, 1.0f, 1.0f, 1.0f}, {1.0f, 1.0f, 1.0f});
    case MaterialKind::Bone   : return textured(SurfacePattern::Bone);
    case MaterialKind::SkyDome:
      return MaterialSpec{
        .material = Material{
          .albedo_color = {0.0f, 0.0f, 0.0f, 1.0f},
          .emissive_color = {0.4f, 0.4f, 0.4f},
          .roughness_factor = 1.0f,
          .sampling_mode = SamplingMode::LinearClamped,
        },
      };
    case MaterialKind::GlowRed   : return glow({1.0f, 0.15f, 0.08f, 1.0f}, {8.0f, 0.6f, 0.25f});
    case MaterialKind::GlowAmber : return glow({1.0f, 0.6f, 0.15f, 1.0f}, {7.0f, 3.2f, 0.4f});
    case MaterialKind::GlowCyan  : return glow({0.2f, 0.8f, 1.0f, 1.0f}, {0.5f, 5.0f, 7.0f});
    case MaterialKind::GlowGreen : return glow({0.3f, 1.0f, 0.4f, 1.0f}, {0.6f, 6.0f, 1.2f});
    case MaterialKind::GlowViolet: return glow({0.6f, 0.25f, 1.0f, 1.0f}, {4.0f, 0.8f, 8.0f});
    case MaterialKind::VitalFluid: return glow({0.9f, 0.05f, 0.04f, 1.0f}, {8.0f, 0.64f, 0.48f});
    case MaterialKind::ArmorVein : return glow({0.9f, 0.25f, 0.05f, 1.0f}, {5.0f, 1.75f, 0.4f});
    case MaterialKind::HellStone:
    case MaterialKind::HellBrick:
    case MaterialKind::HellRust :
    case MaterialKind::HellMetal:
    case MaterialKind::HellWood : return calibrated(kind, averages);
    case MaterialKind::HellGold :
      return MaterialSpec{
        .material = Material{
          .albedo_color = glm::vec4(srgb_color(175.0f, 125.0f, 50.0f), 1.0f),
          .roughness_factor = 0.35f,
          .metallic_factor = 0.9f,
        },
      };
    case MaterialKind::HellLava:
      return MaterialSpec{
        .material = Material{
          .albedo_color = glm::vec4(srgb_color(255.0f, 110.0f, 25.0f), 1.0f),
          .emissive_color = {14.0f, 4.0f, 0.6f},
          .roughness_factor = 0.6f,
        },
      };
    case MaterialKind::HellLamp:
      return MaterialSpec{
        .material = Material{
          .albedo_color = glm::vec4(srgb_color(240.0f, 150.0f, 70.0f), 1.0f),
          .emissive_color = {8.0f, 3.5f, 0.8f},
          .roughness_factor = 0.6f,
        },
      };
    case MaterialKind::Count: break;
  }

  return MaterialSpec{};
}

static auto imported_path(ImportedModel model) -> std::filesystem::path {
  switch (model) {
    case ImportedModel::VoidRepeater     : return "Models/weapons/void_repeater.glb";
    case ImportedModel::AbyssalLauncher  : return "Models/weapons/abyssal_launcher.glb";
    case ImportedModel::SingularityNeedle: return "Models/weapons/singularity_needle.glb";
    case ImportedModel::VmVoidRepeater     : return "Models/viewmodels/vm_void_repeater.glb";
    case ImportedModel::VmAbyssalLauncher  : return "Models/viewmodels/vm_abyssal_launcher.glb";
    case ImportedModel::VmSingularityNeedle: return "Models/viewmodels/vm_singularity_needle.glb";
    case ImportedModel::TheMaw             : return "Models/weapons/the_maw.glb";
    case ImportedModel::StormTendril       : return "Models/weapons/storm_tendril.glb";
    case ImportedModel::VmTheMaw           : return "Models/viewmodels/vm_the_maw.glb";
    case ImportedModel::VmStormTendril     : return "Models/viewmodels/vm_storm_tendril.glb";
    case ImportedModel::GraveMortar        : return "Models/weapons/grave_mortar.glb";
    case ImportedModel::NovaCaster         : return "Models/weapons/nova_caster.glb";
    case ImportedModel::VmGraveMortar      : return "Models/viewmodels/vm_grave_mortar.glb";
    case ImportedModel::VmNovaCaster       : return "Models/viewmodels/vm_nova_caster.glb";
    case ImportedModel::HealthRelic      : return "Models/pickups/health_relic.glb";
    case ImportedModel::ArmorPlate       : return "Models/pickups/armor_plate.glb";
    case ImportedModel::FloorTile        : return "Models/environment/obsidian_floor_tile.glb";
    case ImportedModel::WallModule       : return "Models/environment/carved_wall_module.glb";
    case ImportedModel::Count            : break;
  }

  return {};
}

static auto imported_material(AssetManager& asset_man, const UUID& model_uuid) -> option<Material> {
  if (!model_uuid) {
    return nullopt;
  }

  const auto model = asset_man.get_model(model_uuid);
  if (!model || model->materials.empty()) {
    return nullopt;
  }

  const auto material = asset_man.get_material(model->materials.front());
  if (!material) {
    return nullopt;
  }

  return material.copy();
}

static auto set_cast_shadows(flecs::entity entity, bool is_casting) -> void {
  if (auto* mesh = entity.try_get_mut<MeshComponent>()) {
    if (mesh->cast_shadows != is_casting) {
      mesh->cast_shadows = is_casting;
      entity.modified<MeshComponent>();
    }
  }

  entity.children([is_casting](flecs::entity child) -> void { set_cast_shadows(child, is_casting); });
}

static auto surface_size(SurfacePattern pattern) -> u32 {
  return pattern == SurfacePattern::SpawnMarker ? SMALL_TEXTURE_SIZE : TEXTURE_SIZE;
}

static auto generate_surfaces() -> std::vector<SurfaceTextures> {
  auto surfaces = std::vector<SurfaceTextures>(SURFACE_COUNT);
  auto next = std::atomic<usize>(0);

  const auto hardware_threads = std::max(std::thread::hardware_concurrency(), 2u);
  const auto worker_count = std::min(static_cast<usize>(hardware_threads), SURFACE_COUNT);

  auto workers = std::vector<std::jthread>();
  workers.reserve(worker_count);
  for (usize worker = 0; worker < worker_count; ++worker) {
    workers.emplace_back([&surfaces, &next]() -> void {
      while (true) {
        const auto index = next.fetch_add(1);
        if (index >= SURFACE_COUNT) {
          return;
        }

        const auto pattern = static_cast<SurfacePattern>(index);
        const auto seed = TEXTURE_SEED + static_cast<u32>(index) * 7919;
        surfaces[index] = generate_surface(pattern, surface_size(pattern), seed);
      }
    });
  }

  workers.clear();
  return surfaces;
}

static auto register_texture(AssetManager& asset_man, TextureData&& data) -> option<UUID> {
  const auto uuid = asset_man.create_asset(AssetType::Texture);
  if (!uuid) {
    return nullopt;
  }

  if (!asset_man.load_asset(uuid, std::move(data))) {
    asset_man.delete_asset(uuid);
    return nullopt;
  }

  return uuid;
}

static auto is_same_shape(const ShapeKey& a, const ShapeKey& b) -> bool {
  constexpr auto EPSILON = 1e-4f;
  return a.kind == b.kind && a.tile_size == b.tile_size && std::abs(a.detail - b.detail) <= EPSILON &&
         std::abs(a.size.x - b.size.x) <= EPSILON && std::abs(a.size.y - b.size.y) <= EPSILON &&
         std::abs(a.size.z - b.size.z) <= EPSILON;
}

static auto build_request(const ShapeKey& key) -> ProceduralMesh {
  switch (key.kind) {
    case ShapeKind::Box        : return make_box_mesh(key.size, key.tile_size);
    case ShapeKind::Cylinder   : return make_cylinder_mesh(key.size.x, key.size.y, CYLINDER_SEGMENTS, key.tile_size);
    case ShapeKind::Ramp       : return make_ramp_mesh(key.size, key.tile_size);
    case ShapeKind::BeveledBox : return make_beveled_box_mesh(key.size, key.detail, key.tile_size);
    case ShapeKind::Capsule    : return make_capsule_mesh(key.size.x, key.size.y, CAPSULE_SEGMENTS, key.tile_size);
    case ShapeKind::ShippingContainer: return make_shipping_container_mesh(key.size, key.detail, key.tile_size);
    case ShapeKind::JerseyBarrier    : return make_jersey_barrier_mesh(key.size, key.detail, key.tile_size);
    case ShapeKind::Sandbag          : return make_sandbag_mesh(key.size, static_cast<u32>(key.detail), key.tile_size);
    case ShapeKind::WindowFrame      : return make_window_frame_mesh(key.size, key.detail, key.tile_size);
    case ShapeKind::HexColumn        : return make_hex_column_mesh(key.size.x, key.size.y, key.tile_size);
    case ShapeKind::Obelisk          : return make_obelisk_mesh(key.size, key.detail, key.tile_size);
    case ShapeKind::Crystal          : return make_crystal_mesh(key.size, key.tile_size);
    case ShapeKind::Ring: return make_ring_mesh(key.size.x * 0.5f, key.size.y, key.detail, RING_SEGMENTS, key.tile_size);
    case ShapeKind::Chevron          : return make_chevron_mesh(key.size, key.detail, key.tile_size);
    case ShapeKind::SkyDome          : return make_sky_dome_mesh(key.size.x, SKY_SEGMENTS, SKY_RINGS);
  }

  return make_box_mesh(key.size, key.tile_size);
}

auto AssetLibrary::init(this AssetLibrary& self) -> std::expected<void, std::string> {
  auto& asset_man = App::mod<AssetManager>();
  const auto start = std::chrono::steady_clock::now();

  auto sky = TextureData{};
  auto sky_worker = std::jthread([&sky]() -> void {
    sky = generate_sky_texture(SKY_WIDTH, SKY_HEIGHT, TEXTURE_SEED + 0x51U);
  });

  auto generated = generate_surfaces();
  sky_worker.join();

  auto averages = std::array<glm::vec3, SURFACE_COUNT>{};
  for (usize i = 0; i < SURFACE_COUNT; ++i) {
    averages[i] = linear_average(generated[i].albedo);
  }

  const auto generated_at = std::chrono::steady_clock::now();

  auto sets = std::array<SurfaceSet, SURFACE_COUNT>{};
  self.textures.reserve(SURFACE_COUNT * 4 + 1);
  for (usize i = 0; i < SURFACE_COUNT; ++i) {
    const auto albedo = register_texture(asset_man, std::move(generated[i].albedo));
    const auto normal = register_texture(asset_man, std::move(generated[i].normal));
    const auto orm = register_texture(asset_man, std::move(generated[i].orm));
    if (!albedo.has_value() || !normal.has_value() || !orm.has_value()) {
      return std::unexpected("couldn't create a procedural texture");
    }

    sets[i] = SurfaceSet{.albedo = albedo.value(), .normal = normal.value(), .orm = orm.value()};
    self.textures.emplace_back(albedo.value());
    self.textures.emplace_back(normal.value());
    self.textures.emplace_back(orm.value());

    if (generated[i].has_emissive) {
      const auto emissive = register_texture(asset_man, std::move(generated[i].emissive));
      if (!emissive.has_value()) {
        return std::unexpected("couldn't create a procedural emissive texture");
      }

      sets[i].emissive = emissive.value();
      self.textures.emplace_back(emissive.value());
    }
  }

  const auto sky_texture = register_texture(asset_man, std::move(sky));
  if (!sky_texture.has_value()) {
    return std::unexpected("couldn't create the sky texture");
  }

  self.textures.emplace_back(sky_texture.value());

  auto imported_count = 0_sz;
  for (usize i = 0; i < self.imported.size(); ++i) {
    const auto path = std::filesystem::path(VFS::ASSETS_DIR) / imported_path(static_cast<ImportedModel>(i));
    const auto uuid = asset_man.find_asset(path);
    if (!uuid || !asset_man.load_asset(uuid)) {
      OX_LOG_WARN("Imported model '{}' isn't available, using the procedural fallback", path.generic_string());
      continue;
    }

    self.imported[i] = uuid;
    imported_count++;
  }

  const auto floor_material = imported_material(asset_man, self.imported[static_cast<usize>(ImportedModel::FloorTile)]);
  const auto wall_material = imported_material(asset_man, self.imported[static_cast<usize>(ImportedModel::WallModule)]);

  for (usize i = 0; i < self.materials.size(); ++i) {
    auto spec = material_spec(static_cast<MaterialKind>(i), averages);
    if (static_cast<MaterialKind>(i) == MaterialKind::ArenaFloor && floor_material.has_value()) {
      spec = MaterialSpec{.material = floor_material.value()};
    } else if (static_cast<MaterialKind>(i) == MaterialKind::ArenaWall && wall_material.has_value()) {
      spec = MaterialSpec{.material = wall_material.value()};
    }

    if (spec.is_textured) {
      const auto& set = sets[static_cast<usize>(spec.pattern)];
      spec.material.albedo_texture = set.albedo;
      spec.material.normal_texture = set.normal;
      spec.material.metallic_roughness_texture = set.orm;
      spec.material.occlusion_texture = set.orm;
      spec.material.emissive_texture = set.emissive;
    }

    if (static_cast<MaterialKind>(i) == MaterialKind::SkyDome) {
      spec.material.emissive_texture = sky_texture.value();
    }

    const auto uuid = asset_man.create_asset(AssetType::Material);
    if (!uuid) {
      return std::unexpected("couldn't create a procedural material asset");
    }

    if (!asset_man.load_asset(uuid, std::move(spec.material))) {
      asset_man.delete_asset(uuid);
      return std::unexpected("couldn't load a procedural material");
    }

    self.materials[i] = uuid;
  }

  const auto finish = std::chrono::steady_clock::now();
  OX_LOG_INFO(
    "Generated {} procedural textures and {} materials, loaded {} imported models, in {} ms ({} ms generating)",
    self.textures.size(),
    self.materials.size(),
    imported_count,
    std::chrono::duration_cast<std::chrono::milliseconds>(finish - start).count(),
    std::chrono::duration_cast<std::chrono::milliseconds>(generated_at - start).count()
  );

  return {};
}

auto AssetLibrary::shutdown(this AssetLibrary& self) -> void {
  auto& asset_man = App::mod<AssetManager>();

  for (const auto& cached : self.models) {
    asset_man.unload_asset(cached.uuid);
  }

  for (const auto& uuid : self.custom_models) {
    asset_man.unload_asset(uuid);
  }

  for (const auto& uuid : self.materials) {
    if (uuid) {
      asset_man.unload_asset(uuid);
    }
  }

  for (const auto& uuid : self.imported) {
    if (uuid) {
      asset_man.unload_asset(uuid);
    }
  }

  self.imported = {};

  for (const auto& uuid : self.textures) {
    asset_man.unload_asset(uuid);
  }

  self.models.clear();
  self.custom_models.clear();
  self.materials = {};
  self.textures.clear();
}

auto AssetLibrary::material(this const AssetLibrary& self, MaterialKind kind) -> UUID {
  return self.materials[static_cast<usize>(kind)];
}

auto AssetLibrary::model(this AssetLibrary& self, const ShapeKey& key) -> UUID {
  for (const auto& cached : self.models) {
    if (is_same_shape(cached.key, key)) {
      return cached.uuid;
    }
  }

  auto& asset_man = App::mod<AssetManager>();

  const auto uuid = asset_man.create_asset(AssetType::Model);
  if (!uuid) {
    OX_LOG_ERROR("Couldn't create a procedural model asset!");
    return UUID(nullptr);
  }

  auto request = build_request(key);
  auto data = build_model(request);
  if (!data || !asset_man.load_asset(uuid, std::move(data.value()))) {
    OX_LOG_ERROR("Couldn't build the procedural mesh '{}'!", request.name);
    asset_man.delete_asset(uuid);
    return UUID(nullptr);
  }

  self.models.emplace_back(AssetLibrary::CachedModel{.key = key, .uuid = uuid});

  return uuid;
}

auto AssetLibrary::custom_model(this AssetLibrary& self, const ProceduralMesh& request) -> UUID {
  auto& asset_man = App::mod<AssetManager>();

  const auto uuid = asset_man.create_asset(AssetType::Model);
  if (!uuid) {
    OX_LOG_ERROR("Couldn't create a model asset for '{}'!", request.name);
    return UUID(nullptr);
  }

  auto data = build_model(request);
  if (!data || !asset_man.load_asset(uuid, std::move(data.value()))) {
    OX_LOG_ERROR("Couldn't build the mesh '{}'!", request.name);
    asset_man.delete_asset(uuid);
    return UUID(nullptr);
  }

  self.custom_models.emplace_back(uuid);

  return uuid;
}

auto AssetLibrary::has_imported(this const AssetLibrary& self, ImportedModel model) -> bool {
  return static_cast<bool>(self.imported[static_cast<usize>(model)]);
}

auto AssetLibrary::spawn_imported(
  this AssetLibrary& self,
  Scene& scene,
  ImportedModel model,
  flecs::entity parent,
  glm::vec3 position,
  glm::quat rotation,
  glm::vec3 scale,
  bool cast_shadows
) -> flecs::entity {
  const auto uuid = self.imported[static_cast<usize>(model)];
  if (!uuid) {
    return {};
  }

  const auto pivot = spawn_pivot(scene, parent, imported_path(model).stem().string(), position);
  pivot.set<TransformComponent>({.position = position, .rotation = rotation, .scale = scale});
  if (parent.is_valid()) {
    pivot.modified<TransformComponent>();
  }

  if (!scene.create_model_entity(uuid, pivot)) {
    OX_LOG_ERROR("Couldn't spawn the imported model '{}'", imported_path(model).generic_string());
    pivot.destruct();
    return {};
  }

  set_cast_shadows(pivot, cast_shadows);

  return pivot;
}

auto AssetLibrary::spawn_mesh(this AssetLibrary& self, Scene& scene, const MeshSpawnInfo& info) -> flecs::entity {
  if (!info.model_uuid) {
    OX_LOG_ERROR("Can't spawn the mesh '{}' without a model!", info.name);
    return {};
  }

  const auto material_uuid = self.material(info.material);

  auto entity = scene.create_entity(scene.safe_entity_name(std::string(info.name), info.parent), false);
  entity.set<TransformComponent>({.position = info.position, .rotation = info.rotation});
  if (info.parent.is_valid()) {
    entity.child_of(info.parent);
    entity.modified<TransformComponent>();
  }

  entity.set<MeshComponent>({
    .model_uuid = AssetHandle<Model>::acquire(info.model_uuid),
    .mesh_index = 0,
    .material_uuid = AssetHandle<Material>::acquire(material_uuid),
    .cast_shadows = info.cast_shadows,
    .baked_aabb = AABB(-info.half_extents, info.half_extents),
  });

  return entity;
}
} // namespace ox::shooter
