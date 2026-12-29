/**
 * @file        gpu/xenos/xenos_settings.h
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <string>

#include <rex/setting.h>
#include <rex/types.h>

namespace rex::gpu {

/** The gpu.xenos settings. The Xenos graphics driver derives from it. */
class XenosSettings : public SettingOwner {
 public:
  REX_SETTING(bool, present_letterbox, true, "Keep the title's aspect ratio when presenting");
  REX_SETTING(std::string, present_aspect, "",
              "Aspect ratio to present at as W:H, such as 16:9. When empty, the image has the "
              "ratio of the video mode. "
              "Title code can set it while content of another ratio shows",
              kNoSave);
  REX_SETTING(i32, present_safe_area_x, 90, "Horizontal title safe area percent", Range{50, 100});
  REX_SETTING(i32, present_safe_area_y, 90, "Vertical title safe area percent", Range{50, 100});
  REX_SETTING(bool, present_dither, false, "Dither when presenting to an 8 bit swap chain");
  REX_SETTING(bool, present_allow_overscan_cutoff, false, "Allow cutting off overscan");
  REX_SETTING(std::string, readback_resolve, "none",
              "Controls CPU readback of render to texture resolve results",
              Allowed("none", "fast", "some", "full"));
  REX_SETTING(i32, readback_resolve_max_bytes, 0,
              "With readback_resolve on: copy back only resolves of at most this many bytes "
              "(0 = all). Larger resolves stay GPU-only.");
  REX_SETTING(bool, readback_memexport, true,
              "Enable CPU readback of shader memexport writes. Keeps guest memory coherent and "
              "adds GPU and CPU sync cost");
  REX_SETTING(i32, query_occlusion_fake_sample_count, 1000,
              "Fake sample count for occlusion queries", Range{1, 100000});
  REX_SETTING(bool, allow_invalid_fetch_constants, false, "Allow invalid fetch constants");
  REX_SETTING(std::string, dump_shaders, "", "Path to dump shaders to");
  REX_SETTING(std::string, native_shaders, "",
              "Shader package of the native renderer, which replaces the GPU emulation when set");
  REX_SETTING(i32, native_scale, 4,
              "Resolution of the native renderer in quarters of the console's 1280x720: 3 is 960x540, "
              "6 is 1920x1080. It can change while the game runs",
              Range{3, 12});
  REX_SETTING(std::string, swap_post_effect, "none", "Swap post effect",
              Allowed("none", "fxaa", "fxaa_extreme"), kRequiresRestart);
  REX_SETTING(bool, store_shaders, true,
              "Keep compiled shaders on disk and load them on later runs to avoid stutter");
  REX_SETTING(bool, mrt_edram_used_range_clamp_to_min, true,
              "Clamp MRT EDRAM used range to minimum");
  REX_SETTING(bool, execute_unclipped_draw_vs_on_cpu_for_psi_render_backend, true,
              "Execute the unclipped draw vertex shader on the CPU for the pixel shader interlock "
              "render backend");
  REX_SETTING(i32, texture_cache_memory_limit_render_to_texture, 24,
              "Texture cache memory limit for render to texture (MB)", Range{1, 256},
              kRequiresRestart);
  REX_SETTING(i32, texture_cache_memory_limit_soft, 384, "Soft texture cache memory limit (MB)",
              Range{64, 4096}, kRequiresRestart);
  REX_SETTING(i32, texture_cache_memory_limit_hard, 768, "Hard texture cache memory limit (MB)",
              Range{128, 8192}, kRequiresRestart);
  REX_SETTING(i32, texture_cache_memory_limit_soft_lifetime, 30,
              "Soft texture cache memory limit lifetime (seconds)", Range{1, 3600});
  REX_SETTING(bool, pre_mask_resolve_l2_block, true,
              "Mask scaled resolve L2 blocks to the write range before iterating");
  REX_SETTING(bool, force_convert_line_loops_to_strips, false,
              "Force convert line loops to strips");
  REX_SETTING(bool, force_convert_quad_lists_to_triangle_lists, false,
              "Force convert quad lists to triangle lists");
  REX_SETTING(bool, force_convert_triangle_fans_to_lists, false,
              "Force convert triangle fans to lists");
  REX_SETTING(i32, primitive_processor_cache_min_indices, 4096,
              "Minimum indices for primitive processor cache", Range{0, 1000000});
  REX_SETTING(bool, half_pixel_offset, true, "Enable half pixel offset");
  REX_SETTING(i32, internal_render_scale, 100,
              "Percent of the draw resolution the host render targets are drawn at (100, 75 or 50)",
              Range{50, 100}, kRequiresRestart);
  REX_SETTING(bool, resolve_resolution_scale_fill_half_pixel_offset, true,
              "Fill half pixel offset during resolution scale resolve");
  REX_SETTING(bool, execute_unclipped_draw_vs_on_cpu, true,
              "Execute the unclipped draw vertex shader on the CPU");
  REX_SETTING(bool, execute_unclipped_draw_vs_on_cpu_with_scissor, false,
              "Execute the unclipped draw vertex shader on the CPU with scissor");
  REX_SETTING(bool, clear_memory_page_state, false,
              "Refresh the page valid state from GPU written memory at frame end. Turning it off "
              "lowers CPU cost but may break memory coherency");
  REX_SETTING(bool, exact_write_invalidation, false,
              "Invalidate only the pages a CPU write touches instead of up to 64 pages around it. "
              "Fewer texture reloads, more write faults",
              kRequiresRestart);
  REX_SETTING(u32, gpu_invalidation_expand_pages, 16,
              "When the CPU writes a page the GPU holds a copy of, also drop the aligned group of "
              "this many pages around it (power of two, 1-64; 64 is the whole block): fewer pages "
              "re-uploaded, more write faults",
              Range{1, 64});
  REX_SETTING(bool, occlusion_query_enable, true, "Enable host occlusion query handling");
  REX_SETTING(bool, readback_resolve_half_pixel_offset, false,
              "When draw resolution scaling is active, sample from the center of each scaled block "
              "during resolve readback downscale");
  REX_SETTING(bool, readback_memexport_fast, true,
              "Use fast double buffered memexport readback when possible, with automatic fallback "
              "to full synchronous readback");
  REX_SETTING(
      bool, async_shader_compilation, true,
      "Compile shaders and create pipelines asynchronously in background threads. This reduces "
      "stutter but may cause brief visual artifacts while pipelines are being prepared");
  REX_SETTING(
      i32, async_shader_wait_ms, 0,
      "With async_shader_compilation: the most time one frame waits, in total, for "
      "pipelines still being created before skipping the draws that need them. 0 never waits",
      Range{0, 100});
  REX_SETTING(bool, performance_summary, false,
              "Log the command processor's frame times, waits, draws, render targets and resolves "
              "every 10 seconds");
  REX_SETTING(bool, native_2x_msaa, true, "Enable native 2x MSAA");
  REX_SETTING(bool, single_sample_surfaces, false,
              "Give host render targets one sample per pixel whatever MSAA the title sets. The "
              "title keeps its sample count and EDRAM layout. Needs the host render target path");
  REX_SETTING(bool, depth_float24_round, false, "Round float24 depth values");
  REX_SETTING(bool, depth_float24_convert_in_pixel_shader, false,
              "Convert float24 depth in pixel shader");
  REX_SETTING(bool, depth_transfer_not_equal_test, true,
              "Use the not equal test for depth transfer");
  REX_SETTING(bool, gamma_render_target_as_unorm16, true,
              "Use R16G16B16A16_UNORM for gamma render targets (more accurate than sRGB)");
  REX_SETTING(bool, snorm16_render_target_full_range, true,
              "Use full range for SNORM16 render targets");
  REX_SETTING(bool, gpu_skip_unchanged_constant_writes, true,
              "Keep uploaded constant buffers, texture bindings and sampler state when "
              "float, bool, loop or fetch constants are rewritten with identical values");
  REX_SETTING(bool, gpu_draw_state_memo, true,
              "Skip per-draw render target ownership, transfer and sampler work when the "
              "state it depends on has not changed since the previous draw");
  REX_SETTING(bool, direct_host_resolve, true,
              "Resolve from host render targets to shared memory when possible");
  REX_SETTING(bool, resolve_copy_into_textures, true,
              "Copy resolved single-sampled render targets straight into the textures that "
              "sample the result instead of loading them again from the resolved memory");
  REX_SETTING(bool, resolve_defer_writeback, true,
              "With resolution scaling, write the memory of a resolve copied into the one "
              "texture sampling it only when something else needs that memory");
  REX_SETTING(bool, texture_3d_to_2d, true, "Sample 3D textures as 2D textures");
  REX_SETTING(bool, gpu_stream_dynamic_pages, false,
              "Upload vertex and index data in pages the game rewrites every frame on "
              "every use instead of write-protecting them after each upload");
  REX_SETTING(bool, gpu_stream_skip_unchanged, true,
              "With gpu_stream_dynamic_pages, skip uploading a streamed page for a draw "
              "when the bytes the draw reads from it are unchanged");

 protected:
  XenosSettings() : SettingOwner("gpu.xenos") {}
};

}  // namespace rex::gpu
