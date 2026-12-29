#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "gpu/xenos/pipeline_creation.h"

namespace rex::gpu {

// The render target a draw writes, as the guest registers name it. ~0u marks an unused color or
// depth target.
struct SurfaceUse {
  uint32_t pitch = 0;
  uint32_t msaa_samples_log2 = 0;
  uint32_t color_base = ~0u;
  uint32_t color_format = 0;
  uint32_t color_targets = 0;
  uint32_t depth_base = ~0u;
  uint32_t depth_format = 0;

  bool operator==(const SurfaceUse&) const = default;
};

struct ResolveUse {
  uint32_t source_pitch = 0;
  uint32_t source_msaa_samples_log2 = 0;
  uint32_t source_base = 0;
  bool source_is_depth = false;
  uint32_t dest_pitch = 0;
  uint32_t dest_height = 0;
  uint32_t dest_format = 0;

  bool operator==(const ResolveUse&) const = default;
};

enum class Bottleneck {
  kUnknown,
  kGpu,
  kSubmission,
  kGuest,
  kFrameLimit,
  kCommandProcessor,
  kMixed
};

// Whether the average frame time sits on a whole number of vertical blanks.
inline bool IsOnFrameLimit(double frame_ms, double vblank_ms) {
  if (vblank_ms <= 0.0 || frame_ms <= 0.0) {
    return false;
  }
  for (int vblanks = 1; vblanks <= 4; ++vblanks) {
    const double limit_ms = vblank_ms * vblanks;
    if (frame_ms >= limit_ms * 0.97 && frame_ms <= limit_ms * 1.03) {
      return true;
    }
  }
  return false;
}

// MUA 0130's rule: a side that blocks the command processor for a quarter of the frame limits it;
// when nothing blocks it for a tenth of the frame, the command processor itself does. Guest
// register waits and idle time are both the guest holding the command processor back; when the
// frame time also sits on the vertical blank interval, that hold is the frame limit.
inline Bottleneck ClassifyBottleneck(uint32_t frames, double frame_ms, double gpu_wait_ms,
                                     double submission_wait_ms, double idle_ms,
                                     double register_wait_ms = 0.0, double vblank_ms = 0.0) {
  if (frames < 30 || frame_ms <= 0.0) {
    return Bottleneck::kUnknown;
  }
  const bool gpu = gpu_wait_ms >= frame_ms * 0.25;
  const bool submission = submission_wait_ms >= frame_ms * 0.25;
  const double guest_ms = idle_ms + register_wait_ms;
  if (!gpu && !submission && guest_ms >= frame_ms * 0.10 && IsOnFrameLimit(frame_ms, vblank_ms)) {
    return Bottleneck::kFrameLimit;
  }
  const bool guest = guest_ms >= frame_ms * 0.25;
  const int limits = int(gpu) + int(submission) + int(guest);
  if (limits > 1) {
    return Bottleneck::kMixed;
  }
  if (gpu) {
    return Bottleneck::kGpu;
  }
  if (submission) {
    return Bottleneck::kSubmission;
  }
  if (guest) {
    return Bottleneck::kGuest;
  }
  if (gpu_wait_ms < frame_ms * 0.10 && submission_wait_ms < frame_ms * 0.10 &&
      guest_ms < frame_ms * 0.10) {
    return Bottleneck::kCommandProcessor;
  }
  return Bottleneck::kUnknown;
}

inline const char* BottleneckName(Bottleneck bottleneck) {
  switch (bottleneck) {
    case Bottleneck::kGpu:
      return "GPU";
    case Bottleneck::kSubmission:
      return "SUBMISSION THREAD";
    case Bottleneck::kGuest:
      return "GUEST";
    case Bottleneck::kFrameLimit:
      return "FRAME LIMIT";
    case Bottleneck::kCommandProcessor:
      return "COMMAND PROCESSOR";
    case Bottleneck::kMixed:
      return "MIXED";
    default:
      return "UNKNOWN";
  }
}

// Aggregates the command processor's work between swaps and reports it every interval. Only the
// command processor thread touches it.
class PerformanceSummary {
 public:
  using Clock = std::chrono::steady_clock;
  static constexpr Clock::duration kInterval = std::chrono::seconds(10);
  static constexpr size_t kSurfaceSlots = 32;
  static constexpr size_t kReportedSurfaces = 6;
  static constexpr size_t kReportedResolves = 6;
  // Frame times in 0.5 ms buckets; the last one holds everything from 100 ms.
  static constexpr size_t kFrameBuckets = 201;
  // Two frames missed at 30 fps: the player sees it.
  static constexpr double kSlowFrameMs = 80.0;

