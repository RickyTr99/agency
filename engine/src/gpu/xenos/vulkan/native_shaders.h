#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace rex::gpu::vulkan {

/** First word of a shader package. Change the last digit when its layout or the block Comuni changes. */
inline constexpr uint32_t kShaderPackageMagic = 0x32534443;

/** An Xbox 360 shader of Crackdown, converted for the native renderer. */
struct ConvertedShader {
  uint32_t index = 0; /**< Order on the disc, the number used by the tools and the log. */
  bool pixel = false;
  uint64_t key = 0; /**< Hash of the guest microcode. */
  std::string glsl;
  uint32_t constant_count = 0;
  std::vector<std::pair<uint32_t, uint32_t>> attributes, streams; /**< Destination register and swizzle. */
  std::vector<std::pair<uint32_t, uint32_t>> textures;            /**< Fetch constant and kind. */
  std::vector<std::pair<uint32_t, std::array<uint32_t, 4>>> literals;
};

/**
 * Converts every shader of the game to GLSL, with the corrections the native renderer needs (Correct).
 *
 * @param files RTWUberShader.bin, vfx_shaders.spk and the decoded image of Default.xex, in this order.
 * @throws std::runtime_error for a file or an instruction it does not know.
 */
std::vector<ConvertedShader> ConvertShaders(std::span<const std::vector<uint8_t>> files);

}  // namespace rex::gpu::vulkan
