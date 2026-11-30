#include <SDL3/SDL_filesystem.h>
#include <filesystem>

#include "Core/App.hpp"
#include "Core/DefaultModules.hpp"
#include "Shooter/ShooterGame.hpp"

auto main(int argc, char** argv) -> int {
  const auto base_dir = std::filesystem::path(SDL_GetBasePath());

  auto app = ox::App(argc, argv);
  app.with_name("Oxrena")
    .with_window(
      ox::WindowInfo{
        .title = "Oxrena",
        .width = 1600,
        .height = 900,
        .flags = ox::WindowFlag::Centered | ox::WindowFlag::Resizable | ox::WindowFlag::HighPixelDensity,
      }
    )
    .with_assets_directory(base_dir / "Assets")
    .with(ox::DefaultModules{})
    .with<ox::shooter::ShooterGame>()
    .run();

  return 0;
}
