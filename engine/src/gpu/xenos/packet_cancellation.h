#pragma once

namespace rex::gpu {

enum class PacketOutcome {
  kExecuted,
  kCancelledByShutdown,
  kFailed,
};

// A wait the shutdown abandoned is a cancellation, never a success and never a decode failure. While the processor
// still runs, a packet that did not execute is a real failure.
constexpr PacketOutcome ClassifyPacketOutcome(bool executed, bool wait_cancelled, bool worker_running) {
  if (executed) {
    return PacketOutcome::kExecuted;
  }
  if (wait_cancelled && !worker_running) {
    return PacketOutcome::kCancelledByShutdown;
  }
  return PacketOutcome::kFailed;
}

}  // namespace rex::gpu
