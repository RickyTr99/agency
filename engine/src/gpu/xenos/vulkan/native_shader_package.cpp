#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "gpu/xenos/vulkan/command_processor.h"
#include "gpu/xenos/vulkan/native_shaders.h"

using rex::gpu::vulkan::ConvertedShader;
using Files = std::vector<std::vector<uint8_t>>;

namespace {

void Append(std::string& out, std::initializer_list<uint32_t> words) {
  for (const uint32_t word : words) out.append(reinterpret_cast<const char*>(&word), 4);
}

std::string Entry(const ConvertedShader& shader, const std::vector<uint32_t>& code) {
  std::string out;
  Append(out, {uint32_t(shader.key), uint32_t(shader.key >> 32), shader.index, shader.pixel, shader.constant_count,
               uint32_t(shader.attributes.size()), uint32_t(shader.streams.size()), uint32_t(shader.textures.size()),
               uint32_t(shader.literals.size()), uint32_t(code.size() * 4)});
  for (const auto* list : {&shader.attributes, &shader.streams, &shader.textures}) {
    for (const auto& [a, b] : *list) Append(out, {a, b});
  }
  for (const auto& [constant, v] : shader.literals) Append(out, {constant, v[0], v[1], v[2], v[3]});
  return out.append(reinterpret_cast<const char*>(code.data()), code.size() * 4);
}

}  // namespace

/**
 * Makes the shader package of the native renderer. The menu of the app loads this module and calls it (android_main.cpp).
 *
 * @param files See ConvertShaders.
 * @param progress Called on this thread; answers whether to go on.
 * @param error Receives the reason of a failure and stays empty when the player stops it.
 * @return Whether the package is in place. The old one stays otherwise.
 */
extern "C" __attribute__((visibility("default"))) bool ReXBuildCrackdownShaders(
    const Files& files, const std::filesystem::path& output, bool (*progress)(void* context, size_t done, size_t total),
    void* context, std::string& error) try {
  const std::vector<ConvertedShader> shaders = rex::gpu::vulkan::ConvertShaders(files);
  std::vector<std::string> entries(shaders.size());
  std::atomic<size_t> next = 0, done = 0;
  std::atomic<bool> stop = false;
  std::mutex mutex;
  {
    std::vector<std::jthread> workers;
    const auto fail = [&](std::string reason) {
      const std::lock_guard lock(mutex);
      if (error.empty()) error = std::move(reason);
      stop = true;
    };
    for (unsigned i = std::max(std::thread::hardware_concurrency(), 3u) - 2; i; --i) {
      workers.emplace_back([&] {
        for (size_t k; !stop && (k = next++) < shaders.size(); ++done) {
          try {
            std::vector<uint32_t> code;
            std::string problem;
            if (!rex::gpu::vulkan::VulkanCommandProcessor::CompileGLSLToSPIRV(
                    shaders[k].pixel ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT, shaders[k].glsl, code,
                    problem)) {
              return fail("shader " + std::to_string(shaders[k].index) + ": " + problem);
            }
            entries[k] = Entry(shaders[k], code);
          } catch (const std::exception& e) {
            return fail(e.what());
          }
        }
      });
    }
    while (!stop && done < shaders.size()) {
      if (!progress(context, done, shaders.size())) stop = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  if (stop) return false;
  std::filesystem::path partial = output;
  partial += ".part";
  {
    std::ofstream file(partial, std::ios::binary);
    std::string head;
    Append(head, {rex::gpu::vulkan::kShaderPackageMagic, uint32_t(entries.size())});
    file << head;
    for (const std::string& entry : entries) file << entry;
    file.close();
    if (!file) {
      error = "cannot write " + partial.string();
      std::error_code ignored;
      std::filesystem::remove(partial, ignored);
      return false;
    }
  }
  std::filesystem::rename(partial, output);
  return true;
} catch (const std::exception& e) {
  error = e.what();
  return false;
}
