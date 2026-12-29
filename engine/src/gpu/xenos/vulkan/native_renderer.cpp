#include "gpu/xenos/vulkan/native_renderer.h"

#include "gpu/xenos/vulkan/native_shaders.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <format>
#include <fstream>
#include <set>

#ifdef __ANDROID__
#endif

#include <rex/xenos/register.h>
#include <rex/xenos/texture.h>

#include "gpu/xenos/host/vulkan/vulkan_objects.h"
#include "gpu/xenos/physical_memory.h"
#include "gpu/xenos/vulkan/blend_factor_map.h"
#include "gpu/xenos/vulkan/command_processor.h"

// Vulkan structures start from their type, the other fields are zero.
#pragma clang diagnostic ignored "-Wmissing-field-initializers"

namespace rex::gpu::vulkan {
namespace {

using xenos::Register;

constexpr u32 kAllTextures = 32;
constexpr u32 kStreamCount = 4;
constexpr VkDeviceSize kStreamRange = 4 << 20;
constexpr u32 kQuadCount = 0x4000;
constexpr u32 kFanCount = 0x4000;
/** Longest wait for new pipelines in a frame; after it their draws are skipped until they are ready. */
constexpr std::chrono::microseconds kPipelineWait{6000};
constexpr VkFormat kDepthFormat = VK_FORMAT_D32_SFLOAT_S8_UINT;
constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

/** Uniform block "Comuni" of the converted shaders (native_shaders.cpp). */
struct Common {
  f32 screen[4];
  u32 bools[8];
  u32 loops[32];
  f32 alpha;
  /** Host pixels for each guest pixel, in the target and in the textures marked in scaled_textures. */
  f32 target_scale, texture_scale;
  u32 scaled_textures;
  u32 rest[4];
  f32 depth[4];
  u32 textures[16];
  f32 clip_planes[6][4];
};
static_assert(sizeof(Common) == 384);

/** The copies the game reads with the CPU are small; the limit is the one of the emulated renderer. */
bool IsReadBack(VkFormat format, u32 width, u32 height) {
  return format == VK_FORMAT_R8G8B8A8_UNORM && width * height * 4 <= 262144;
}

/** Logs each distinct value once. */
bool First(const char* what, u64 value) {
  static std::set<std::pair<std::string, u64>> seen;
  return seen.size() < 400 && seen.emplace(what, value).second;
}

VkFormat GetAttributeFormat(u32 format, bool is_signed, bool is_integer, u32& mode) {
  mode = 0;
  switch (xenos::VertexFormat(format)) {
    case xenos::VertexFormat::k_8_8_8_8:
      if (is_integer && !is_signed) mode = 1;
      return is_signed ? VK_FORMAT_R8G8B8A8_SNORM : VK_FORMAT_R8G8B8A8_UNORM;
    case xenos::VertexFormat::k_2_10_10_10:
      if (is_integer) mode = is_signed ? 7 : 6;
      return is_signed ? VK_FORMAT_A2B10G10R10_SNORM_PACK32 : VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case xenos::VertexFormat::k_10_11_11:
      mode = is_signed ? 3 : 2;
      return VK_FORMAT_R8G8B8A8_UNORM;
    case xenos::VertexFormat::k_16_16:
      if (is_integer) mode = is_signed ? 5 : 4;
      return is_signed ? VK_FORMAT_R16G16_SNORM : VK_FORMAT_R16G16_UNORM;
    case xenos::VertexFormat::k_16_16_16_16:
      if (is_integer) mode = is_signed ? 5 : 4;
      return is_signed ? VK_FORMAT_R16G16B16A16_SNORM : VK_FORMAT_R16G16B16A16_UNORM;
    case xenos::VertexFormat::k_16_16_FLOAT:
      return VK_FORMAT_R16G16_SFLOAT;
    case xenos::VertexFormat::k_16_16_16_16_FLOAT:
      return VK_FORMAT_R16G16B16A16_SFLOAT;
    case xenos::VertexFormat::k_32_FLOAT:
      return VK_FORMAT_R32_SFLOAT;
    case xenos::VertexFormat::k_32_32_FLOAT:
      return VK_FORMAT_R32G32_SFLOAT;
    case xenos::VertexFormat::k_32_32_32_32_FLOAT:
      return VK_FORMAT_R32G32B32A32_SFLOAT;
    case xenos::VertexFormat::k_32_32_32_FLOAT:
      return VK_FORMAT_R32G32B32_SFLOAT;
    default:
      if (First("attribute format", format)) REXGPU_ERROR("Native: vertex format {} not handled", format);
      return VK_FORMAT_R8G8B8A8_UNORM;
  }
}

u32 GetHostSwizzle(u32 guest) {
  u32 host = 0;
  for (u32 i = 0; i < 4; ++i) {
    const u32 component = (guest >> (3 * i)) & 7;
    host |= (component >= 4 ? component & 5 : component) << (3 * i);
  }
  return host;
}

VkComponentSwizzle GetComponent(u32 swizzle, u32 i) {
  constexpr VkComponentSwizzle kMap[8] = {VK_COMPONENT_SWIZZLE_R,    VK_COMPONENT_SWIZZLE_G,
                                          VK_COMPONENT_SWIZZLE_B,    VK_COMPONENT_SWIZZLE_A,
                                          VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE,
                                          VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE};
  return kMap[(swizzle >> (3 * i)) & 7];
}

constexpr const char* kCopyVertex = R"(#version 450
void main(){vec2 p=vec2((gl_VertexIndex<<1)&2,gl_VertexIndex&2);gl_Position=vec4(p*2.-1.,0,1);})";

std::string GetCopyFragment(u32 samples) {
  std::string code = "#version 450\nlayout(set=0,binding=0) uniform ";
  code += samples > 1 ? "sampler2DMS" : "sampler2D";
  code +=
      " s;layout(push_constant) uniform P{float scale;uint swap;uint first;uint count;float ratio;};"
      "layout(location=0) out vec4 o;void main(){vec2 q=gl_FragCoord.xy*ratio;ivec2 p=ivec2(q);vec4 c=vec4(0);";
  code += samples > 1 ? "for(uint i=0u;i<count;i++)c+=texelFetch(s,p,int(first+i));c/=float(count);"
                      : "if(ratio==1.)c=texelFetch(s,p,0);else{q-=.5;p=ivec2(floor(q));vec2 f=q-vec2(p);"
                        "ivec2 m=textureSize(s,0)-1;ivec4 b=ivec4(clamp(p,ivec2(0),m),clamp(p+1,ivec2(0),m));"
                        "c=mix(mix(texelFetch(s,b.xy,0),texelFetch(s,b.zy,0),f.x),"
                        "mix(texelFetch(s,b.xw,0),texelFetch(s,b.zw,0),f.x),f.y);}";
  return code + "c*=scale;o=swap!=0u?c.bgra:c;}";
}

}  // namespace

size_t NativeRenderer::PipelineKeyHash::operator()(const PipelineKey& key) const {
  return std::hash<std::string_view>()({reinterpret_cast<const char*>(&key), sizeof(key)});
}

NativeRenderer::NativeRenderer(VulkanCommandProcessor& processor) : processor_(processor) {}

NativeRenderer::~NativeRenderer() {
  {
    const std::lock_guard lock(pipeline_mutex_);
    stop_pipelines_ = true;
  }
  pipeline_queued_.notify_all();
  for (std::thread& thread : pipeline_threads_) thread.join();
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  const VulkanDevice::Functions& dfn = device->GetFunctions();
  const VkDevice handle = device->GetDevice();
  for (auto& [key, pipeline] : pipelines_) dfn.vkDestroyPipeline(handle, pipeline.pipeline, nullptr);
  for (auto& [key, pipeline] : copy_pipelines_) dfn.vkDestroyPipeline(handle, pipeline, nullptr);
  for (auto& [key, framebuffer] : framebuffers_) {
    dfn.vkDestroyFramebuffer(handle, framebuffer.framebuffer, nullptr);
  }
  for (auto& [key, pass] : render_passes_) dfn.vkDestroyRenderPass(handle, pass, nullptr);
  for (auto& [key, image] : targets_) DestroyImage(*image);
  for (auto& [key, image] : resolved_) DestroyImage(*image);
  if (blank_) DestroyImage(*blank_);
  for (auto& [key, layout] : layouts_) {
    dfn.vkDestroyPipelineLayout(handle, layout.pipeline, nullptr);
    dfn.vkDestroyDescriptorSetLayout(handle, layout.textures, nullptr);
  }
  for (FramePools& frame : frame_pools_) {
    for (VkDescriptorPool pool : frame.pools) dfn.vkDestroyDescriptorPool(handle, pool, nullptr);
  }
  for (auto& [image, slots] : read_backs_) {
    for (ReadBackSlot& slot : slots) {
      dfn.vkDestroyBuffer(handle, slot.buffer, nullptr);
      dfn.vkFreeMemory(handle, slot.memory, nullptr);
    }
  }
  for (auto& program : programs_) dfn.vkDestroyShaderModule(handle, program->module, nullptr);
  dfn.vkDestroyDescriptorPool(handle, fixed_pool_, nullptr);
  dfn.vkDestroyPipelineLayout(handle, copy_pipeline_layout_, nullptr);
  dfn.vkDestroyDescriptorSetLayout(handle, copy_layout_, nullptr);
  dfn.vkDestroyDescriptorSetLayout(handle, constants_layout_, nullptr);
  dfn.vkDestroyDescriptorSetLayout(handle, streams_layout_, nullptr);
  dfn.vkDestroySampler(handle, copy_sampler_, nullptr);
  dfn.vkDestroyBuffer(handle, strip_buffer_, nullptr);
  dfn.vkFreeMemory(handle, strip_memory_, nullptr);
}

bool NativeRenderer::LoadPackage(const std::string& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> data{std::istreambuf_iterator<char>(file), {}};
  size_t at = 0;
  bool complete = true;
  const auto read = [&]() -> u32 {
    if (data.size() - at < 4) {
      complete = false;
      return 0;
    }
    u32 value;
    std::memcpy(&value, data.data() + at, 4);
    at += 4;
    return value;
  };
  if (read() != kShaderPackageMagic) return false;
  const u32 count = read();
  for (u32 i = 0; i < count && complete; ++i) {
    auto program = std::make_unique<Program>();
    program->key = read();
    program->key |= u64(read()) << 32;
    program->index = read();
    program->pixel = read() != 0;
    program->constant_count = std::min(read(), 256u);
    const u32 attributes = read(), streams = read(), textures = read(), literals = read(), size = read();
    const auto slot = [&] {
      const u32 dest_register = read();
      return Slot{dest_register, read()};
    };
    for (u32 k = 0; k < attributes && complete; ++k) program->attributes.push_back(slot());
    for (u32 k = 0; k < streams && complete; ++k) program->streams.push_back(slot());
    for (u32 k = 0; k < textures && complete; ++k) {
      const u32 constant = read();
      program->textures.emplace_back(constant & 31, read());
    }
    for (u32 k = 0; k < literals && complete; ++k) {
      std::array<u32, 5>& literal = program->literals.emplace_back();
      for (u32& word : literal) word = read();
    }
    if (!complete || size % 4 || size > data.size() - at) return false;
    program->code.resize(size / 4);
    std::memcpy(program->code.data(), data.data() + at, size);
    at += size;
    programs_by_key_.emplace(program->key, program.get());
    programs_.push_back(std::move(program));
  }
  return complete;
}

