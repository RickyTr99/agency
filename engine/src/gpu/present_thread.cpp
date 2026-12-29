/**
 * @file        gpu/present_thread.cpp
 * @brief       The present thread of GraphicsSystem
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#include <algorithm>
#include <optional>
#include <thread>
#include <utility>

#include "gpu/graphics_state.h"

namespace rex::gpu {

namespace {

constexpr u32 kFrameWaitMs = 100;
constexpr u32 kOverlayFrameWaitMs = 16;
constexpr auto kSkipDelay = std::chrono::milliseconds(5);
constexpr auto kSleepStep = std::chrono::milliseconds(20);

void SleepUntil(std::chrono::steady_clock::time_point deadline, const std::stop_token& stop) {
  while (!stop.stop_requested()) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
      return;
    }
    std::this_thread::sleep_for(
        std::min<std::chrono::steady_clock::duration>(deadline - now, kSleepStep));
  }
}

// Reports whether the overlay hook drew anything, so the loop knows when overlays need a present of their own.
class DrawTrackingRenderer final : public IOverlayRenderer {
 public:
  explicit DrawTrackingRenderer(IOverlayRenderer& inner) : inner_(inner) {}

  void RenderOverlays(ImDrawData& draw_data) override {
    drew_ = true;
    inner_.RenderOverlays(draw_data);
  }

  bool drew() const { return drew_; }

 private:
  IOverlayRenderer& inner_;
  bool drew_ = false;
};

}  // namespace

void GraphicsSystem::State::PresentLoop(const std::stop_token& stop) {
  auto next_present = std::chrono::steady_clock::now();
  auto last_title_frame = next_present;
  bool overlays_drawn = false;
  while (!stop.stop_requested()) {
    // Overlays are drawn only during a present, so while the title produces no frames they get a present of their own.
    const bool title_idle =
        std::chrono::steady_clock::now() - last_title_frame >= std::chrono::milliseconds(kFrameWaitMs);
    const rex::gpu::FrameStatus status =
        driver->WaitForFrame(overlays_drawn && title_idle ? kOverlayFrameWaitMs : kFrameWaitMs);
    if (status.new_frame) {
      CountFrame();
      last_title_frame = std::chrono::steady_clock::now();
    }

    bool resize = false;
    u32 new_width = 0;
    u32 new_height = 0;
    std::optional<NativeWindow> new_window;
    {
      std::lock_guard lock(resize_mutex);
      resize = resize_pending;
      new_width = width;
      new_height = height;
      resize_pending = false;
      new_window = std::exchange(replaced_window, std::nullopt);
    }
    if (new_window) {
      driver->ReplaceWindow(*new_window);
    }
    if (resize) {
      driver->ResizeSurface(new_width, new_height);
    }

    if (!driver->BeginPresent()) {
      SleepUntil(std::chrono::steady_clock::now() + kSkipDelay, stop);
      continue;
    }
    {
      std::lock_guard lock(hook_mutex);
      overlays_drawn = false;
      if (overlay_hook) {
        DrawTrackingRenderer tracked(*driver);
        overlay_hook(tracked);
        overlays_drawn = tracked.drew();
      }
    }
    driver->EndPresent();

    const f64 limit = owner.GetSettings().frame_limit.Get();
    const auto now = std::chrono::steady_clock::now();
    if (limit > 0.0) {
      const auto period = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
          std::chrono::duration<f64>(1.0 / limit));
      next_present += period;
      if (next_present + period < now) {
        next_present = now;
      }
      SleepUntil(next_present, stop);
    } else {
      next_present = now;
    }
  }
}

}  // namespace rex::gpu
