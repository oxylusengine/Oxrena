#pragma once

#include "Asset/AssetFile.hpp"
#include "Core/Types.hpp"

namespace ox::shooter {
enum class SurfacePattern : u8 {
  TacticalFloor,
  WeatheredConcrete,
  RustedMetal,
  CorrugatedPaint,
  MilitaryCrate,
  SandbagCloth,
  Polymer,
  GunMetal,
  HazardStripes,
  ObsidianGlass,
  BasaltColumns,
  AshTile,
  VoidWeave,
  RunePlate,
  ChitinBasalt,
  DarkBronze,
  AbyssChitin,
  Bone,
  SpawnMarker,
};

inline constexpr auto SKY_STAR_AZIMUTH = 3.729f;

// one tileable PBR set built from a shared height field, every map with a full mip chain
struct SurfaceTextures {
  // RGBA8 sRGB
  TextureData albedo = {};
  // RGBA8 unorm, tangent space xyz in rgb
  TextureData normal = {};
  // RGBA8 unorm, glTF packing: r occlusion, g roughness, b metallic
  TextureData orm = {};
  // RGBA8 sRGB, only filled when `has_emissive`
  TextureData emissive = {};
  bool has_emissive = false;
};

auto generate_surface(SurfacePattern pattern, u32 size, u32 seed) -> SurfaceTextures;

// equirectangular RGBA8 sRGB panorama with mips, seamless in u
auto generate_sky_texture(u32 width, u32 height, u32 seed) -> TextureData;
} // namespace ox::shooter