  struct Backend {
    uint64_t submissions = 0;
    /** 0 when the backend does not count them. */
    uint64_t render_passes = 0;
    Clock::duration gpu_wait{};
    Clock::duration submission_wait{};
    PipelineWaitBudget::Totals pipelines;
    uint64_t vram_used_mib = 0;
    uint64_t vram_budget_mib = 0;
    // 0 without a vertical blank limit.
    double vblank_ms = 0.0;
  };

  bool enabled() const { return enabled_; }

  // Turning it on starts a new window; turning it off forgets the open one.
  void SetEnabled(bool enabled, Clock::time_point now, const Backend& backend) {
    if (enabled && !enabled_) {
      StartWindow(now);
      window_backend_start_ = backend;
      have_last_frame_ = false;
    }
    enabled_ = enabled;
  }

  bool Due(Clock::time_point now) const { return enabled_ && now - window_start_ >= kInterval; }

  void AddIdle(Clock::duration duration) {
    window_.idle += duration;
    frame_idle_ += duration;
  }
  void AddRegisterWait(Clock::duration duration) {
    window_.register_wait += duration;
    frame_register_wait_ += duration;
  }

  void NoteDraw(const SurfaceUse& surface) {
    ++window_.draws;
    Slot<SurfaceUse>& slot = Find(surfaces_, surface, last_surface_);
    ++slot.count;
    if (slot.last_frame != frame_index_) {
      slot.last_frame = frame_index_;
      ++slot.frames;
      slot.first_draw = draws_in_frame_;
    }
    ++draws_in_frame_;
  }

  void NoteResolve(const ResolveUse& resolve) {
    ++window_.resolves;
    size_t hint = 0;
    Slot<ResolveUse>& slot = Find(resolves_, resolve, hint);
    ++slot.count;
    if (slot.last_frame != frame_index_) {
      slot.last_frame = frame_index_;
      ++slot.frames;
      slot.first_draw = draws_in_frame_;
    }
  }

  // Called at each swap. Returns the report lines when the interval is over, then starts a new
  // window.
  std::vector<std::string> NoteFrame(Clock::time_point now, const Backend& backend) {
    CloseFrameShares(surfaces_);
    CloseFrameShares(resolves_);
    std::vector<std::string> slow;
    const auto idle = std::exchange(frame_idle_, {}), register_wait = std::exchange(frame_register_wait_, {});
    if (have_last_frame_) {
      const double ms = std::chrono::duration<double, std::milli>(now - last_frame_).count();
      if (ms > kSlowFrameMs) {
        slow.push_back(Format("GPU slow frame: %.0f ms, %llu draws | guest register waits %.0f ms, idle %.0f ms", ms,
                              static_cast<unsigned long long>(draws_in_frame_),
                              std::chrono::duration<double, std::milli>(register_wait).count(),
                              std::chrono::duration<double, std::milli>(idle).count()));
      }
      ++frame_buckets_[std::min(kFrameBuckets - 1, static_cast<size_t>(ms * 2.0))];
      window_.frame_max_ms = std::max(window_.frame_max_ms, ms);
      window_.frame_ms_sum += ms;
      window_.frame_draws_sum += draws_in_frame_;
      ++window_.frames;
    }
    have_last_frame_ = true;
    last_frame_ = now;
    ++frame_index_;
    draws_in_frame_ = 0;
    if (now - window_start_ < kInterval || window_.frames == 0) {
      return slow;
    }
    std::vector<std::string> report = Report(backend);
    report.insert(report.end(), slow.begin(), slow.end());
    StartWindow(now);
    window_backend_start_ = backend;
    return report;
  }

