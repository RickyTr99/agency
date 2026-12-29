/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2025 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#include <algorithm>
#include <cstdlib>
#include <vector>

#include <rex/logging/log_category.h>
#include <rex/platform/process.h>
#include "gpu/xenos/host/vulkan/vulkan_immediate_drawer.h"
#include "gpu/xenos/host/vulkan/vulkan_presenter.h"
#include "gpu/xenos/host/vulkan/vulkan_provider.h"

namespace rex {
namespace gpu {
namespace vulkan {

namespace {

bool IsPhysicalDeviceSelectedByEnvironment() {
  for (const char* name : {"DRI_PRIME", "MESA_VK_DEVICE_SELECT", "VK_LOADER_DEVICE_SELECT",
                           "__NV_PRIME_RENDER_OFFLOAD"}) {
    const auto value = rex::platform::GetEnvironmentValue(name);
    if (value && !value->empty()) {
      return true;
    }
  }
  return false;
}

u32 GetPhysicalDeviceTypeRank(VkPhysicalDeviceType type) {
  switch (type) {
    case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU:
      return 3;
    case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU:
      return 2;
    case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU:
      return 1;
    default:
      return 0;
  }
}

}  // namespace

std::unique_ptr<VulkanProvider> VulkanProvider::Create(const bool with_gpu_emulation,
                                                       const bool with_presentation,
                                                       const i32 device_index,
                                                       const VulkanSettings& settings) {
  auto provider = std::make_unique<VulkanProvider>(Key{});
  provider->settings_ = &settings;

  provider->vulkan_instance_ = VulkanInstance::Create(with_presentation, settings.validation.Get(),
                                                      settings.log_debug_messages.Get());
  if (!provider->vulkan_instance_) {
    return nullptr;
  }

  std::vector<VkPhysicalDevice> physical_devices;
  provider->vulkan_instance_->EnumeratePhysicalDevices(physical_devices);

  if (physical_devices.empty()) {
    REXUI_WARN("No Vulkan physical devices available");
    return nullptr;
  }

  const VulkanInstance::Functions& ifn = provider->vulkan_instance_->GetFunctions();

  REXUI_WARN(
      "Available Vulkan physical devices (set Config::gpu.vulkan_device to force a "
      "device):");
  for (size_t physical_device_index = 0; physical_device_index < physical_devices.size();
       ++physical_device_index) {
    VkPhysicalDeviceProperties physical_device_properties;
    ifn.vkGetPhysicalDeviceProperties(physical_devices[physical_device_index],
                                      &physical_device_properties);
    REXUI_WARN("* {}: {}", physical_device_index,
               std::string_view{physical_device_properties.deviceName});
  }

  if (device_index >= 0 && static_cast<u32>(device_index) < physical_devices.size()) {
    provider->vulkan_device_ = VulkanDevice::CreateIfSupported(
        provider->vulkan_instance_.get(), physical_devices[static_cast<size_t>(device_index)],
        with_gpu_emulation, with_presentation, settings);
  }

  if (!provider->vulkan_device_) {
    std::vector<VkPhysicalDevice> physical_devices_ordered = physical_devices;
    bool prefer_geometry_shader = settings.prefer_geometry_shader.Get();
    bool prefer_fragment_stores = settings.prefer_fragment_stores_and_atomics.Get();
    bool prefer_vertex_stores = settings.prefer_vertex_pipeline_stores_and_atomics.Get();
    bool prefer_fill_mode_non_solid = settings.prefer_fill_mode_non_solid.Get();
    bool prefer_device_type = !IsPhysicalDeviceSelectedByEnvironment();
    if (with_gpu_emulation && physical_devices.size() > 1 &&
        (prefer_geometry_shader || prefer_fragment_stores || prefer_vertex_stores ||
         prefer_fill_mode_non_solid || prefer_device_type)) {
      struct PhysicalDeviceScore {
        VkPhysicalDevice physical_device;
        u32 score;
      };
      std::vector<PhysicalDeviceScore> scored_devices;
      scored_devices.reserve(physical_devices.size());
      for (const VkPhysicalDevice physical_device : physical_devices) {
        VkPhysicalDeviceFeatures supported_features = {};
        ifn.vkGetPhysicalDeviceFeatures(physical_device, &supported_features);
        u32 score = 0;
        if (prefer_geometry_shader && supported_features.geometryShader) {
          ++score;
        }
        if (prefer_fragment_stores && supported_features.fragmentStoresAndAtomics) {
          ++score;
        }
        if (prefer_vertex_stores && supported_features.vertexPipelineStoresAndAtomics) {
          ++score;
        }
        if (prefer_fill_mode_non_solid && supported_features.fillModeNonSolid) {
          ++score;
        }
        score *= 4;
        if (prefer_device_type) {
          VkPhysicalDeviceProperties properties;
          ifn.vkGetPhysicalDeviceProperties(physical_device, &properties);
          score += GetPhysicalDeviceTypeRank(properties.deviceType);
        }
        scored_devices.push_back({physical_device, score});
      }

      std::stable_sort(scored_devices.begin(), scored_devices.end(),
                       [](const PhysicalDeviceScore& a, const PhysicalDeviceScore& b) {
                         return a.score > b.score;
                       });

      if (!scored_devices.empty() && scored_devices.front().score != scored_devices.back().score) {
        physical_devices_ordered.clear();
        physical_devices_ordered.reserve(scored_devices.size());
        for (const PhysicalDeviceScore& scored_device : scored_devices) {
          physical_devices_ordered.push_back(scored_device.physical_device);
        }
      }
    }

    for (const VkPhysicalDevice physical_device : physical_devices_ordered) {
      provider->vulkan_device_ =
          VulkanDevice::CreateIfSupported(provider->vulkan_instance_.get(), physical_device,
                                          with_gpu_emulation, with_presentation, settings);
      if (provider->vulkan_device_) {
        break;
      }
    }

    if (!provider->vulkan_device_) {
      REXUI_WARN(
          "Couldn't choose a compatible Vulkan physical device or initialize a "
          "Vulkan logical device");
      return nullptr;
    }
  }
  VkPhysicalDeviceProperties chosen_properties;
  ifn.vkGetPhysicalDeviceProperties(provider->vulkan_device_->GetPhysicalDevice(),
                                    &chosen_properties);
  REXUI_INFO("Vulkan device: {} (type {})", chosen_properties.deviceName,
             static_cast<u32>(chosen_properties.deviceType));

  if (with_presentation) {
    provider->ui_samplers_ = UISamplerSet::Create(provider->vulkan_device_.get());
    if (!provider->ui_samplers_) {
      return nullptr;
    }
  }

  return provider;
}

std::unique_ptr<Presenter> VulkanProvider::CreatePresenter(
    const XenosGraphicsDriverBase& driver, Presenter::HostGPULossCallback host_gpu_loss_callback) {
  return VulkanPresenter::Create(std::move(host_gpu_loss_callback), driver, *settings_,
                                 GetVulkanDevice(), GetUISamplers());
}

std::unique_ptr<OverlayDrawer> VulkanProvider::CreateImmediateDrawer() {
  return VulkanImmediateDrawer::Create(GetVulkanDevice(), GetUISamplers());
}

}  // namespace vulkan
}  // namespace gpu
}  // namespace rex
