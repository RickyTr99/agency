#pragma once

#include <cstdint>

#include <rex/types.h>
#include <rex/xenos/state.h>

namespace rex::gpu::render_target_sampling {

/**
 * The guest sample count sets the EDRAM layout, which render target addressing, tile ownership and
 * resolves depend on. The host sample count only sets what the host render targets and draws use,
 * and is one when multisampling is off.
 */
constexpr xenos::MSAASamples GetHostSamples(xenos::MSAASamples guest_samples,
                                            bool host_single_sample) {
  return host_single_sample ? xenos::MSAASamples::k1X : guest_samples;
}

constexpr bool IsHostMultisampled(xenos::MSAASamples guest_samples, bool host_single_sample) {
  return GetHostSamples(guest_samples, host_single_sample) != xenos::MSAASamples::k1X;
}

constexpr u32 GetSampleCountLog2X(xenos::MSAASamples samples) {
  return samples >= xenos::MSAASamples::k4X ? 1 : 0;
}

constexpr u32 GetSampleCountLog2Y(xenos::MSAASamples samples) {
  return samples >= xenos::MSAASamples::k2X ? 1 : 0;
}

/**
 * Host sample count of the render target and the pipelines that draw to it, where 2x becomes 4x
 * without native 2x MSAA.
 */
constexpr u32 GetBackendSampleCount(xenos::MSAASamples host_samples,
                                    bool native_2x_msaa_supported) {
  if (host_samples == xenos::MSAASamples::k2X && !native_2x_msaa_supported) {
    return 4;
  }
  return static_cast<u32>(1) << static_cast<u32>(host_samples);
}

/** Without native 2x MSAA, samples 0 and 3 of 4x stand in for the guest samples 0 and 1. */
constexpr u32 GetBackendSampleMask(xenos::MSAASamples host_samples, bool native_2x_msaa_supported) {
  if (host_samples == xenos::MSAASamples::k2X && !native_2x_msaa_supported) {
    return 0b1001;
  }
  return UINT32_MAX;
}

/**
 * Host sample index, as Direct3D 10 numbers them, of guest sample 0 of a pixel, which a
 * single-sample host render target stands for when it is transferred to or dumped.
 */
constexpr u32 GetRepresentativeSample(xenos::MSAASamples guest_samples,
                                      bool native_2x_msaa_supported) {
  return (guest_samples == xenos::MSAASamples::k2X && native_2x_msaa_supported) ? 1 : 0;
}

/**
 * Whether the second dword of a 64bpp destination sample that is loaded from a 32bpp source is the
 * next pixel to the right. In a 4x source, which is only loaded without a sample index when the
 * host render target is single-sample, it is the next horizontal sample of the same pixel.
 */
constexpr bool SecondDwordIsNextPixel(xenos::MSAASamples source_guest_samples) {
  return source_guest_samples < xenos::MSAASamples::k4X;
}

}  // namespace rex::gpu::render_target_sampling
