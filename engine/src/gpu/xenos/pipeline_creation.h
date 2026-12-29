#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace rex::gpu {

// Threads that create the stored pipelines and translate their shaders at startup.
// pipeline_creation_threads is the memory-aware limit the title chose for the threads that run
// during play, so loading keeps to it too.
inline size_t StorageLoaderThreads(size_t logical_processor_count,
                                   int32_t pipeline_creation_threads) {
  size_t threads = logical_processor_count > 1 ? logical_processor_count - 1 : 0;
  if (pipeline_creation_threads > 0) {
    threads = std::min(threads, static_cast<size_t>(pipeline_creation_threads));
  }
  return threads;
}

// How long one frame may wait, in total, for pipelines still being created in the background. A
// draw whose pipeline is not ready when the budget runs out is skipped, as without the wait.
class PipelineWaitBudget {
 public:
  using Clock = std::chrono::steady_clock;

  struct Totals {
    uint64_t drawn_after_wait = 0;
    // Waited until the deadline without the pipeline.
    uint64_t timed_out = 0;
    // Not waited for, the frame's budget was spent.
    uint64_t budget_skipped = 0;
    // Creation ended without a pipeline before the deadline.
    uint64_t failed = 0;
    Clock::duration waited{};

    uint64_t skipped() const { return timed_out + budget_skipped + failed; }
  };

  void BeginFrame(int32_t budget_ms) {
    left_ = std::chrono::milliseconds(std::clamp<int32_t>(budget_ms, 0, 1000));
  }

  // wait_until(deadline) blocks until the pipeline is done or the deadline passes and returns
  // whether it can draw.
  template <typename WaitUntil>
  bool Wait(WaitUntil&& wait_until) {
    if (left_ <= Clock::duration::zero()) {
      ++totals_.budget_skipped;
      return false;
    }
    const Clock::time_point start = Clock::now();
    const Clock::time_point deadline = start + left_;
    const bool ready = wait_until(deadline);
    const Clock::time_point end = Clock::now();
    const Clock::duration spent = end - start;
    left_ = spent >= left_ ? Clock::duration::zero() : left_ - spent;
    totals_.waited += spent;
    if (ready) {
      ++totals_.drawn_after_wait;
    } else if (end < deadline) {
      ++totals_.failed;
    } else {
      ++totals_.timed_out;
    }
    return ready;
  }

  Clock::duration left() const { return left_; }
  const Totals& totals() const { return totals_; }

 private:
  Clock::duration left_{};
  Totals totals_;
};

}  // namespace rex::gpu