bool NativeRenderer::Initialize(const std::string& package_path) {
  if (!LoadPackage(package_path)) {
    REXGPU_ERROR("Native: cannot read the shader package {}", package_path);
    return false;
  }
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  const VulkanDevice::Functions& dfn = device->GetFunctions();
  const VkDevice handle = device->GetDevice();

  const VkPipelineStageFlags stages =
      VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  vertex_memory_ = std::make_unique<VulkanSharedMemory>(processor_, processor_.physical_memory_,
                                                        processor_.write_watch_, stages);
  vertex_memory_->SetUploadSwap(SharedMemory::UploadSwap::k8In32);
  index_memory_ = std::make_unique<VulkanSharedMemory>(processor_, processor_.physical_memory_,
                                                       processor_.write_watch_, stages);
  index_memory_->SetUploadSwap(SharedMemory::UploadSwap::k8In16);
  if (!vertex_memory_->Initialize() || !index_memory_->Initialize()) return false;

  const auto create_layout = [&](u32 count, VkDescriptorType type, u32 array_size = 1) {
    std::array<VkDescriptorSetLayoutBinding, 3> bindings{};
    for (u32 i = 0; i < count; ++i) bindings[i] = {i, type, array_size, kStages, nullptr};
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.bindingCount = count;
    info.pBindings = bindings.data();
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    dfn.vkCreateDescriptorSetLayout(handle, &info, nullptr, &layout);
    return layout;
  };
  constants_layout_ = create_layout(3, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC);
  streams_layout_ = create_layout(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, kStreamCount);
  copy_layout_ = create_layout(1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER);

  const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 3 * 2048},
                                        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, kStreamCount}};
  VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  pool_info.maxSets = 2049;
  pool_info.poolSizeCount = 2;
  pool_info.pPoolSizes = sizes;
  VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  if (dfn.vkCreateDescriptorPool(handle, &pool_info, nullptr, &fixed_pool_) != VK_SUCCESS) return false;
  allocate.descriptorPool = fixed_pool_;
  allocate.descriptorSetCount = 1;
  allocate.pSetLayouts = &streams_layout_;
  if (dfn.vkAllocateDescriptorSets(handle, &allocate, &streams_set_) != VK_SUCCESS) return false;
  const VkDescriptorBufferInfo stream{vertex_memory_->GetBuffer(), 0, kStreamRange};
  std::array<VkWriteDescriptorSet, kStreamCount> writes{};
  for (u32 i = 0; i < kStreamCount; ++i) {
    writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    writes[i].dstSet = streams_set_;
    writes[i].dstArrayElement = i;
    writes[i].descriptorCount = 1;
    writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC;
    writes[i].pBufferInfo = &stream;
  }
  dfn.vkUpdateDescriptorSets(handle, kStreamCount, writes.data(), 0, nullptr);

  const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 0, 20};
  VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  layout_info.setLayoutCount = 1;
  layout_info.pSetLayouts = &copy_layout_;
  layout_info.pushConstantRangeCount = 1;
  layout_info.pPushConstantRanges = &range;
  if (dfn.vkCreatePipelineLayout(handle, &layout_info, nullptr, &copy_pipeline_layout_) != VK_SUCCESS) return false;
  VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
      VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  if (dfn.vkCreateSampler(handle, &sampler_info, nullptr, &copy_sampler_) != VK_SUCCESS) return false;

  // Quads, then a triangle fan, for draws without indices.
  std::vector<u16> indices;
  for (u32 i = 0; i < kQuadCount; ++i) {
    for (u32 k : {0u, 1u, 2u, 0u, 2u, 3u}) indices.push_back(u16(i * 4 + k));
  }
  for (u32 i = 2; i < kFanCount; ++i) {
    for (u32 k : {i - 1, i, 0u}) indices.push_back(u16(k));
  }
  if (!objects::CreateDedicatedAllocationBuffer(device, indices.size() * 2, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                                                objects::MemoryPurpose::kUpload, strip_buffer_, strip_memory_)) {
    return false;
  }
  void* mapping = nullptr;
  if (dfn.vkMapMemory(handle, strip_memory_, 0, VK_WHOLE_SIZE, 0, &mapping) != VK_SUCCESS) return false;
  std::memcpy(mapping, indices.data(), indices.size() * 2);
  VkMappedMemoryRange flush{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
  flush.memory = strip_memory_;
  flush.size = VK_WHOLE_SIZE;
  dfn.vkFlushMappedMemoryRanges(handle, 1, &flush);
  dfn.vkUnmapMemory(handle, strip_memory_);

  blank_ = CreateImage(VK_FORMAT_R8G8B8A8_UNORM, 8, 8, VK_SAMPLE_COUNT_1_BIT, false);
  if (!blank_) return false;
  for (u32 i = 0; i < 3; ++i) pipeline_threads_.emplace_back(&NativeRenderer::CreatePipelines, this);
  REXGPU_INFO("Native: renderer ready, {} shaders", programs_.size());
  return true;
}

NativeRenderer::Bound* NativeRenderer::GetBound(VulkanShader& shader) {
  std::unique_ptr<Bound>& entry = bound_[&shader];
  if (entry) return entry.get();
  entry = std::make_unique<Bound>();
  Bound& bound = *entry;
  for (auto& sampler : bound.samplers) {
    sampler.mag_filter = sampler.min_filter = sampler.mip_filter = xenos::TextureFilter::kUseFetchConst;
    sampler.aniso_filter = xenos::AnisoFilter::kUseFetchConst;
  }
  // Same walk as the hash of native_shaders.cpp: Direct3D patches the vertex fetches, so they are zeroed.
  std::vector<u32> words = shader.GetUcodeData();
  size_t limit = words.size() / 3;
  u32 constant = 0, stride = 0;
  for (size_t i = 0; i < limit; ++i) {
    const u64 a = words[3 * i], m = words[3 * i + 1], z = words[3 * i + 2];
    for (u64 flow : {a | (m & 0xFFFF) << 32, m >> 16 | z << 16}) {
      const u32 opcode = u32(flow >> 44) & 15;
      if (!((1u << opcode) & 0b0110000001111110u)) continue;
      const u32 address = u32(flow) & 0xFFF;
      if (address) limit = std::min(limit, size_t(address));
      for (u32 k = 0; k < (u32(flow >> 12) & 7); ++k) {
        if (!((flow >> (16 + 2 * k)) & 1) || size_t(address + k) * 3 + 3 > words.size()) continue;
        u32* const fetch = &words[3 * (address + k)];
        if ((fetch[0] & 31) == 1) {
          auto& sampler = bound.samplers[(fetch[0] >> 20) & 31];
          sampler.mag_filter = xenos::TextureFilter((fetch[1] >> 12) & 3);
          sampler.min_filter = xenos::TextureFilter((fetch[1] >> 14) & 3);
          sampler.mip_filter = xenos::TextureFilter((fetch[1] >> 16) & 3);
          sampler.aniso_filter = xenos::AnisoFilter((fetch[1] >> 18) & 7);
        }
        if (fetch[0] & 31) continue;
        if (!((fetch[1] >> 30) & 1)) {
          constant = ((fetch[0] >> 20) & 31) * 3 + ((fetch[0] >> 25) & 3);
          stride = fetch[2] & 0xFF;
        }
        bound.fetches.push_back({(fetch[0] >> 12) & 63, fetch[1] & 0xFFF, (fetch[1] >> 16) & 63, constant, stride,
                                 (fetch[2] >> 8) & 0x7FFFFF, ((fetch[1] >> 12) & 1) != 0,
                                 ((fetch[1] >> 13) & 1) != 0});
        fetch[0] = fetch[1] = fetch[2] = 0;
      }
    }
  }
  u64 key = 0xCBF29CE484222325ull ^ u64(shader.GetType() == xenos::ShaderType::kPixel);
  for (u32 word : words) key = (key ^ word) * 0x100000001B3ull;
  const auto [first, last] = programs_by_key_.equal_range(key);
  for (auto it = first; it != last; ++it) bound.programs.push_back(it->second);
  std::ranges::sort(bound.programs, {}, &Program::index);
  if (bound.programs.empty()) {
    REXGPU_ERROR("Native: no program for shader {:016X}, key {:016X}", shader.GetUcodeDataHash(), key);
  }
  for (const VertexFetchInfo& fetch : bound.fetches) {
    if (std::ranges::find(bound.constants, fetch.constant) == bound.constants.end()) {
      bound.constants.push_back(fetch.constant);
      bound.strides.push_back(fetch.stride);
    }
  }
  return &bound;
}

NativeRenderer::Program* NativeRenderer::SelectProgram(const Bound& bound) const {
  if (bound.programs.size() < 2) return bound.programs.empty() ? nullptr : bound.programs[0];
  // Programs with the same code differ only in the constants written in the shader.
  const xenos::RegisterFile& regs = *processor_.register_file_;
  for (Program* program : bound.programs) {
    const u32 base = 0x4000 + (program->pixel ? 0x400 : 0);
    if (std::ranges::all_of(program->literals, [&](const std::array<u32, 5>& literal) {
          return std::memcmp(&regs.values[base + literal[0] * 4], &literal[1], 16) == 0;
        })) {
      return program;
    }
  }
  if (First("ambiguous", bound.programs[0]->key)) {
    REXGPU_WARN("Native: no variant of program {} matches the constants", bound.programs[0]->index);
  }
  return bound.programs[0];
}

VkShaderModule NativeRenderer::GetModule(Program& program) {
  if (program.module == VK_NULL_HANDLE) {
    program.module =
        objects::CreateShaderModule(processor_.GetVulkanDevice(), program.code.data(), program.code.size() * 4);
  }
  return program.module;
}

const NativeRenderer::VertexFetchInfo* NativeRenderer::FindFetch(const Bound& bound, const std::vector<Slot>& slots,
                                                                 size_t slot) const {
  // A register can be loaded more than once: the n-th slot of a register is its n-th fetch.
  size_t skip = 0;
  for (size_t i = 0; i < slot; ++i) skip += slots[i].dest_register == slots[slot].dest_register;
  for (const VertexFetchInfo& fetch : bound.fetches) {
    if (fetch.dest_register == slots[slot].dest_register && !skip--) return &fetch;
  }
  return nullptr;
}