  // The frame time at or below which the given share of frames fall, from the histogram, in
  // milliseconds.
  double FramePercentile(double share) const {
    uint64_t total = 0;
    for (uint64_t count : frame_buckets_) {
      total += count;
    }
    if (!total) {
      return 0.0;
    }
    const uint64_t target = static_cast<uint64_t>(share * double(total) + 0.999999);
    uint64_t seen = 0;
    double percentile = double(kFrameBuckets) * 0.5;
    for (size_t i = 0; i < kFrameBuckets; ++i) {
      seen += frame_buckets_[i];
      if (seen >= target) {
        percentile = double(i + 1) * 0.5;
        break;
      }
    }
    // Buckets round up, the slowest frame is exact.
    return window_.frame_max_ms > 0.0 ? std::min(percentile, window_.frame_max_ms) : percentile;
  }

 private:
  template <typename Key>
  struct Slot {
    Key key;
    uint64_t count = 0;
    uint64_t frames = 0;
    uint64_t first_draw = 0;
    // Sum over frames of the first draw's position as a share of that frame's draws.
    double first_draw_share_sum = 0.0;
    uint64_t last_frame = ~uint64_t(0);
  };

  template <typename Key>
  void CloseFrameShares(std::vector<Slot<Key>>& slots) const {
    const double draws = double(std::max<uint64_t>(1, draws_in_frame_));
    for (Slot<Key>& slot : slots) {
      if (slot.last_frame == frame_index_) {
        slot.first_draw_share_sum += std::min(1.0, double(slot.first_draw) / draws);
      }
    }
  }

  struct Window {
    uint32_t frames = 0;
    uint64_t draws = 0;
    uint64_t resolves = 0;
    uint64_t frame_draws_sum = 0;
    double frame_ms_sum = 0.0;
    double frame_max_ms = 0.0;
    Clock::duration idle{};
    Clock::duration register_wait{};
  };

  // A full table gives the least used slot to the new key.
  template <typename Key>
  static Slot<Key>& Find(std::vector<Slot<Key>>& slots, const Key& key, size_t& hint) {
    if (hint < slots.size() && slots[hint].key == key) {
      return slots[hint];
    }
    for (size_t i = 0; i < slots.size(); ++i) {
      if (slots[i].key == key) {
        hint = i;
        return slots[i];
      }
    }
    if (slots.size() < kSurfaceSlots) {
      slots.push_back({key});
      hint = slots.size() - 1;
      return slots.back();
    }
    auto least =
        std::min_element(slots.begin(), slots.end(),
                         [](const Slot<Key>& a, const Slot<Key>& b) { return a.count < b.count; });
    *least = {key};
    hint = static_cast<size_t>(least - slots.begin());
    return *least;
  }

  void StartWindow(Clock::time_point now) {
    window_start_ = now;
    window_ = {};
    frame_buckets_ = {};
    surfaces_.clear();
    resolves_.clear();
    last_surface_ = 0;
  }

  static std::string Format(const char* format, auto... args) {
    char buffer[512];
    const int length = std::snprintf(buffer, sizeof(buffer), format, args...);
    return std::string(buffer, length > 0 ? std::min(size_t(length), sizeof(buffer) - 1) : 0);
  }

  static std::string SurfaceText(const SurfaceUse& surface) {
    std::string text = Format("pitch %u %ux", surface.pitch, 1u << surface.msaa_samples_log2);
    if (surface.color_base != ~0u) {
      text += Format(" color@%u fmt %u x%u", surface.color_base, surface.color_format,
                     surface.color_targets);
    }
    if (surface.depth_base != ~0u) {
      text += Format(" depth@%u fmt %u", surface.depth_base, surface.depth_format);
    }
    if (surface.color_base == ~0u && surface.depth_base == ~0u) {
      text += " no targets";
    } else if (surface.color_base == ~0u) {
      text += " depth-only";
    }
    return text;
  }

