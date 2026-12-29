#pragma once

#include <array>
#include <cstdint>

#include <rex/kernel/guest_fault_region.h>

namespace rex::kernel {

enum class GuestAccessKind { kRead, kWrite, kExecute };

enum class GuestPageRecoveryVerdict {
  kRecover,
  kNotEligible,
  kAlreadyRecovered,
  kSequential,
  kLimitReached,
};

class GuestPageRecovery {
 public:
  static constexpr uint32_t kRangeBegin = 0x70000000;
  static constexpr uint32_t kRangeEnd = 0x70FFFFFF;
  static constexpr uint32_t kMaxPages = 8;

  // Only unmapped pages away from the faulting thread's stack qualify; a stack overrun must crash.
  GuestPageRecoveryVerdict Evaluate(GuestAccessKind access, uint32_t guest_address,
                                    uint32_t page_address, uint32_t page_size,
                                    GuestFaultRegion region, bool stack_known) const {
    if (access != GuestAccessKind::kRead || guest_address < kRangeBegin ||
        guest_address > kRangeEnd || !stack_known ||
        (region != GuestFaultRegion::kFree && region != GuestFaultRegion::kReserved)) {
      return GuestPageRecoveryVerdict::kNotEligible;
    }
    for (uint32_t i = 0; i < count_; ++i) {
      if (pages_[i] == page_address) {
        return GuestPageRecoveryVerdict::kAlreadyRecovered;
      }
    }
    for (uint32_t i = 0; i < count_; ++i) {
      if (pages_[i] + page_size == page_address || page_address + page_size == pages_[i]) {
        return GuestPageRecoveryVerdict::kSequential;
      }
    }
    return count_ >= kMaxPages ? GuestPageRecoveryVerdict::kLimitReached
                               : GuestPageRecoveryVerdict::kRecover;
  }

  void Record(uint32_t page_address) {
    if (count_ < kMaxPages) {
      pages_[count_++] = page_address;
    }
  }

  uint32_t count() const { return count_; }

 private:
  std::array<uint32_t, kMaxPages> pages_{};
  uint32_t count_ = 0;
};

}  // namespace rex::kernel
