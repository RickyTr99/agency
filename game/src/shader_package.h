#pragma once

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>

namespace crackdown {

/**
 * Converts the game's own shaders for the native renderer into one file. They are disc data, so the app never ships them.
 *
 * @param progress Shaders done and total; answers whether to go on.
 * @param error Receives the reason of a failure and stays empty when the player stops it.
 */
bool BuildShaderPackage(const std::filesystem::path& game_dir, const std::filesystem::path& output,
                        std::function<bool(size_t done, size_t total)> progress, std::string& error);

}  // namespace crackdown