  std::vector<std::string> Report(const Backend& backend) const {
    const double frames = double(window_.frames);
    const double frame_ms = window_.frame_ms_sum / frames;
    auto per_frame_ms = [frames](Clock::duration duration) {
      return std::chrono::duration<double, std::milli>(duration).count() / frames;
    };
    const double gpu_ms = per_frame_ms(backend.gpu_wait - window_backend_start_.gpu_wait);
    const double submission_ms =
        per_frame_ms(backend.submission_wait - window_backend_start_.submission_wait);
    const double idle_ms = per_frame_ms(window_.idle);
    const PipelineWaitBudget::Totals& pipelines = backend.pipelines;
    const PipelineWaitBudget::Totals& pipelines_start = window_backend_start_.pipelines;
    std::vector<std::string> lines;
    lines.push_back(Format(
        "GPU performance: %.1f frames/s | frame %.2f ms avg, %.1f ms p99, %.1f ms max | per "
        "frame %.0f draws, "
        "%.1f resolves, %.1f submissions, %.1f guest render passes | blocked per frame: GPU %.2f ms, submission "
        "thread %.2f ms, guest "
        "register waits %.2f ms, idle %.2f ms | pipelines %llu drawn after waiting, %llu "
        "timed out, %.1f ms waited, %llu skipped without budget, %llu failed | "
        "VRAM %llu/%llu MiB | limited by %s",
        frames * 1000.0 / window_.frame_ms_sum, frame_ms, FramePercentile(0.99),
        window_.frame_max_ms, double(window_.frame_draws_sum) / frames,
        double(window_.resolves) / frames,
        double(backend.submissions - window_backend_start_.submissions) / frames,
        double(backend.render_passes - window_backend_start_.render_passes) / frames, gpu_ms,
        submission_ms, per_frame_ms(window_.register_wait), idle_ms,
        static_cast<unsigned long long>(pipelines.drawn_after_wait -
                                        pipelines_start.drawn_after_wait),
        static_cast<unsigned long long>(pipelines.timed_out - pipelines_start.timed_out),
        std::chrono::duration<double, std::milli>(pipelines.waited - pipelines_start.waited)
            .count(),
        static_cast<unsigned long long>(pipelines.budget_skipped - pipelines_start.budget_skipped),
        static_cast<unsigned long long>(pipelines.failed - pipelines_start.failed),
        static_cast<unsigned long long>(backend.vram_used_mib),
        static_cast<unsigned long long>(backend.vram_budget_mib),
        BottleneckName(ClassifyBottleneck(window_.frames, frame_ms, gpu_ms, submission_ms, idle_ms,
                                          per_frame_ms(window_.register_wait),
                                          backend.vblank_ms))));
    auto by_count = [](const auto& a, const auto& b) { return a.count > b.count; };
    std::vector<Slot<SurfaceUse>> surfaces = surfaces_;
    std::sort(surfaces.begin(), surfaces.end(), by_count);
    for (size_t i = 0; i < std::min(kReportedSurfaces, surfaces.size()); ++i) {
      const Slot<SurfaceUse>& slot = surfaces[i];
      lines.push_back(
          Format("GPU surface: %s | %.1f draws/frame in %llu of %u frames | first draw at %.0f%% "
                 "of the frame",
                 SurfaceText(slot.key).c_str(), double(slot.count) / frames,
                 static_cast<unsigned long long>(slot.frames), window_.frames,
                 100.0 * slot.first_draw_share_sum / double(slot.frames)));
    }
    std::vector<Slot<ResolveUse>> resolves = resolves_;
    std::sort(resolves.begin(), resolves.end(), by_count);
    for (size_t i = 0; i < std::min(kReportedResolves, resolves.size()); ++i) {
      const Slot<ResolveUse>& slot = resolves[i];
      lines.push_back(Format(
          "GPU resolve: pitch %u %ux %s@%u -> %ux%u fmt %u | %.2f/frame in %llu of %u frames | at "
          "%.0f%% of the frame",
          slot.key.source_pitch, 1u << slot.key.source_msaa_samples_log2,
          slot.key.source_is_depth ? "depth" : "color", slot.key.source_base, slot.key.dest_pitch,
          slot.key.dest_height, slot.key.dest_format, double(slot.count) / frames,
          static_cast<unsigned long long>(slot.frames), window_.frames,
          100.0 * slot.first_draw_share_sum / double(slot.frames)));
    }
    return lines;
  }

  bool enabled_ = false;
  bool have_last_frame_ = false;
  Clock::time_point window_start_{};
  Clock::time_point last_frame_{};
  uint64_t frame_index_ = 0;
  uint64_t draws_in_frame_ = 0;
  Clock::duration frame_idle_{};
  Clock::duration frame_register_wait_{};
  Window window_;
  Backend window_backend_start_;
  std::array<uint32_t, kFrameBuckets> frame_buckets_{};
  std::vector<Slot<SurfaceUse>> surfaces_;
  std::vector<Slot<ResolveUse>> resolves_;
  size_t last_surface_ = 0;
};

}  // namespace rex::gpu
