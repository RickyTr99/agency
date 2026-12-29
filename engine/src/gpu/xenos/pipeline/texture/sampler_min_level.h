#pragma once

#include <rex/types.h>

namespace rex::gpu {

// The base map filter samples the level at base_address even when the fetch constant starts its mip range above it.
constexpr u32 SamplerMinLevel(bool mip_base_map, u32 base_page, u32 mip_min_level) {
  return mip_base_map && base_page != 0 ? 0 : mip_min_level;
}

}  // namespace rex::gpu
