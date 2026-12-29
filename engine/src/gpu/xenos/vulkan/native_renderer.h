#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "gpu/xenos/draw_state.h"
#include "gpu/xenos/vulkan/render_target_cache.h"
#include "gpu/xenos/vulkan/shader.h"
#include "gpu/xenos/vulkan/shared_memory.h"
#include "gpu/xenos/vulkan/texture_cache.h"

namespace rex::gpu::vulkan {

class VulkanCommandProcessor;

/**
 * Renderer written for Crackdown. It draws the guest command stream with shaders converted ahead of
 * time, vertex attributes, and one host image per render target, without EDRAM emulation.
 *
 * The app makes the shader package from the game's files (native_shaders.h). The guest side (game/src/native_guest.cpp) draws the
 * screen in one tile and sends clears as NOP packets.
 */
class NativeRenderer {
 public:
  /** First word of the NOP packet of a clear. */
  static constexpr u32 kClearMagic = 0x4E434C52;
  static constexpr u32 kClearWords = 15;

  explicit NativeRenderer(VulkanCommandProcessor& processor);
  ~NativeRenderer();

  bool Initialize(const std::string& package_path);
  bool Draw();
  /** Handles the clear packet after its magic word. */
  void Clear(const u32* words);
  /** The guest size is the one the game knows; width and height are those of the image. */
  VkImageView GetSwapView(u32& width, u32& height, u32& guest_width, u32& guest_height, xenos::TextureFormat& format,
                          bool& red_blue);

  VulkanSharedMemory& vertex_memory() { return *vertex_memory_; }
  VulkanSharedMemory& index_memory() { return *index_memory_; }

 private:
  struct Slot {
    u32 dest_register;
    u32 swizzle;
  };
  struct Program {
    u64 key;
    u32 index;
    bool pixel;
    u32 constant_count;
    std::vector<Slot> attributes, streams;
    /** Fetch constant and kind: 1 2D, 3 cube, 4 second plane of the stacked texture in bits 8-15. */
    std::vector<std::pair<u32, u32>> textures;
    std::vector<std::array<u32, 5>> literals;
    std::vector<u32> code;
    VkShaderModule module = VK_NULL_HANDLE;
  };
  struct VertexFetchInfo {
    u32 dest_register, swizzle, format, constant, stride, offset;
    bool is_signed, is_integer;
  };
  /** A guest shader as Direct3D patched it, with the programs that share its key. */
  struct Bound {
    std::vector<Program*> programs;
    std::vector<VertexFetchInfo> fetches;
    std::array<VulkanShader::SamplerBinding, 32> samplers;
    /** Distinct vertex fetch constants, in binding order. */
    std::vector<u32> constants;
    std::vector<u32> strides;
  };
  struct Image {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkFormat format = VK_FORMAT_UNDEFINED;
    /** Size in guest pixels; the image holds quarters / 4 host pixels for each. */
    u32 width = 0, height = 0;
    u32 quarters = 4;
    u32 Host(u32 pixels) const { return (pixels * quarters + 3) / 4; }
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    bool depth = false;
    VkImageView attachment = VK_NULL_HANDLE;
    std::map<u32, VkImageView> views;
    VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkPipelineStageFlags stages = 0;
    VkAccessFlags access = 0;
    bool clear_pending = true;
    VkClearValue clear{};
  };
  struct PipelineKey {
    const Bound* vertex_bound;
    const Program* vertex;
    const Program* pixel;
    u32 depth_control;
    u32 blend;
    u32 color_mask;
    u32 raster;
    u32 topology;
    u32 alpha_function;
    u32 color_format;
    u32 samples;
    u32 has_depth;
    u32 adjust;
    bool operator==(const PipelineKey&) const = default;
  };
  struct PipelineKeyHash {
    size_t operator()(const PipelineKey& key) const;
  };
  struct Pipeline {
    VkPipeline pipeline = VK_NULL_HANDLE;
    bool ready = false;
  };
  struct Layout {
    VkDescriptorSetLayout textures;
    VkPipelineLayout pipeline;
  };
  struct FramePools {
    std::vector<VkDescriptorPool> pools;
    size_t current = 0;
    std::unordered_map<std::string, VkDescriptorSet> sets;
  };
  struct VertexStreams {
    std::array<VkBuffer, 16> buffers;
    std::array<VkDeviceSize, 16> offsets;
  };

  bool BeginDrawing();
  /** Drops the images drawn at the old resolution when the setting changed. */
  void ApplyScale();
  bool LoadPackage(const std::string& path);
  Bound* GetBound(VulkanShader& shader);
  Program* SelectProgram(const Bound& bound) const;
  VkShaderModule GetModule(Program& program);
  const VertexFetchInfo* FindFetch(const Bound& bound, const std::vector<Slot>& slots, size_t slot) const;

  std::unique_ptr<Image> CreateImage(VkFormat format, u32 width, u32 height, VkSampleCountFlagBits samples, bool depth,
                                     u32 quarters = 4);
  void DestroyImage(Image& image);
  VkImageView GetView(Image& image, u32 swizzle);
  Image& GetTarget(bool depth, u32 surface_info, u32 target_info);
  Image* FindResolved(const xenos::TextureFetch& fetch, u32 plane = 0);
  Image* FindResolved(u32 constant, u32 kind);
  void Transition(Image& image, bool sampled);
  VkRenderPass GetRenderPass(VkFormat color, VkFormat depth, VkSampleCountFlagBits samples, u32 load_ops);
  void EnterPass(Image* color, Image* depth, bool discard = false);
  void ClearTarget(Image& image, const VkClearValue& value, const VkRect2D& rect);
  bool Dropped(u32 place);
  void ClearOverlapping(u32 surface_info, u32 target_info, const VkRect2D& rect);

