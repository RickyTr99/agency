#include "shader_package.h"

#include <dlfcn.h>

#include <cstdint>
#include <fstream>
#include <iterator>
#include <vector>

#include <rex/filesystem/file_system_factory.h>
#include <rex/filesystem/xex.h>

namespace crackdown {
namespace {

using Bytes = std::vector<uint8_t>;

template <typename Function>
Function Find(const char* library, const char* symbol) {
  void* const handle = dlopen(library, RTLD_NOW);
  return handle ? reinterpret_cast<Function>(dlsym(handle, symbol)) : nullptr;
}

Bytes Read(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

// The menu's process has no running app to ask for its interfaces, so the module is asked directly.
Bytes DecodeXex(const Bytes& xex) {
  using rex::filesystem::IFileSystemFactory;
  const auto create = Find<rex::CreateInterfaceFn>("librexfilesystem.so", rex::kCreateInterfaceSymbol);
  rex::IInterface* const module =
      create ? create(IFileSystemFactory::kInterface.name, IFileSystemFactory::kInterface.version) : nullptr;
  if (!module) return {};
  auto image = static_cast<IFileSystemFactory*>(module)->ParseXEX(xex);
  if (!image) return {};
  Bytes decoded((*image)->GetImageSize());
  if (!(*image)->Decode(xex, decoded)) return {};
  return decoded;
}

}  // namespace

bool BuildShaderPackage(const std::filesystem::path& game_dir, const std::filesystem::path& output,
                        std::function<bool(size_t, size_t)> progress, std::string& error) {
  // native_shader_package.cpp of the engine.
  using Build = bool (*)(const std::vector<Bytes>&, const std::filesystem::path&, bool (*)(void*, size_t, size_t), void*,
                         std::string&);
  const auto build = Find<Build>("librexgpu-xenos-vulkan.so", "ReXBuildCrackdownShaders");
  if (!build) {
    error = "renderer module missing";
    return false;
  }
  const std::vector<Bytes> files{Read(game_dir / "ScreenRenderer" / "RTWUberShader.bin"),
                                 Read(game_dir / "vfx_shaders.spk"), DecodeXex(Read(game_dir / "default.xex"))};
  for (const Bytes& file : files) {
    if (file.empty()) {
      error = "game files missing";
      return false;
    }
  }
  std::error_code ignored;
  std::filesystem::create_directories(output.parent_path(), ignored);  // a new installation has none yet
  return build(
      files, output,
      [](void* context, size_t done, size_t total) {
        return (*static_cast<std::function<bool(size_t, size_t)>*>(context))(done, total);
      },
      &progress, error);
}

}  // namespace crackdown