std::unique_ptr<NativeRenderer::Image> NativeRenderer::CreateImage(VkFormat format, u32 width, u32 height,
                                                                   VkSampleCountFlagBits samples, bool depth,
                                                                   u32 quarters) {
  auto image = std::make_unique<Image>();
  image->quarters = quarters;
  image->format = format;
  image->width = width;
  image->height = height;
  image->samples = samples;
  image->depth = depth;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = format;
  info.extent = {image->Host(width), image->Host(height), 1};
  info.mipLevels = info.arrayLayers = 1;
  info.samples = samples;
  info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | (depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT
                                                   : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
  if (IsReadBack(format, width, height)) info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  if (!objects::CreateDedicatedAllocationImage(device, info, objects::MemoryPurpose::kDeviceLocal, image->image,
                                               image->memory)) {
    REXGPU_ERROR("Native: cannot create a {}x{} image of format {}", width, height, u32(format));
    return nullptr;
  }
  VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  view.image = image->image;
  view.viewType = VK_IMAGE_VIEW_TYPE_2D;
  view.format = format;
  view.subresourceRange = objects::BuildSubresourceRange(
      depth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
  if (device->GetFunctions().vkCreateImageView(device->GetDevice(), &view, nullptr, &image->attachment) !=
      VK_SUCCESS) {
    DestroyImage(*image);
    return nullptr;
  }
  return image;
}

void NativeRenderer::DestroyImage(Image& image) {
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  const VulkanDevice::Functions& dfn = device->GetFunctions();
  for (auto& [swizzle, view] : image.views) dfn.vkDestroyImageView(device->GetDevice(), view, nullptr);
  dfn.vkDestroyImageView(device->GetDevice(), image.attachment, nullptr);
  dfn.vkDestroyImage(device->GetDevice(), image.image, nullptr);
  dfn.vkFreeMemory(device->GetDevice(), image.memory, nullptr);
}

VkImageView NativeRenderer::GetView(Image& image, u32 swizzle) {
  VkImageView& view = image.views[swizzle];
  if (view != VK_NULL_HANDLE) return view;
  VkImageViewCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  info.image = image.image;
  info.viewType = VK_IMAGE_VIEW_TYPE_2D;
  info.format = image.format;
  info.components = {GetComponent(swizzle, 0), GetComponent(swizzle, 1), GetComponent(swizzle, 2),
                     GetComponent(swizzle, 3)};
  info.subresourceRange =
      objects::BuildSubresourceRange(image.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  device->GetFunctions().vkCreateImageView(device->GetDevice(), &info, nullptr, &view);
  return view;
}

NativeRenderer::Image& NativeRenderer::GetTarget(bool depth, u32 surface_info, u32 target_info) {
  // Depth targets share one host format. Color formats at the same base are separate images.
  const u32 color_format = depth ? 0 : (target_info >> 16) & 15;
  const u32 pitch = surface_info & 0x3FFF, samples = (surface_info >> 16) & 3;
  const u64 key = u64(depth) << 63 | u64(color_format) << 40 | u64(samples) << 32 | u64(pitch) << 16 |
                  (target_info & 0xFFF);
  std::unique_ptr<Image>& target = targets_[key];
  if (!target) {
    VkFormat format = depth ? kDepthFormat : VK_FORMAT_R8G8B8A8_UNORM;
    if (!depth) {
      switch (xenos::ColorRenderTargetFormat(color_format)) {
        case xenos::ColorRenderTargetFormat::k_8_8_8_8:
          break;
        case xenos::ColorRenderTargetFormat::k_2_10_10_10:
        case xenos::ColorRenderTargetFormat::k_2_10_10_10_AS_10_10_10_10:
          format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
          break;
        case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT:
        case xenos::ColorRenderTargetFormat::k_2_10_10_10_FLOAT_AS_16_16_16_16:
        case xenos::ColorRenderTargetFormat::k_16_16_16_16_FLOAT:
          format = VK_FORMAT_R16G16B16A16_SFLOAT;
          break;
        case xenos::ColorRenderTargetFormat::k_16_16_FLOAT:
          format = VK_FORMAT_R16G16_SFLOAT;
          break;
        default:
          REXGPU_ERROR("Native: render target format {} drawn as 8888", color_format);
      }
    }
    // shortcut: the guest gives no surface height here; 720 fits every target of the game except the
    // square shadow maps (pitch 1040).
    const u32 height = pitch == 1040 ? 1024 : 720;
    // The shadow maps and the small pictures of the water and of the sprites keep their size.
    const u32 quarters = pitch >= 512 && pitch != 1040 ? quarters_ : 4;
    target = CreateImage(format, std::max(pitch, 8u), height, VkSampleCountFlagBits(1u << std::min(samples, 2u)), depth,
                         quarters);
    if (!target) REXGPU_FATAL("Native: out of memory for render targets");
    REXGPU_INFO("Native: target {} surface {:08X} info {:08X}, {}x{}", depth ? "depth" : "color", surface_info,
                target_info, target->width, height);
  }
  return *target;
}

NativeRenderer::Image* NativeRenderer::FindResolved(const xenos::TextureFetch& fetch, u32 plane) {
  if (fetch.type != xenos::FetchConstantType::kTexture || fetch.dimension != xenos::DataDimension::k2DOrStacked) {
    return nullptr;
  }
  // Planes of a stacked texture follow each other: 32 bits per pixel, sides aligned to 32.
  const u32 plane_size = ((fetch.size_2d.width + 32) & ~31u) * ((fetch.size_2d.height + 32) & ~31u) * 4;
  const auto found = latest_.find((fetch.base_address << 12) + plane * plane_size);
  if (found == latest_.end()) return nullptr;
  Image& image = *found->second;
  // The memory may have been given to another texture since.
  // shortcut: a texture of the same size and depth written there by the CPU would be missed; watch the
  // memory if a wrong picture shows up.
  if (fetch.size_2d.width >= image.width || fetch.size_2d.height >= image.height ||
      xenos::FormatInfo::Get(fetch.format)->bits_per_pixel != (image.format == VK_FORMAT_R16G16B16A16_SFLOAT ? 64 : 32)) {
    return nullptr;
  }
  if ((fetch.size_2d.width + 1 != image.width || fetch.size_2d.height + 1 != image.height) &&
      First("copy size", u64(fetch.base_address) << 32 | fetch.dword_2)) {
    REXGPU_WARN("Native: texture {}x{} reads the {}x{} copy at {:08X}", fetch.size_2d.width + 1,
                fetch.size_2d.height + 1, image.width, image.height, fetch.base_address << 12);
  }
  return &image;
}

NativeRenderer::Image* NativeRenderer::FindResolved(u32 constant, u32 kind) {
  const xenos::RegisterFile& regs = *processor_.register_file_;
  if (kind == 1) return FindResolved(regs.GetTextureFetch(constant));
  return (kind & 0xFF) == 4 ? FindResolved(regs.GetTextureFetch(kind >> 8), 1) : nullptr;
}

void NativeRenderer::Transition(Image& image, bool sampled) {
  const VkImageLayout layout =
      sampled ? (image.depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL)
              : (image.depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  if (sampled && image.layout == layout) return;
  const VkPipelineStageFlags stages =
      sampled ? VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT |
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
      : image.depth ? VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT
                    : VkPipelineStageFlags(VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
  const VkAccessFlags access =
      sampled       ? VkAccessFlags(VK_ACCESS_SHADER_READ_BIT)
      : image.depth ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT
                    : VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
  processor_.PushImageMemoryBarrier(
      image.image,
      objects::BuildSubresourceRange(image.depth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT
                                                 : VK_IMAGE_ASPECT_COLOR_BIT),
      image.stages, stages, image.access, access, image.layout, layout, VK_QUEUE_FAMILY_IGNORED,
      VK_QUEUE_FAMILY_IGNORED, false);
  image.layout = layout;
  image.stages = stages;
  image.access = access;
}

VkRenderPass NativeRenderer::GetRenderPass(VkFormat color, VkFormat depth, VkSampleCountFlagBits samples, u32 load_ops) {
  VkRenderPass& pass = render_passes_[{u32(color), u32(depth), u32(samples), load_ops}];
  if (pass != VK_NULL_HANDLE) return pass;
  std::array<VkAttachmentDescription, 2> attachments{};
  u32 count = 0;
  constexpr VkAttachmentLoadOp kOps[] = {VK_ATTACHMENT_LOAD_OP_LOAD, VK_ATTACHMENT_LOAD_OP_CLEAR,
                                         VK_ATTACHMENT_LOAD_OP_DONT_CARE};
  VkAttachmentReference color_reference{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
  VkAttachmentReference depth_reference{VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
  if (color != VK_FORMAT_UNDEFINED) {
    color_reference.attachment = count;
    attachments[count++] = {0, color, samples, kOps[load_ops & 3], VK_ATTACHMENT_STORE_OP_STORE,
                            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                            color_reference.layout, color_reference.layout};
  }
  if (depth != VK_FORMAT_UNDEFINED) {
    depth_reference.attachment = count;
    attachments[count++] = {0, depth, samples, kOps[load_ops >> 2], VK_ATTACHMENT_STORE_OP_STORE,
                            kOps[load_ops >> 2], VK_ATTACHMENT_STORE_OP_STORE, depth_reference.layout,
                            depth_reference.layout};
  }
  VkSubpassDescription subpass{};
  subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
  subpass.colorAttachmentCount = color != VK_FORMAT_UNDEFINED;
  subpass.pColorAttachments = &color_reference;
  subpass.pDepthStencilAttachment = &depth_reference;
  VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  info.attachmentCount = count;
  info.pAttachments = attachments.data();
  info.subpassCount = 1;
  info.pSubpasses = &subpass;
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  device->GetFunctions().vkCreateRenderPass(device->GetDevice(), &info, nullptr, &pass);
  return pass;
}

void NativeRenderer::EnterPass(Image* color, Image* depth, bool discard) {
  processor_.SubmitBarriers(false);
  const Image& any = color ? *color : *depth;
  auto [entry, inserted] = framebuffers_.try_emplace(
      {color ? color->attachment : VK_NULL_HANDLE, depth ? depth->attachment : VK_NULL_HANDLE});
  VulkanRenderTargetCache::Framebuffer& framebuffer = entry->second;
  const bool clear_color = color && color->clear_pending, clear_depth = depth && depth->clear_pending;
  if (processor_.in_render_pass_ && processor_.current_framebuffer_ == &framebuffer && !clear_color && !clear_depth) {
    return;
  }
  const u32 load_ops = (discard ? 2 : clear_color ? 1 : 0) | (clear_depth ? 1 : 0) << 2;
  const VkRenderPass pass = GetRenderPass(color ? color->format : VK_FORMAT_UNDEFINED,
                                          depth ? depth->format : VK_FORMAT_UNDEFINED, any.samples, load_ops);
  if (inserted) {
    std::array<VkImageView, 2> views;
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    if (color) views[info.attachmentCount++] = color->attachment;
    if (depth) views[info.attachmentCount++] = depth->attachment;
    info.renderPass = pass;
    info.pAttachments = views.data();
    info.width = any.Host(any.width);
    info.height = any.Host(any.height);
    info.layers = 1;
    const VulkanDevice* const device = processor_.GetVulkanDevice();
    device->GetFunctions().vkCreateFramebuffer(device->GetDevice(), &info, nullptr, &framebuffer.framebuffer);
    framebuffer.host_extent = {any.Host(any.width), any.Host(any.height)};
  }
  processor_.EndRenderPass();
  if (color) Transition(*color, false);
  if (depth) Transition(*depth, false);
  processor_.SubmitBarriers(true);

  std::array<VkClearValue, 2> clears{};
  VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
  if (color) clears[begin.clearValueCount++] = color->clear;
  if (depth) clears[begin.clearValueCount++] = depth->clear;
  begin.renderPass = pass;
  begin.framebuffer = framebuffer.framebuffer;
  begin.renderArea.extent = framebuffer.host_extent;
  begin.pClearValues = clears.data();
  if (color) color->clear_pending = false;
  if (depth) depth->clear_pending = false;

  // The command processor ends the pass and places early copies, so it must know about it.
  processor_.current_render_pass_ = pass;
  processor_.current_framebuffer_ = &framebuffer;
  processor_.current_transfer_dest_view_ = VK_NULL_HANDLE;
  processor_.pre_pass_ = processor_.deferred_command_buffer_.CmdPrePass();
  ++processor_.render_pass_serial_;
  ++processor_.performance_backend_.render_passes;
  processor_.deferred_command_buffer_.CmdVkBeginRenderPass(&begin, VK_SUBPASS_CONTENTS_INLINE);
  processor_.in_render_pass_ = true;
  pass_color_ = color;
  pass_depth_ = depth;
}

void NativeRenderer::ClearTarget(Image& image, const VkClearValue& value, const VkRect2D& rect) {
  // shortcut: a target cleared from its corner over the screen height counts as a whole clear, as nothing
  // draws past it; clear the exact rectangle if a target ever holds two pictures.
  if (rect.offset.x <= 0 && rect.offset.y <= 0 && rect.extent.width + 16 >= image.width &&
      (rect.extent.height + 16 >= image.height || image.width < 1024)) {
    if (processor_.in_render_pass_ && (pass_color_ == &image || pass_depth_ == &image)) processor_.EndRenderPass();
    image.clear = value;
    image.clear_pending = true;
    return;
  }
  EnterPass(image.depth ? nullptr : &image, image.depth ? &image : nullptr);
  VkClearAttachment attachment{};
  attachment.aspectMask =
      image.depth ? VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
  attachment.clearValue = value;
  VkClearRect area{rect, 0, 1};
  area.rect.extent.width = std::min(rect.extent.width, image.width - std::min(u32(rect.offset.x), image.width));
  area.rect.extent.height = std::min(rect.extent.height, image.height - std::min(u32(rect.offset.y), image.height));
  if (area.rect.extent.width && area.rect.extent.height) {
    area.rect = {{i32(image.Host(u32(rect.offset.x))), i32(image.Host(u32(rect.offset.y)))},
                 {image.Host(area.rect.extent.width), image.Host(area.rect.extent.height)}};
    processor_.deferred_command_buffer_.CmdVkClearAttachments(1, &attachment, 1, &area);
  }
}

void NativeRenderer::ClearOverlapping(u32 surface_info, u32 target_info, const VkRect2D& rect) {
  // The guest targets share the EDRAM: the game never clears its 640x360 depth, it relies on the zeros left there
  // by the color clear of the full size scene.
  // shortcut: only the start of the other target is checked, as its height is unknown; and only clears to zero
  // are passed on, extend both if the game starts to rely on other cases.
  const u32 pitch = surface_info & 0x3FFF, samples = (surface_info >> 16) & 3, first = target_info & 0xFFF;
  const u32 rows = ((u32(rect.offset.y) + rect.extent.height) << (samples >= 1)) + 15;
  const u32 last = first + ((pitch << (samples >= 2)) + 79) / 80 * (rows / 16);
  const u64 own = u64((target_info >> 16) & 15) << 40 | u64(samples) << 32 | u64(pitch) << 16 | first;
  for (auto& [key, target] : targets_) {
    const u32 base = u32(key & 0xFFF);
    if (key == own || base < first || base >= last || !target) continue;
    if (First("shared clear", key ^ own << 20)) {
      REXGPU_INFO("Native: clear of surface {:08X} base {:X} also clears target {:X}", surface_info, first, key);
    }
    ClearTarget(*target, VkClearValue{}, {{0, 0}, {target->width, target->height}});
  }
}

void NativeRenderer::Clear(const u32* words) {
  if (!BeginDrawing()) return;
  const u32 flags = words[0];
  const VkRect2D rect{{i32(words[1]), i32(words[2])}, {words[3] - words[1], words[4] - words[2]}};
  if (i32(words[3]) <= i32(words[1]) || i32(words[4]) <= i32(words[2])) return;
  if (First("clear", u64(flags) << 32 | words[11])) {
    REXGPU_INFO("Native: clear {:X} surface {:08X} color {:08X} depth {:08X} rect {} {} {} {} z {}", flags, words[11],
                words[12], words[13], words[1], words[2], words[3], words[4], std::bit_cast<f32>(words[9]));
  }
  VkClearValue value{};
  if (flags & 1) {
    std::memcpy(value.color.float32, words + 5, 16);
    ClearTarget(GetTarget(false, words[11], words[12]), value, rect);
    if (!words[5] && !words[6] && !words[7] && !words[8]) ClearOverlapping(words[11], words[12], rect);
  }
  if (flags & 0x30) {
    // shortcut: depth and stencil are always cleared together; split them if the game keeps one of the two.
    value.depthStencil = {std::clamp(std::bit_cast<f32>(words[9]), 0.0f, 1.0f), words[10] & 0xFF};
    ClearTarget(GetTarget(true, words[11], words[13]), value, rect);
  }
}

const NativeRenderer::Layout& NativeRenderer::GetLayout(u32 texture_mask) {
  const auto found = layouts_.find(texture_mask);
  if (found != layouts_.end()) return found->second;
  std::vector<VkDescriptorSetLayoutBinding> bindings;
  for (u32 i = 0; i < kAllTextures; ++i) {
    if (texture_mask >> i & 1) {
      bindings.push_back({i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, kStages, nullptr});
    }
  }
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  const VulkanDevice::Functions& dfn = device->GetFunctions();
  Layout layout{};
  VkDescriptorSetLayoutCreateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  set_info.bindingCount = u32(bindings.size());
  set_info.pBindings = bindings.data();
  dfn.vkCreateDescriptorSetLayout(device->GetDevice(), &set_info, nullptr, &layout.textures);
  const VkDescriptorSetLayout sets[] = {constants_layout_, layout.textures, streams_layout_};
  VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  info.setLayoutCount = 3;
  info.pSetLayouts = sets;
  dfn.vkCreatePipelineLayout(device->GetDevice(), &info, nullptr, &layout.pipeline);
  return layouts_.emplace(texture_mask, layout).first->second;
}

void NativeRenderer::CreatePipelines() {
  std::unique_lock lock(pipeline_mutex_);
  while (true) {
    pipeline_queued_.wait(lock, [this] { return stop_pipelines_ || !pipeline_queue_.empty(); });
    if (stop_pipelines_) return;
    const std::function<void()> create = std::move(pipeline_queue_.front());
    pipeline_queue_.pop_front();
    lock.unlock();
    create();
    lock.lock();
  }
}

VkPipeline NativeRenderer::GetPipeline(const PipelineKey& key, const Layout& layout, bool must_wait) {
  // Only the drawing thread adds entries, and they never move.
  const auto [entry, inserted] = pipelines_.try_emplace(key);
  Pipeline* const pipeline = &entry->second;
  std::unique_lock lock(pipeline_mutex_);
  if (pipeline->ready) return pipeline->pipeline;
  if (inserted) {
    GetModule(*const_cast<Program*>(key.vertex));
    if (key.pixel) GetModule(*const_cast<Program*>(key.pixel));
    const VkRenderPass pass = GetRenderPass(VkFormat(key.color_format), key.has_depth ? kDepthFormat : VK_FORMAT_UNDEFINED,
                                            VkSampleCountFlagBits(key.samples), 0);
    pipeline_queue_.emplace_back([this, key, pipeline, pass, handle = layout.pipeline] {
      const VkPipeline created = CreatePipeline(key, handle, pass);
      {
        const std::lock_guard done(pipeline_mutex_);
        pipeline->pipeline = created;
        pipeline->ready = true;
      }
      pipeline_done_.notify_all();
      processor_.pipeline_cache_->RequestDriverCacheSave();
    });
    pipeline_queued_.notify_one();
  }
  const auto ready = [pipeline] { return pipeline->ready; };
  if (must_wait) {
    const auto start = std::chrono::steady_clock::now();
    pipeline_done_.wait(lock, ready);
    pipeline_blocked_ += std::chrono::steady_clock::now() - start;
    ++pipelines_blocked_;
  } else if (pipeline_wait_left_.count() > 0) {
    const auto start = std::chrono::steady_clock::now();
    pipeline_done_.wait_for(lock, pipeline_wait_left_, ready);
    pipeline_wait_left_ -= std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - start);
  }
  return pipeline->pipeline;
}

VkPipeline NativeRenderer::CreatePipeline(const PipelineKey& key, VkPipelineLayout layout, VkRenderPass pass) const {

  std::vector<VkSpecializationMapEntry> entries;
  std::vector<u32> values;
  const auto specialize = [&](u32 id, u32 value) {
    entries.push_back({id, u32(values.size() * 4), 4});
    values.push_back(value);
  };
  constexpr u32 kMissing = 4 | 4 << 3 | 4 << 6 | 5 << 9;
  std::vector<VkVertexInputAttributeDescription> attributes;
  std::vector<VkVertexInputBindingDescription> bindings;
  const Bound& bound = *key.vertex_bound;
  const auto binding_of = [&](u32 constant) {
    return u32(std::ranges::find(bound.constants, constant) - bound.constants.begin());
  };
  for (u32 i = 0; i < key.vertex->attributes.size(); ++i) {
    const VertexFetchInfo* const fetch = FindFetch(bound, key.vertex->attributes, i);
    if (!fetch) {
      specialize(16 + i, kMissing);
      REXGPU_WARN("Native: program {} attribute {} is not in the declaration", key.vertex->index, i);
      if (!bound.constants.empty()) attributes.push_back({i, 0, VK_FORMAT_R8G8B8A8_UNORM, 0});
      continue;
    }
    u32 mode;
    const VkFormat format = GetAttributeFormat(fetch->format, fetch->is_signed, fetch->is_integer, mode);
    attributes.push_back({i, binding_of(fetch->constant), format, fetch->offset * 4});
    specialize(16 + i, fetch->swizzle | mode << 12);
  }
  if (!attributes.empty()) {
    for (u32 i = 0; i < bound.constants.size(); ++i) {
      bindings.push_back({i, bound.strides[i] * 4, VK_VERTEX_INPUT_RATE_VERTEX});
    }
  }
  for (u32 i = 0; i < key.vertex->streams.size(); ++i) {
    const VertexFetchInfo* const fetch = FindFetch(bound, key.vertex->streams, i);
    specialize(40 + i, fetch ? fetch->swizzle : kMissing);
    if (fetch) {
      specialize(1 + i, fetch->format | u32(fetch->is_signed) << 6 | u32(fetch->is_integer) << 7 | fetch->stride << 8 |
                            fetch->offset << 16 | binding_of(fetch->constant) << 24);
    }
  }
  specialize(0, key.alpha_function);
  specialize(63, key.adjust);
  VkSpecializationInfo specialization{u32(entries.size()), entries.data(), values.size() * 4, values.data()};

  std::array<VkPipelineShaderStageCreateInfo, 2> stages{};
  stages[0] = objects::BuildShaderStage(VK_SHADER_STAGE_VERTEX_BIT, key.vertex->module);
  stages[0].pSpecializationInfo = &specialization;
  if (key.pixel) {
    stages[1] = objects::BuildShaderStage(VK_SHADER_STAGE_FRAGMENT_BIT, key.pixel->module);
    stages[1].pSpecializationInfo = &specialization;
  }
  VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  input.vertexBindingDescriptionCount = u32(bindings.size());
  input.pVertexBindingDescriptions = bindings.data();
  input.vertexAttributeDescriptionCount = u32(attributes.size());
  input.pVertexAttributeDescriptions = attributes.data();
  VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  assembly.topology = VkPrimitiveTopology(key.topology & 15);
  assembly.primitiveRestartEnable = key.topology >> 4;
  VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  viewport.viewportCount = viewport.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  raster.cullMode = key.raster & 3;
  raster.frontFace = key.raster & 4 ? VK_FRONT_FACE_CLOCKWISE : VK_FRONT_FACE_COUNTER_CLOCKWISE;
  raster.depthClampEnable = (key.raster >> 3) & 1;
  raster.depthBiasEnable = key.has_depth;
  raster.lineWidth = 1.0f;
  VkPipelineMultisampleStateCreateInfo multisample =
      objects::BuildMultisampleState(VkSampleCountFlagBits(key.samples));
  multisample.alphaToCoverageEnable = (key.raster >> 4) & 1;
  xenos::reg::RB_DEPTHCONTROL depth_control;
  depth_control.value = key.depth_control;
  VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
  depth.depthTestEnable = depth_control.z_enable;
  depth.depthWriteEnable = depth_control.z_enable && depth_control.z_write_enable;
  depth.depthCompareOp = VkCompareOp(depth_control.zfunc);
  depth.stencilTestEnable = depth_control.stencil_enable;
  depth.front = {VkStencilOp(depth_control.stencilfail), VkStencilOp(depth_control.stencilzpass),
                 VkStencilOp(depth_control.stencilzfail), VkCompareOp(depth_control.stencilfunc), 0, 0, 0};
  depth.back = depth.front;
  if (depth_control.backface_enable) {
    depth.back = {VkStencilOp(depth_control.stencilfail_bf), VkStencilOp(depth_control.stencilzpass_bf),
                  VkStencilOp(depth_control.stencilzfail_bf), VkCompareOp(depth_control.stencilfunc_bf), 0, 0, 0};
  }
  constexpr VkBlendFactor kFactors[] = {VK_BLEND_FACTOR_ZERO,
                                        VK_BLEND_FACTOR_ONE,
                                        VK_BLEND_FACTOR_SRC_COLOR,
                                        VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
                                        VK_BLEND_FACTOR_DST_COLOR,
                                        VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
                                        VK_BLEND_FACTOR_SRC_ALPHA,
                                        VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
                                        VK_BLEND_FACTOR_DST_ALPHA,
                                        VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
                                        VK_BLEND_FACTOR_CONSTANT_COLOR,
                                        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
                                        VK_BLEND_FACTOR_CONSTANT_ALPHA,
                                        VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
                                        VK_BLEND_FACTOR_SRC_ALPHA_SATURATE};
  constexpr VkBlendOp kOperations[8] = {VK_BLEND_OP_ADD, VK_BLEND_OP_SUBTRACT, VK_BLEND_OP_MIN, VK_BLEND_OP_MAX,
                                        VK_BLEND_OP_REVERSE_SUBTRACT, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD, VK_BLEND_OP_ADD};
  xenos::reg::RB_BLENDCONTROL blend_control;
  blend_control.value = key.blend;
  VkPipelineColorBlendAttachmentState attachment{};
  attachment.blendEnable = key.blend != draw_state::kBlendControlNoBlend;
  attachment.srcColorBlendFactor = kFactors[u32(GetColorBlendFactor(blend_control.color_srcblend))];
  attachment.dstColorBlendFactor = kFactors[u32(GetColorBlendFactor(blend_control.color_destblend))];
  attachment.colorBlendOp = kOperations[u32(blend_control.color_comb_fcn) & 7];
  attachment.srcAlphaBlendFactor = kFactors[u32(GetAlphaBlendFactor(blend_control.alpha_srcblend))];
  attachment.dstAlphaBlendFactor = kFactors[u32(GetAlphaBlendFactor(blend_control.alpha_destblend))];
  attachment.alphaBlendOp = kOperations[u32(blend_control.alpha_comb_fcn) & 7];
  attachment.colorWriteMask = key.color_mask;
  VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
  blend.attachmentCount = key.color_format != 0;
  blend.pAttachments = &attachment;
  constexpr VkDynamicState kDynamic[] = {
      VK_DYNAMIC_STATE_VIEWPORT,           VK_DYNAMIC_STATE_SCISSOR,
      VK_DYNAMIC_STATE_DEPTH_BIAS,         VK_DYNAMIC_STATE_BLEND_CONSTANTS,
      VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
      VK_DYNAMIC_STATE_STENCIL_REFERENCE};
  VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dynamic.dynamicStateCount = u32(std::size(kDynamic));
  dynamic.pDynamicStates = kDynamic;
  VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
  info.stageCount = key.pixel ? 2 : 1;
  info.pStages = stages.data();
  info.pVertexInputState = &input;
  info.pInputAssemblyState = &assembly;
  info.pViewportState = &viewport;
  info.pRasterizationState = &raster;
  info.pMultisampleState = &multisample;
  info.pDepthStencilState = &depth;
  info.pColorBlendState = &blend;
  info.pDynamicState = &dynamic;
  info.layout = layout;
  info.renderPass = pass;
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  VkPipeline pipeline = VK_NULL_HANDLE;
  const VkResult result = device->GetFunctions().vkCreateGraphicsPipelines(
      device->GetDevice(), processor_.pipeline_cache_->GetDriverCache(), 1, &info, nullptr, &pipeline);
  if (result != VK_SUCCESS) {
    pipeline = VK_NULL_HANDLE;
    REXGPU_ERROR("Native: pipeline of programs {} and {} failed ({})", key.vertex->index,
                 key.pixel ? i32(key.pixel->index) : -1, i32(result));
  }
  return pipeline;
}

VkDescriptorSet NativeRenderer::AllocateTextureSet(VkDescriptorSetLayout layout) {
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  const VulkanDevice::Functions& dfn = device->GetFunctions();
  FramePools& frame = frame_pools_[processor_.GetCurrentFrame() % frame_pools_.size()];
  for (u32 attempt = 0; attempt < 2; ++attempt) {
    if (frame.current == frame.pools.size()) {
      const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 16384};
      VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
      info.maxSets = 4096;
      info.poolSizeCount = 1;
      info.pPoolSizes = &size;
      VkDescriptorPool pool;
      if (dfn.vkCreateDescriptorPool(device->GetDevice(), &info, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
      frame.pools.push_back(pool);
    }
    VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    info.descriptorPool = frame.pools[frame.current];
    info.descriptorSetCount = 1;
    info.pSetLayouts = &layout;
    VkDescriptorSet set;
    if (dfn.vkAllocateDescriptorSets(device->GetDevice(), &info, &set) == VK_SUCCESS) return set;
    ++frame.current;
  }
  return VK_NULL_HANDLE;
}

VkDescriptorSet NativeRenderer::GetTextureSet(const Layout& layout, const Program& vertex, const Bound& vertex_bound,
                                              const Program* pixel, const Bound* pixel_bound, u32 mask) {
  const xenos::RegisterFile& regs = *processor_.register_file_;
  std::array<VkDescriptorImageInfo, kAllTextures> images;
  std::array<VkWriteDescriptorSet, kAllTextures> writes;
  u32 count = 0;
  u32 done = 0;
  const auto add = [&](const Program& program, const Bound& bound) {
    for (const auto& [constant, kind] : program.textures) {
      if (done >> constant & 1) continue;
      done |= 1u << constant;
      const u32 guest = (kind & 0xFF) == 4 ? kind >> 8 : constant;
      const xenos::TextureFetch fetch = regs.GetTextureFetch(guest);
      VulkanShader::SamplerBinding binding = bound.samplers[guest];
      binding.fetch_constant = guest;
      bool overflown;
      auto parameters = processor_.texture_cache_->GetSamplerParameters(binding);
      parameters.lod_bias = fetch.lod_bias >> 1;
      if (fetch.lod_bias && First("lod bias", u64(program.index) << 16 | u16(fetch.lod_bias))) {
        REXGPU_INFO("Native: lod bias {} program {} texture {}", f32(fetch.lod_bias) / 32.0f, program.index, constant);
      }
      VkSampler sampler = processor_.texture_cache_->UseSampler(parameters, overflown);
      if (sampler == VK_NULL_HANDLE) sampler = copy_sampler_;
      VkImageView view = VK_NULL_HANDLE;
      if (Image* const resolved = FindResolved(constant, kind)) {
        view = GetView(*resolved, GetHostSwizzle(fetch.swizzle));
      } else {
        const u8 signs = xenos::SwizzleSigns(fetch);
        const bool gamma = (signs & signs >> 1 & 0x55) != 0;
        if ((gamma || (xenos::HasSignedComponent(signs) && signs != 0x55)) && First("signs", signs)) {
          REXGPU_WARN("Native: texture signs {:02X} not handled, program {}", signs, program.index);
        }
        constexpr xenos::FetchOpDimension kDimensions[] = {
            xenos::FetchOpDimension::k2D, xenos::FetchOpDimension::k2D, xenos::FetchOpDimension::k3DOrStacked,
            xenos::FetchOpDimension::kCube};
        if (kind < 4) {
          view = processor_.texture_cache_->GetActiveBindingOrNullImageView(constant, kDimensions[kind],
                                                                            xenos::HasSignedComponent(signs));
        }
        if (view == VK_NULL_HANDLE) {
          view = GetView(*blank_, 0x688);
          if (First("missing texture", u64(program.index) << 8 | constant)) {
            REXGPU_WARN("Native: program {} texture {} missing: {:08X} {:08X} {:08X} {:08X}", program.index, constant,
                        fetch.dword_0, fetch.dword_1, fetch.dword_2, fetch.dword_5);
          }
        }
      }
      images[count] = {sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
      writes[count] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
      writes[count].dstBinding = constant;
      writes[count].descriptorCount = 1;
      writes[count].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      writes[count].pImageInfo = &images[count];
      ++count;
    }
  };
  add(vertex, vertex_bound);
  if (pixel) add(*pixel, *pixel_bound);

  std::string key(reinterpret_cast<const char*>(&mask), sizeof(mask));
  key.append(reinterpret_cast<const char*>(images.data()), count * sizeof(images[0]));
  auto& sets = frame_pools_[processor_.GetCurrentFrame() % frame_pools_.size()].sets;
  const auto [entry, inserted] = sets.try_emplace(std::move(key), VK_NULL_HANDLE);
  if (inserted) {
    entry->second = AllocateTextureSet(layout.textures);
    if (entry->second == VK_NULL_HANDLE) return VK_NULL_HANDLE;
    for (u32 i = 0; i < count; ++i) writes[i].dstSet = entry->second;
    const VulkanDevice* const device = processor_.GetVulkanDevice();
    device->GetFunctions().vkUpdateDescriptorSets(device->GetDevice(), count, writes.data(), 0, nullptr);
  }
  return entry->second;
}

VkDescriptorSet NativeRenderer::GetConstantSet(const std::array<VkBuffer, 3>& buffers) {
  VkDescriptorSet& set = constant_sets_[buffers];
  if (set != VK_NULL_HANDLE) return set;
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  const VulkanDevice::Functions& dfn = device->GetFunctions();
  VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  info.descriptorPool = fixed_pool_;
  info.descriptorSetCount = 1;
  info.pSetLayouts = &constants_layout_;
  if (dfn.vkAllocateDescriptorSets(device->GetDevice(), &info, &set) != VK_SUCCESS) {
    REXGPU_ERROR("Native: out of constant descriptor sets");
    return set = VK_NULL_HANDLE;
  }
  std::array<VkDescriptorBufferInfo, 3> infos;
  std::array<VkWriteDescriptorSet, 3> writes{};
  for (u32 i = 0; i < 3; ++i) {
    infos[i] = {buffers[i], 0, i < 2 ? VkDeviceSize(4096) : VkDeviceSize(sizeof(Common))};
    writes[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    writes[i].dstSet = set;
    writes[i].dstBinding = i;
    writes[i].descriptorCount = 1;
    writes[i].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    writes[i].pBufferInfo = &infos[i];
  }
  dfn.vkUpdateDescriptorSets(device->GetDevice(), 3, writes.data(), 0, nullptr);
  return set;
}

bool NativeRenderer::UploadConstants(const Program& vertex, const Program* pixel,
                                     const draw_state::HostViewport& viewport, const std::array<u32, 4>& stream_rest,
                                     u32 quarters) {
  const xenos::RegisterFile& regs = *processor_.register_file_;
  const size_t alignment = processor_.GetVulkanDevice()->GetProperties().minUniformBufferOffsetAlignment;
  const auto upload = [&](u32 slot, const void* data, size_t size, size_t block) {
    VkDeviceSize offset;
    u8* const mapping = processor_.uniform_buffer_pool_->Request(processor_.GetCurrentFrame(), block, alignment,
                                                                 constant_buffers_[slot], offset);
    if (!mapping) return false;
    std::memcpy(mapping, data, size);
    constant_offsets_[slot] = u32(offset);
    return true;
  };
  if (constants_frame_ != processor_.GetCurrentFrame()) {
    constants_frame_ = processor_.GetCurrentFrame();
    uploaded_constants_ = {};
    common_[0] = 0x7FC00000;  // Never equal to a viewport scale.
    if (!upload(0, &regs.values[0x4000], 16, 4096) || !upload(1, &regs.values[0x4400], 16, 4096)) return false;
  }
  // All constants count as used, so that every constant write clears the bits below.
  std::memset(processor_.current_float_constant_map_vertex_, 0xFF, sizeof(processor_.current_float_constant_map_vertex_));
  std::memset(processor_.current_float_constant_map_pixel_, 0xFF, sizeof(processor_.current_float_constant_map_pixel_));
  const auto constants = [&](u32 slot, const Program* program, u32 bit) {
    u32& up_to_date = processor_.current_constant_buffers_up_to_date_;
    if (!(up_to_date >> bit & 1)) uploaded_constants_[slot] = 0;
    if (!program || uploaded_constants_[slot] >= program->constant_count) return true;
    if (!upload(slot, &regs.values[0x4000 + slot * 0x400], program->constant_count * 16, 4096)) return false;
    uploaded_constants_[slot] = program->constant_count;
    up_to_date |= 1u << bit;
    return true;
  };
  if (!constants(0, &vertex, SPIRVShaderTranslator::kConstantBufferFloatVertex) ||
      !constants(1, pixel, SPIRVShaderTranslator::kConstantBufferFloatPixel)) {
    return false;
  }
  Common common{};
  common.screen[0] = viewport.ndc_scale[0];
  common.screen[1] = viewport.ndc_scale[1];
  common.screen[2] = viewport.ndc_offset[0];
  common.screen[3] = viewport.ndc_offset[1];
  std::memcpy(common.bools, &regs.values[0x4900], sizeof(common.bools) + sizeof(common.loops));
  common.alpha = std::bit_cast<f32>(u32(regs.values[0x210E]));
  common.target_scale = f32(quarters) / 4;
  common.texture_scale = f32(quarters_) / 4;
  common.scaled_textures = scaled_textures_;
  std::memcpy(common.rest, stream_rest.data(), sizeof(common.rest));
  common.depth[0] = viewport.ndc_scale[2];
  common.depth[1] = viewport.ndc_offset[2];
  std::memcpy(common.textures, texture_adjust_.data(), sizeof(common.textures));
  // A plane of zeros cuts nothing. Bits 0 to 5 enable the planes, bit 16 turns clipping off.
  const u32 clip = regs.values[std::to_underlying(Register::PA_CL_CLIP_CNTL)];
  for (u32 i = 0; i < 6 && !(clip & 0x10000); ++i) {
    if (clip >> i & 1) {
      std::memcpy(common.clip_planes[i], &regs.values[std::to_underlying(Register::PA_CL_UCP_0_X) + i * 4], 16);
    }
  }
  if (clip & 63 && !(clip & 0x10000) && vertex.index != 207 && vertex.index != 216 && First("clip planes", vertex.index)) {
    REXGPU_ERROR("Native: clip planes {:X} not handled by vertex shader {}", clip & 63, vertex.index);
  }
  if (std::memcmp(common_.data(), &common, sizeof(common)) != 0) {
    if (!upload(2, &common, sizeof(common), sizeof(common))) return false;
    std::memcpy(common_.data(), &common, sizeof(common));
  }
  return true;
}

bool NativeRenderer::ExpandRectangles(const Bound& bound, u32 count, VertexStreams& streams) {
  const xenos::RegisterFile& regs = *processor_.register_file_;
  const u32 first = regs.values[0x2102] & 0xFFFFFF;
  std::vector<u32> corner(count / 3, 1);
  for (u32 b = 0; b < bound.constants.size(); ++b) {
    const xenos::VertexFetch fetch = regs.GetVertexFetch(bound.constants[b]);
    const u32 stride = bound.strides[b];
    const u32 words = count * stride;
    const u32* const source = words ? GetPhysicalForRead<u32>(processor_.physical_memory_,
                                                              (fetch.address + first * stride) * 4, words * 4)
                                    : nullptr;
    VkDeviceSize offset;
    u32* dest = source ? reinterpret_cast<u32*>(processor_.uniform_buffer_pool_->Request(
                             processor_.GetCurrentFrame(), words * 8, 16, streams.buffers[b], offset))
                       : nullptr;
    if (!dest) return false;
    streams.offsets[b] = offset;
    for (u32 r = 0; r < count / 3; ++r) {
      std::array<std::vector<u32>, 4> vertices;
      for (u32 v = 0; v < 3; ++v) {
        for (u32 w = 0; w < stride; ++w) {
          vertices[v].push_back(xenos::GPUSwap(u32(source[(r * 3 + v) * stride + w]), fetch.endian));
        }
      }
      const auto value = [&](u32 v, u32 w) { return std::bit_cast<f32>(vertices[v][w]); };
      if (!b && stride >= 2) {
        // The corner faces the longest edge. The position comes first in every declaration of the game.
        f32 longest = -1.0f;
        for (u32 v = 0; v < 3; ++v) {
          const u32 p = (v + 1) % 3, q = (v + 2) % 3;
          const f32 edge = std::hypot(value(p, 0) - value(q, 0), value(p, 1) - value(q, 1));
          if (edge > longest) {
            longest = edge;
            corner[r] = v;
          }
        }
      }
      const u32 c = corner[r], p = (c + 1) % 3, q = (c + 2) % 3;
      for (u32 w = 0; w < stride; ++w) {
        const u32 vp = vertices[p][w], vq = vertices[q][w], vc = vertices[c][w];
        vertices[3].push_back(vp == vc ? vq : vq == vc ? vp : std::bit_cast<u32>(value(p, w) + value(q, w) - value(c, w)));
      }
      for (u32 v : {c, p, q, 3u, q, p}) {
        std::memcpy(dest, vertices[v].data(), stride * 4);
        dest += stride;
      }
    }
  }
  return true;
}

void NativeRenderer::ApplyScale() {
  const u32 wanted = u32(processor_.GetXenosSettings().native_scale.Get());
  if (wanted == quarters_) return;
  if (!processor_.AwaitAllQueueOperationsCompletion()) return;
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  for (auto& [key, framebuffer] : framebuffers_) {
    device->GetFunctions().vkDestroyFramebuffer(device->GetDevice(), framebuffer.framebuffer, nullptr);
  }
  framebuffers_.clear();
  processor_.current_framebuffer_ = nullptr;
  pass_color_ = pass_depth_ = nullptr;
  // Pictures that keep their size stay: the game may draw them only once.
  const auto resized = [](const Image& image) { return image.width >= 512 || image.quarters != 4; };
  std::erase_if(latest_, [&](const auto& entry) { return resized(*entry.second); });
  const auto drop = [&](auto& images) {
    std::erase_if(images, [&](auto& entry) {
      if (!entry.second || !resized(*entry.second)) return false;
      DestroyImage(*entry.second);
      return true;
    });
  };
  for (auto& [image, slots] : read_backs_) {
    for (ReadBackSlot& slot : slots) {
      device->GetFunctions().vkDestroyBuffer(device->GetDevice(), slot.buffer, nullptr);
      device->GetFunctions().vkFreeMemory(device->GetDevice(), slot.memory, nullptr);
    }
  }
  read_backs_.clear();
  drop(targets_);
  drop(resolved_);
  quarters_ = wanted;
  processor_.render_target_cache_->SetHostScaleQuarters(wanted, wanted);
  REXGPU_INFO("Native: resolution {}x{}", 1280 * wanted / 4, 720 * wanted / 4);
}

bool NativeRenderer::BeginDrawing() {
  if (pool_frame_ != processor_.GetCurrentFrame()) ApplyScale();
  if (!processor_.BeginSubmission(true)) return false;
  if (pool_frame_ != processor_.GetCurrentFrame()) {
    // The frame that used these sets is complete: BeginSubmission waited for it.
    pool_frame_ = processor_.GetCurrentFrame();
    pipeline_wait_left_ = kPipelineWait;
    if (pipeline_blocked_ > std::chrono::milliseconds(15)) {
      REXGPU_INFO("Native: frame held {:.0f} ms by {} new pipelines",
                  std::chrono::duration<f64, std::milli>(pipeline_blocked_).count(), pipelines_blocked_);
    }
    pipeline_blocked_ = {};
    pipelines_blocked_ = 0;
    FramePools& frame = frame_pools_[pool_frame_ % frame_pools_.size()];
    const VulkanDevice* const device = processor_.GetVulkanDevice();
    for (VkDescriptorPool pool : frame.pools) device->GetFunctions().vkResetDescriptorPool(device->GetDevice(), pool, 0);
    frame.current = 0;
    frame.sets.clear();
  }
  return true;
}

bool NativeRenderer::Dropped(u32 place) {
  // Every draw left out is named once in the log, with its place in Draw().
  auto* const vertex = static_cast<VulkanShader*>(processor_.GetActiveVertexShader());
  const Bound* const bound = vertex ? GetBound(*vertex) : nullptr;
  const u32 index = bound && !bound->programs.empty() ? bound->programs[0]->index : 0;
  const u32 mode = processor_.register_file_->values[0x2208], target = processor_.register_file_->values[0x2000];
  if (First("dropped", u64(place) << 48 | u64(mode & 7) << 32 | index)) {
    REXGPU_INFO("Native: draw dropped at {}, vs{} mode {} surface {:08X}", place, index, mode & 7, target);
  }
  return true;
}

bool NativeRenderer::Draw() {
  xenos::RegisterFile& regs = *processor_.register_file_;
  // Command buffers recorded by the game keep the scissor of the first of the two tiles.
  u32& scissor_end = regs.values[std::to_underlying(Register::PA_SC_WINDOW_SCISSOR_BR)];
  if (scissor_end == (484u << 16 | 1280)) scissor_end = 720u << 16 | 1280;
  const auto edram_mode = regs.Get<xenos::reg::RB_MODECONTROL>().edram_mode;
  if (edram_mode == xenos::EDRAMMode::kCopy) return Copy();
  const u32 surface_info = regs.values[0x2000];
  if (!(surface_info & 0x3FFF)) return true;

  auto* const vertex_shader = static_cast<VulkanShader*>(processor_.GetActiveVertexShader());
  if (!vertex_shader) return Dropped(1);
  processor_.pipeline_cache_->AnalyzeShaderUCode(*vertex_shader);
  const bool polygonal = draw_state::IsPrimitivePolygonal(regs);
  if (!draw_state::IsRasterizationPotentiallyDone(regs, polygonal) ||
      !draw_state::IsRasterizationDone(regs, polygonal, false)) {
    return Dropped(2);
  }
  VulkanShader* pixel_shader = nullptr;
  if (edram_mode == xenos::EDRAMMode::kColorDepth) {
    pixel_shader = static_cast<VulkanShader*>(processor_.GetActivePixelShader());
    if (pixel_shader) {
      processor_.pipeline_cache_->AnalyzeShaderUCode(*pixel_shader);
      if (!draw_state::IsPixelShaderNeededWithRasterization(*pixel_shader, regs)) pixel_shader = nullptr;
    }
  }
  const Bound* const vertex_bound = GetBound(*vertex_shader);
  const Bound* const pixel_bound = pixel_shader ? GetBound(*pixel_shader) : nullptr;
  Program* const vertex = SelectProgram(*vertex_bound);
  Program* const pixel = pixel_bound ? SelectProgram(*pixel_bound) : nullptr;
  if (!vertex || (pixel_shader && !pixel) || vertex_bound->constants.size() > 16) return Dropped(3);

  // Primitives.
  const auto initiator = regs.Get<xenos::reg::VGT_DRAW_INITIATOR>();
  u32 count = initiator.num_indices;
  const bool indexed = initiator.source_select == xenos::SourceSelect::kDMA;
  bool quads = false, fan = false, rectangles = false;
  u32 topology;
  switch (initiator.prim_type) {
    case xenos::PrimitiveType::kLineList:
      topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
      break;
    case xenos::PrimitiveType::kLineStrip:
      topology = VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
      break;
    case xenos::PrimitiveType::kTriangleList:
      topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      break;
    case xenos::PrimitiveType::kTriangleStrip:
      topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
      break;
    case xenos::PrimitiveType::kTriangleFan:
      topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      fan = true;
      break;
    case xenos::PrimitiveType::kQuadList:
      topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      quads = true;
      break;
    case xenos::PrimitiveType::kRectangleList:
      topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
      rectangles = true;
      break;
    default:
      if (First("primitive", u64(initiator.prim_type) << 32 | vertex->index)) {
        REXGPU_WARN("Native: primitive {} of {} vertices skipped, program {}", u32(initiator.prim_type), count,
                    vertex->index);
      }
      return Dropped(4);
  }
  if (!count) return Dropped(5);
  if (indexed && (fan || rectangles)) {
    if (First("indexed", u32(initiator.prim_type))) {
      REXGPU_ERROR("Native: indexed primitive {} skipped", u32(initiator.prim_type));
    }
    return Dropped(6);
  }

  if (!BeginDrawing()) return false;

  // Textures. Copies of render targets are already images.
  u32 texture_mask = 0, cache_mask = 0;
  bool adjust = false;
  texture_adjust_ = {};
  scaled_textures_ = 0;
  for (const Program* program : {vertex, pixel}) {
    if (!program) continue;
    for (const auto& [constant, kind] : program->textures) {
      texture_mask |= 1u << constant;
      const xenos::TextureFetch fetch = regs.GetTextureFetch(constant);
      const u32 signs = kind < 4 ? xenos::SwizzleSigns(fetch) : 0;
      const u32 value = kind < 4 ? signs | (u32(fetch.exp_adjust) & 63) << 8 : 0;
      if (value & 0x3FAA) {
        adjust = true;
        texture_adjust_[constant / 2] |= (value << (constant % 2 * 16));
      }
      if (Image* const resolved = FindResolved(constant, kind)) {
        Transition(*resolved, true);
        if (resolved->quarters != 4) scaled_textures_ |= 1u << constant;
      } else if (kind < 4) {
        cache_mask |= 1u << constant;
      }
    }
  }
  if (cache_mask) processor_.texture_cache_->RequestTextures(cache_mask);
  if (blank_->layout == VK_IMAGE_LAYOUT_UNDEFINED) {
    EnterPass(blank_.get(), nullptr);
    Transition(*blank_, true);
  }

  // Vertices.
  VertexStreams streams{};
  std::array<std::pair<u32, u32>, 16> ranges;
  u32 range_count = 0;
  std::array<u32, 4> stream_rest{};
  std::array<u32, 4> stream_offsets{};
  const u32 stream_count = u32(vertex_bound->constants.size());
  const bool attributes = !vertex->attributes.empty();
  if (rectangles && attributes) {
    if (!ExpandRectangles(*vertex_bound, count - count % 3, streams)) return Dropped(7);
    count = count / 3 * 6;
  } else {
    const u32 alignment =
        u32(std::max<VkDeviceSize>(processor_.GetVulkanDevice()->GetProperties().minStorageBufferOffsetAlignment, 4));
    for (u32 i = 0; i < stream_count; ++i) {
      const xenos::VertexFetch fetch = regs.GetVertexFetch(vertex_bound->constants[i]);
      const u32 address = fetch.address * 4 & 0x1FFFFFFF;
      if (fetch.endian != xenos::Endian::k8in32 && First("vertex endian", u32(fetch.endian))) {
        REXGPU_ERROR("Native: vertex endian {} not handled", u32(fetch.endian));
      }
      ranges[range_count++] = {address, fetch.size * 4};
      streams.buffers[i] = vertex_memory_->GetBuffer();
      streams.offsets[i] = address;
      if (i < kStreamCount) {
        stream_offsets[i] = address & ~(alignment - 1);
        stream_rest[i] = (address - stream_offsets[i]) / 4;
      }
    }
    if (!vertex_memory_->RequestRanges(ranges.data(), range_count, true)) return Dropped(8);
  }

  // Indices.
  VkBuffer index_buffer = VK_NULL_HANDLE;
  VkIndexType index_type = VK_INDEX_TYPE_UINT16;
  u32 first_index = 0;
  VulkanSharedMemory* index_memory = nullptr;
  std::pair<u32, u32> index_range{};
  bool restart = false;
  const u32 index_offset = regs.values[0x2102] & 0xFFFFFF;
  if (indexed && quads) {
    // Expanded here: Vulkan has no quads.
    const bool wide = initiator.index_size == xenos::IndexFormat::kInt32;
    const u32 size = wide ? 4 : 2;
    count = count / 4 * 4;
    const u8* const source = GetPhysicalForRead<u8>(
        processor_.physical_memory_, regs[std::to_underlying(Register::VGT_DMA_BASE)] & 0x1FFFFFFF & ~(size - 1),
        count * size);
    VkDeviceSize offset;
    u32* dest = source && count ? reinterpret_cast<u32*>(processor_.uniform_buffer_pool_->Request(
                                      processor_.GetCurrentFrame(), count * 6, 4, index_buffer, offset))
                                : nullptr;
    if (!dest) return Dropped(9);
    for (u32 i = 0; i < count; i += 4) {
      for (u32 k : {0u, 1u, 2u, 0u, 2u, 3u}) {
        const u8* const index = source + (i + k) * size;
        // Big endian indices, the only ones the game uses.
        *dest++ = wide ? u32(index[1]) << 16 | u32(index[2]) << 8 | index[3] : u32(index[0]) << 8 | index[1];
      }
    }
    index_type = VK_INDEX_TYPE_UINT32;
    first_index = u32(offset / 4);
    count = count / 4 * 6;
  } else if (indexed) {
    const bool wide = initiator.index_size == xenos::IndexFormat::kInt32;
    index_memory = wide ? vertex_memory_.get() : index_memory_.get();
    index_type = wide ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
    const u32 size = wide ? 4 : 2;
    index_range.first = regs[std::to_underlying(Register::VGT_DMA_BASE)] & 0x1FFFFFFF & ~(size - 1);
    index_range.second = count * size;
    first_index = index_range.first / size;
    index_buffer = index_memory->GetBuffer();
    if (!index_memory->RequestRange(index_range.first, index_range.second, true)) return Dropped(10);
    restart = regs.Get<xenos::reg::PA_SU_SC_MODE_CNTL>().multi_prim_ib_ena &&
              (topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP);
    const u32 reset = regs[std::to_underlying(Register::VGT_MULTI_PRIM_IB_RESET_INDX)];
    if (restart && (reset & 0xFFFF) != 0xFFFF && First("reset", reset)) {
      REXGPU_ERROR("Native: strip reset index {:X} not handled", reset);
    }
  } else if (quads || fan) {
    if (count > (quads ? kQuadCount * 4 : kFanCount)) return Dropped(11);
    index_buffer = strip_buffer_;
    first_index = quads ? 0 : kQuadCount * 6;
    count = quads ? count / 4 * 6 : (std::max(count, 2u) - 2) * 3;
    if (!count) return Dropped(12);
  }

  // Render targets.
  const auto depth_control = draw_state::GetNormalizedDepthControl(regs);
  const u32 color_mask =
      pixel_shader ? draw_state::GetNormalizedColorMask(regs, pixel_shader->GetWritesColorTargets()) : 0;
  if (color_mask & ~15u && First("targets", color_mask)) {
    REXGPU_ERROR("Native: more than one render target, mask {:X}", color_mask);
  }
  const u32 color_info = regs.values[0x2001];
  if ((color_info >> 20 & 63) && First("bias", color_info)) {
    REXGPU_ERROR("Native: render target exponent bias not handled, {:08X}", color_info);
  }
  Image* color = color_mask & 15 ? &GetTarget(false, surface_info, color_info) : nullptr;
  Image* depth = depth_control.z_enable || depth_control.stencil_enable
                     ? &GetTarget(true, surface_info, regs.values[0x2002])
                     : nullptr;
  if (!color && !depth) return Dropped(13);
  // The open pass goes on when it holds the targets needed.
  if (processor_.in_render_pass_ && (!color || color == pass_color_) && (!depth || depth == pass_depth_)) {
    const Image& kept = color ? *color : *depth;
    if (!color && pass_color_ && pass_color_->width == kept.width) color = pass_color_;
    if (!depth && pass_depth_ && pass_depth_->width == kept.width) depth = pass_depth_;
  }

  // Pipeline.
  const auto mode = regs.Get<xenos::reg::PA_SU_SC_MODE_CNTL>();
  const auto color_control = regs.Get<xenos::reg::RB_COLORCONTROL>();
  PipelineKey key;
  std::memset(&key, 0, sizeof(key));
  key.vertex_bound = vertex_bound;
  key.vertex = vertex;
  key.pixel = pixel;
  key.depth_control = depth_control.value;
  if (!depth_control.z_enable) key.depth_control &= ~0x74u;
  key.blend = color ? regs.values[0x2201] & draw_state::kBlendControlFactorsOpsMask : draw_state::kBlendControlNoBlend;
  key.color_mask = color_mask & 15;
  if (polygonal) key.raster = u32(mode.cull_front) | u32(mode.cull_back) << 1 | u32(mode.face) << 2;
  if (regs.Get<xenos::reg::PA_CL_CLIP_CNTL>().clip_disable) key.raster |= 8;
  if (color_control.alpha_to_mask_enable && pixel) key.raster |= 16;
  key.topology = topology | u32(restart) << 4;
  key.alpha_function = color_control.alpha_test_enable ? u32(color_control.alpha_func) : 7;
  key.color_format = color ? u32(color->format) : 0;
  key.samples = color ? color->samples : depth->samples;
  key.has_depth = depth != nullptr;
  key.adjust = adjust;
  const Layout& layout = GetLayout(texture_mask);
  // Small pictures may be drawn once and kept, so none of their draws can be skipped. The scene (1280), its half size
  // copy (640), the shadows (1040) and the smoke and fire (560) are drawn again every frame: there a new pipeline must not hold
  // the game, or every explosion with effects not seen before stops it for a moment.
  const u32 pitch = surface_info & 0x3FFF;
  const bool every_frame = pitch == 1280 || pitch == 640 || pitch == 1040 || pitch == 560;
  const VkPipeline pipeline = GetPipeline(key, layout, !every_frame);
  if (pipeline == VK_NULL_HANDLE) return Dropped(14);

  const VulkanDevice::Properties& properties = processor_.GetVulkanDevice()->GetProperties();
  draw_state::HostViewport viewport;
  const u32 quarters = color ? color->quarters : depth->quarters;
  processor_.host_viewport_cache_.GetAtHostScale(
      processor_.GetXenosSettings(), regs, quarters, quarters, false, properties.maxViewportDimensions[0],
      properties.maxViewportDimensions[1], true, depth_control, false, false,
      pixel_shader && pixel_shader->IsDepthWritten(), viewport);
  if (!UploadConstants(*vertex, pixel, viewport, stream_rest, quarters)) return false;
  const std::array<VkDescriptorSet, 3> sets = {
      GetConstantSet(constant_buffers_), GetTextureSet(layout, *vertex, *vertex_bound, pixel, pixel_bound, texture_mask),
      streams_set_};
  if (sets[0] == VK_NULL_HANDLE || sets[1] == VK_NULL_HANDLE) return Dropped(15);

  vertex_memory_->Use(VulkanSharedMemory::Usage::kRead);
  if (index_memory == index_memory_.get()) index_memory_->Use(VulkanSharedMemory::Usage::kRead);
  EnterPass(color, depth);
  for (u32 i = 0; i < range_count; ++i) vertex_memory_->MarkUsedInRenderPass(ranges[i].first, ranges[i].second);
  if (index_memory) index_memory->MarkUsedInRenderPass(index_range.first, index_range.second);

  DeferredCommandBuffer& commands = processor_.deferred_command_buffer_;
  if (bound_submission_ != processor_.GetCurrentSubmission()) {
    bound_submission_ = processor_.GetCurrentSubmission();
    bound_pipeline_ = VK_NULL_HANDLE;
    bound_layout_ = VK_NULL_HANDLE;
    bound_stream_count_ = 0;
    bound_index_ = {};
  }
  if (bound_pipeline_ != pipeline) {
    commands.CmdVkBindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    bound_pipeline_ = pipeline;
    processor_.current_guest_graphics_pipeline_ = VK_NULL_HANDLE;
    processor_.current_external_graphics_pipeline_ = VK_NULL_HANDLE;
  }
  // The scissor takes the scale from there; queries count samples of screen-sized targets.
  processor_.render_target_cache_->SetHostScaleQuarters(quarters, quarters);
  processor_.UpdateDynamicState(viewport, polygonal, depth_control);
  processor_.render_target_cache_->SetHostScaleQuarters(quarters_, quarters_);
  const std::array<u32, 7> offsets = {constant_offsets_[0], constant_offsets_[1], constant_offsets_[2],
                                      stream_offsets[0],    stream_offsets[1],    stream_offsets[2],
                                      stream_offsets[3]};
  if (bound_layout_ != layout.pipeline || bound_sets_ != sets || bound_offsets_ != offsets) {
    commands.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, layout.pipeline, 0, 3, sets.data(),
                                     u32(offsets.size()), offsets.data());
    bound_layout_ = layout.pipeline;
    bound_sets_ = sets;
    bound_offsets_ = offsets;
  }
  if (attributes && stream_count &&
      (bound_stream_count_ < stream_count || bound_streams_.buffers != streams.buffers ||
       bound_streams_.offsets != streams.offsets)) {
    commands.CmdVkBindVertexBuffers(0, stream_count, streams.buffers.data(), streams.offsets.data());
    bound_streams_ = streams;
    bound_stream_count_ = stream_count;
  }
  processor_.OpenHostOcclusionQuery();
  const i32 vertex_offset = rectangles && attributes ? 0 : i32(index_offset << 8) >> 8;
  if (index_buffer != VK_NULL_HANDLE) {
    if (bound_index_ != std::pair{index_buffer, u32(index_type)}) {
      commands.CmdVkBindIndexBuffer(index_buffer, 0, index_type);
      bound_index_ = {index_buffer, u32(index_type)};
    }
    commands.CmdVkDrawIndexed(count, 1, first_index, vertex_offset, 0);
  } else {
    commands.CmdVkDraw(count, 1, u32(vertex_offset), 0);
  }
  return true;
}

VkPipeline NativeRenderer::GetCopyPipeline(VkFormat format, VkSampleCountFlagBits samples, bool depth) {
  VkPipeline& pipeline = copy_pipelines_[{u32(format), u32(samples), u32(depth)}];
  if (pipeline != VK_NULL_HANDLE) return pipeline;
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  const VulkanDevice::Functions& dfn = device->GetFunctions();
  const auto compile = [&](VkShaderStageFlagBits stage, std::string_view source) -> VkShaderModule {
    std::vector<u32> code;
    std::string error;
    if (!processor_.CompileGLSLToSPIRV(stage, source, code, error)) {
      REXGPU_ERROR("Native: copy shader: {}", error);
      return VK_NULL_HANDLE;
    }
    return objects::CreateShaderModule(device, code.data(), code.size() * 4);
  };
  const std::string fragment = GetCopyFragment(samples);
  const VkShaderModule modules[] = {compile(VK_SHADER_STAGE_VERTEX_BIT, kCopyVertex),
                                    compile(VK_SHADER_STAGE_FRAGMENT_BIT, fragment)};
  if (modules[0] != VK_NULL_HANDLE && modules[1] != VK_NULL_HANDLE) {
    const VkPipelineShaderStageCreateInfo stages[] = {
        objects::BuildShaderStage(VK_SHADER_STAGE_VERTEX_BIT, modules[0]),
        objects::BuildShaderStage(VK_SHADER_STAGE_FRAGMENT_BIT, modules[1])};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1.0f;
    const VkPipelineMultisampleStateCreateInfo multisample = objects::BuildMultisampleState(VK_SAMPLE_COUNT_1_BIT);
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &attachment;
    constexpr VkDynamicState kDynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = kDynamic;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewport;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.pDynamicState = &dynamic;
    info.layout = copy_pipeline_layout_;
    info.renderPass = GetRenderPass(format, VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT, 0);
    if (dfn.vkCreateGraphicsPipelines(device->GetDevice(), VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) != VK_SUCCESS) {
      pipeline = VK_NULL_HANDLE;
    }
  }
  for (VkShaderModule module : modules) dfn.vkDestroyShaderModule(device->GetDevice(), module, nullptr);
  return pipeline;
}

void NativeRenderer::ReadBack(Image& image, u32 address, xenos::Endian128 endian) {
  const VulkanDevice* const device = processor_.GetVulkanDevice();
  const VulkanDevice::Functions& dfn = device->GetFunctions();
  std::array<ReadBackSlot, 3>& slots = read_backs_[&image];
  const u64 completed = processor_.GetCompletedSubmission();
  ReadBackSlot *newest = nullptr, *free = nullptr;
  for (ReadBackSlot& slot : slots) {
    if (slot.submission > completed) continue;
    free = &slot;
    if (slot.submission && (!newest || slot.submission > newest->submission)) newest = &slot;
  }
  if (newest) {
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    range.memory = newest->memory;
    range.size = VK_WHOLE_SIZE;
    dfn.vkInvalidateMappedMemoryRanges(device->GetDevice(), 1, &range);
    const u32 size = ((image.width + 31) & ~31u) * ((image.height + 31) & ~31u) * 4;
    if (u8* const guest = GetPhysicalForWrite(processor_.physical_memory_, address, size)) {
      for (u32 y = 0; y < image.height; ++y) {
        for (u32 x = 0; x < image.width; ++x) {
          const u32 pixel = xenos::GPUSwap(newest->pixels[y * image.width + x], xenos::Endian(u32(endian) & 3));
          std::memcpy(guest + xenos::GetTiledOffset2D(i32(x), i32(y), image.width, 2), &pixel, 4);
        }
      }
    }
    // Older pictures must not come back after this one.
    const u64 shown = newest->submission;
    for (ReadBackSlot& slot : slots) {
      if (slot.submission <= shown) slot.submission = 0;
    }
  }
  if (!free) return;
  if (free->buffer == VK_NULL_HANDLE) {
    void* mapping = nullptr;
    if (!objects::CreateDedicatedAllocationBuffer(device, image.width * image.height * 4,
                                                  VK_BUFFER_USAGE_TRANSFER_DST_BIT, objects::MemoryPurpose::kReadback,
                                                  free->buffer, free->memory) ||
        dfn.vkMapMemory(device->GetDevice(), free->memory, 0, VK_WHOLE_SIZE, 0, &mapping) != VK_SUCCESS) {
      REXGPU_FATAL("Native: out of memory for read backs");
    }
    free->pixels = static_cast<const u32*>(mapping);
  }
  processor_.PushImageMemoryBarrier(image.image, objects::BuildSubresourceRange(), image.stages,
                                    VK_PIPELINE_STAGE_TRANSFER_BIT, image.access, VK_ACCESS_TRANSFER_READ_BIT,
                                    image.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
  processor_.SubmitBarriers(true);
  image.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  image.stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
  image.access = VK_ACCESS_TRANSFER_READ_BIT;
  VkBufferImageCopy region{};
  region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  region.imageExtent = {image.width, image.height, 1};
  processor_.deferred_command_buffer_.CmdVkCopyImageToBuffer(image.image, image.layout, free->buffer, region);
  processor_.PushBufferMemoryBarrier(free->buffer, 0, VK_WHOLE_SIZE, VK_PIPELINE_STAGE_TRANSFER_BIT,
                                     VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT);
  free->submission = processor_.GetCurrentSubmission();
}

bool NativeRenderer::Copy() {
  const xenos::RegisterFile& regs = *processor_.register_file_;
  if (!BeginDrawing()) return false;
  const xenos::VertexFetch fetch = regs.GetVertexFetch(0);
  const f32* const guest = GetPhysicalForRead<f32>(processor_.physical_memory_, fetch.address * 4, 24);
  if (!guest) return true;
  const f32 half = regs.Get<xenos::reg::PA_SU_VTX_CNTL>().pix_center == xenos::PixelCenter::kD3DZero ? 0.5f : 0.0f;
  std::array<i32, 6> points;
  for (u32 i = 0; i < 6; ++i) points[i] = i32(std::lround(xenos::GPUSwap(guest[i], fetch.endian) + half));
  draw_state::Scissor scissor;
  draw_state::GetScissor(regs, scissor);
  const i32 x0 = std::max(std::min({points[0], points[2], points[4]}), i32(scissor.offset[0]));
  const i32 y0 = std::max(std::min({points[1], points[3], points[5]}), i32(scissor.offset[1]));
  i32 x1 = std::min(std::max({points[0], points[2], points[4]}), i32(scissor.offset[0] + scissor.extent[0]));
  i32 y1 = std::min(std::max({points[1], points[3], points[5]}), i32(scissor.offset[1] + scissor.extent[1]));

  const auto control = regs.Get<xenos::reg::RB_COPY_CONTROL>();
  const auto dest_info = regs.Get<xenos::reg::RB_COPY_DEST_INFO>();
  const auto dest_pitch = regs.Get<xenos::reg::RB_COPY_DEST_PITCH>();
  const bool depth = control.copy_src_select >= 4;
  const u32 surface_info = regs.values[0x2000];
  Image& source = GetTarget(depth, surface_info, regs.values[depth ? 0x2002 : 0x2001]);
  const u32 address = regs.values[0x2319] & 0x1FFFF000;
  const u32 width = dest_pitch.copy_dest_pitch, height = dest_pitch.copy_dest_height;
  if (First("copy", u64(address) << 32 | regs.values[0x2318])) {
    REXGPU_INFO("Native: copy {:08X} surface {:08X} to {:08X} {}x{} info {:08X}, rect {} {} {} {}", control.value,
                surface_info, address, width, height, dest_info.value, x0, y0, x1, y1);
  }
  x1 = std::min({x1, i32(width), i32(source.width)});
  y1 = std::min({y1, i32(height), i32(source.height)});
  if (address && x1 > x0 && y1 > y0) {
    VkFormat format = depth ? VK_FORMAT_R32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    if (!depth && dest_info.copy_dest_format != xenos::ColorFormat::k_8_8_8_8) {
      switch (dest_info.copy_dest_format) {
        case xenos::ColorFormat::k_2_10_10_10:
          format = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
          break;
        case xenos::ColorFormat::k_16_16_FLOAT:
          format = VK_FORMAT_R16G16_SFLOAT;
          break;
        case xenos::ColorFormat::k_16_16_16_16_FLOAT:
          format = VK_FORMAT_R16G16B16A16_SFLOAT;
          break;
        default:
          if (First("copy format", u32(dest_info.copy_dest_format))) {
            REXGPU_WARN("Native: copy format {} kept as 8888", u32(dest_info.copy_dest_format));
          }
      }
    }
    std::unique_ptr<Image>& dest = resolved_[{address, u32(format), width, height}];
    if (!dest) {
      // Copies the game reads with the CPU keep their size.
      dest = CreateImage(format, width, height, VK_SAMPLE_COUNT_1_BIT, false,
                         IsReadBack(format, width, height) ? 4 : source.quarters);
    }
    const VkPipeline pipeline = GetCopyPipeline(format, source.samples, depth);
    const VkDescriptorSet set = AllocateTextureSet(copy_layout_);
    if (!dest || pipeline == VK_NULL_HANDLE || set == VK_NULL_HANDLE) return true;
    if (source.clear_pending) EnterPass(depth ? nullptr : &source, depth ? &source : nullptr);
    const VkDescriptorImageInfo image{copy_sampler_, GetView(source, 0x688),
                                      depth ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL
                                            : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo = &image;
    const VulkanDevice* const device = processor_.GetVulkanDevice();
    device->GetFunctions().vkUpdateDescriptorSets(device->GetDevice(), 1, &write, 0, nullptr);
    Transition(source, true);
    const bool whole = !x0 && !y0 && u32(x1) == width && u32(y1) == height;
    if (whole) dest->clear_pending = false;
    EnterPass(dest.get(), nullptr, whole);

    DeferredCommandBuffer& commands = processor_.deferred_command_buffer_;
    commands.CmdVkBindPipeline(VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    bound_pipeline_ = VK_NULL_HANDLE;
    bound_layout_ = VK_NULL_HANDLE;
    processor_.current_guest_graphics_pipeline_ = VK_NULL_HANDLE;
    processor_.current_external_graphics_pipeline_ = VK_NULL_HANDLE;
    processor_.SetViewport({0.0f, 0.0f, f32(dest->Host(width)), f32(dest->Host(height)), 0.0f, 1.0f});
    processor_.SetScissor({{i32(dest->Host(u32(x0))), i32(dest->Host(u32(y0)))},
                           {dest->Host(u32(x1)) - dest->Host(u32(x0)), dest->Host(u32(y1)) - dest->Host(u32(y0))}});
    commands.CmdVkBindDescriptorSets(VK_PIPELINE_BIND_POINT_GRAPHICS, copy_pipeline_layout_, 0, 1, &set, 0, nullptr);
    struct {
      f32 scale;
      u32 swap, first, count;
      f32 ratio;
    } constants{depth ? 1.0f : std::ldexp(1.0f, dest_info.copy_dest_exp_bias), dest_info.copy_dest_swap && !depth, 0, 1,
                f32(source.quarters) / f32(dest->quarters)};
    const u32 select = u32(control.copy_sample_select);
    if (select < 4) {
      constants.first = std::min(select, u32(source.samples) - 1);
    } else if (!depth) {
      constants.count = source.samples;
    }
    commands.CmdVkPushConstants(copy_pipeline_layout_, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(constants), &constants);
    commands.CmdVkDraw(3, 1, 0, 0);
    processor_.EndRenderPass();
    if (IsReadBack(format, width, height)) ReadBack(*dest, address, dest_info.copy_dest_endian);
    Transition(*dest, true);
    latest_[address] = dest.get();
  }

  const VkRect2D rect{{x0, y0}, {u32(std::max(x1 - x0, 0)), u32(std::max(y1 - y0, 0))}};
  if (control.color_clear_enable && !depth) {
    const u32 value = regs.values[0x231E];
    VkClearValue clear{};
    for (u32 i = 0; i < 4; ++i) clear.color.float32[i] = f32(value >> (8 * i) & 0xFF) / 255.0f;
    ClearTarget(source, clear, rect);
    if (!value) ClearOverlapping(surface_info, regs.values[0x2001], rect);
  }
  if (control.depth_clear_enable) {
    const u32 value = regs.values[0x231D];
    const bool float_depth = regs.Get<xenos::reg::RB_DEPTH_INFO>().depth_format == xenos::DepthRenderTargetFormat::kD24FS8;
    VkClearValue clear{};
    clear.depthStencil = {std::min(float_depth ? xenos::Float20e4To32(value >> 8) : xenos::UNorm24To32(value >> 8), 1.0f),
                          value & 0xFF};
    ClearTarget(GetTarget(true, surface_info, regs.values[0x2002]), clear, rect);
  }
  return true;
}

VkImageView NativeRenderer::GetSwapView(u32& width, u32& height, u32& guest_width, u32& guest_height,
                                        xenos::TextureFormat& format, bool& red_blue) {
  const xenos::TextureFetch fetch = processor_.register_file_->GetTextureFetch(0);
  Image* const image = FindResolved(fetch);
  if (!image) {
    if (First("swap", fetch.base_address)) REXGPU_WARN("Native: no picture at {:08X}", fetch.base_address << 12);
    return VK_NULL_HANDLE;
  }
  Transition(*image, true);
  guest_width = fetch.size_2d.width + 1;
  guest_height = fetch.size_2d.height + 1;
  width = image->Host(guest_width);
  height = image->Host(guest_height);
  format = fetch.format;
  const u32 swizzle = GetHostSwizzle(fetch.swizzle);
  red_blue = (swizzle & 0x1FF) == (2 | 1 << 3 | 0 << 6);
  return GetView(*image, swizzle);
}

}  // namespace rex::gpu::vulkan