  const Layout& GetLayout(u32 texture_mask);
  /** Returns null while a worker still creates the pipeline, unless the draw must not be lost. */
  VkPipeline GetPipeline(const PipelineKey& key, const Layout& layout, bool must_wait);
  VkPipeline CreatePipeline(const PipelineKey& key, VkPipelineLayout layout, VkRenderPass pass) const;
  void CreatePipelines();
  VkDescriptorSet AllocateTextureSet(VkDescriptorSetLayout layout);
  VkDescriptorSet GetTextureSet(const Layout& layout, const Program& vertex, const Bound& vertex_bound,
                                const Program* pixel, const Bound* pixel_bound, u32 mask);
  VkDescriptorSet GetConstantSet(const std::array<VkBuffer, 3>& buffers);
  bool UploadConstants(const Program& vertex, const Program* pixel, const draw_state::HostViewport& viewport,
                       const std::array<u32, 4>& stream_rest, u32 quarters);
  bool ExpandRectangles(const Bound& bound, u32 count, VertexStreams& streams);
  bool Copy();
  /** Gives the game the pixels of a small copy, some frames late: it measures the brightness of the picture. */
  void ReadBack(Image& image, u32 address, xenos::Endian128 endian);
  VkPipeline GetCopyPipeline(VkFormat format, VkSampleCountFlagBits samples, bool depth);

  VulkanCommandProcessor& processor_;
  std::unique_ptr<VulkanSharedMemory> vertex_memory_, index_memory_;

  std::vector<std::unique_ptr<Program>> programs_;
  std::unordered_multimap<u64, Program*> programs_by_key_;
  std::unordered_map<const VulkanShader*, std::unique_ptr<Bound>> bound_;

  /** Resolution of the screen-sized targets, in quarters of 1280x720. */
  u32 quarters_ = 4;
  std::map<u64, std::unique_ptr<Image>> targets_;
  /** Copies of render targets by address, format and size, and the last one written at each address. */
  std::map<std::array<u32, 4>, std::unique_ptr<Image>> resolved_;
  std::unordered_map<u32, Image*> latest_;
  struct ReadBackSlot {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const u32* pixels = nullptr;
    /** Zero when it holds nothing new. */
    u64 submission = 0;
  };
  std::map<const Image*, std::array<ReadBackSlot, 3>> read_backs_;
  std::unique_ptr<Image> blank_;
  std::map<std::array<u32, 4>, VkRenderPass> render_passes_;
  std::map<std::pair<VkImageView, VkImageView>, VulkanRenderTargetCache::Framebuffer> framebuffers_;
  Image* pass_color_ = nullptr;
  Image* pass_depth_ = nullptr;

  VkDescriptorSetLayout constants_layout_ = VK_NULL_HANDLE, streams_layout_ = VK_NULL_HANDLE;
  VkDescriptorPool fixed_pool_ = VK_NULL_HANDLE;
  VkDescriptorSet streams_set_ = VK_NULL_HANDLE;
  std::map<std::array<VkBuffer, 3>, VkDescriptorSet> constant_sets_;
  std::map<u32, Layout> layouts_;
  std::unordered_map<PipelineKey, Pipeline, PipelineKeyHash> pipelines_;
  /** Guards the queue and the results in pipelines_. */
  std::mutex pipeline_mutex_;
  std::condition_variable pipeline_queued_, pipeline_done_;
  std::deque<std::function<void()>> pipeline_queue_;
  std::vector<std::thread> pipeline_threads_;
  bool stop_pipelines_ = false;
  std::chrono::microseconds pipeline_wait_left_{};
  std::chrono::steady_clock::duration pipeline_blocked_{};  // this frame, by pipelines that had to be waited for
  u32 pipelines_blocked_ = 0;
  std::array<FramePools, 3> frame_pools_;
  u64 pool_frame_ = 0;

  VkDescriptorSetLayout copy_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout copy_pipeline_layout_ = VK_NULL_HANDLE;
  VkSampler copy_sampler_ = VK_NULL_HANDLE;
  std::map<std::array<u32, 3>, VkPipeline> copy_pipelines_;

  std::array<VkBuffer, 3> constant_buffers_{};
  std::array<u32, 3> constant_offsets_{};
  std::array<u32, 2> uploaded_constants_{};
  std::array<u32, 96> common_{};
  /** Signs and exponent of every fetch constant, 16 bits each. */
  std::array<u32, 16> texture_adjust_{};
  /** One bit for each fetch constant that reads an image drawn at the changed resolution. */
  u32 scaled_textures_ = 0;
  u64 constants_frame_ = UINT64_MAX;

  // State recorded in the open submission.
  u64 bound_submission_ = UINT64_MAX;
  VkPipeline bound_pipeline_ = VK_NULL_HANDLE;
  VkPipelineLayout bound_layout_ = VK_NULL_HANDLE;
  std::array<VkDescriptorSet, 3> bound_sets_{};
  std::array<u32, 7> bound_offsets_{};
  VertexStreams bound_streams_{};
  u32 bound_stream_count_ = 0;
  std::pair<VkBuffer, u32> bound_index_{};

  VkBuffer strip_buffer_ = VK_NULL_HANDLE;
  VkDeviceMemory strip_memory_ = VK_NULL_HANDLE;
};

}  // namespace rex::gpu::vulkan
