#pragma once

#include <algorithm>

#include <rex/types.h>

namespace rex::gpu {

// Crackdown's two terrain blend pixel shaders (ucode data hashes) and the fetch constants of their four surface layers.
// Their light map (3) and shadow map (15) keep the authored bias.
inline constexpr u64 kTerrainPixelShaders[] = {0xDECE9F41F6DC20A1, 0x7E3433904A3C2D16};
inline constexpr u32 kTerrainSurfaceFetchConstants = 1 << 1 | 1 << 4 | 1 << 6 | 1 << 7;

// Keeps the contrast of an ideal area average and stays within 10% of its change between frames; -2 reaches 2 to 4 times it.
inline constexpr f32 kTerrainMinLODBias = -0.5f;

constexpr f32 TitleTextureLODBias(u64 ucode_data_hash, u32 fetch_constant, f32 authored_bias) {
  if (fetch_constant >= 32 || !(kTerrainSurfaceFetchConstants >> fetch_constant & 1)) {
    return authored_bias;
  }
  for (u64 shader : kTerrainPixelShaders) {
    if (ucode_data_hash == shader) {
      return std::max(authored_bias, kTerrainMinLODBias);
    }
  }
  return authored_bias;
}

}  // namespace rex::gpu
