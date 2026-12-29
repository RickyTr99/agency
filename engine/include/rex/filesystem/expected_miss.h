#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string_view>

#include <rex/filesystem/file_open.h>
#include <rex/kernel/types/status.h>
#include <rex/logging/log_category.h>

namespace rex::filesystem {

constexpr bool IsDeviceRelativeGuestPath(std::string_view path) {
  if (!path.empty() && path.front() == '\\') {
    return false;
  }
  return path.substr(0, path.find('\\')).find(':') == std::string_view::npos;
}

constexpr bool IsExpectedOpenMiss(bool opens_existing_only, uint32_t desired_access,
                                  kernel::X_STATUS status) {
  const auto access = static_cast<Access>(desired_access);
  const bool wants_write =
      HasFlags(access, Access::kWriteAccess) || HasFlags(access, Access::kAllAccess) ||
      HasFlags(access, Access::kWriteData) || HasFlags(access, Access::kAppendData);
  return opens_existing_only && !wants_write &&
         (status == kernel::X_STATUS_NO_SUCH_FILE ||
          status == kernel::X_STATUS_OBJECT_NAME_NOT_FOUND ||
          status == kernel::X_STATUS_OBJECT_PATH_NOT_FOUND);
}

constexpr bool IsExpectedDirectoryCollision(bool creates_directory, kernel::X_STATUS status) {
  return creates_directory && status == kernel::X_STATUS_OBJECT_NAME_COLLISION;
}

// Decides which failures of a repeating request are worth a log line. A failure is reported once per operation,
// status and path, tracked in fixed bit tables, and one more time for every operation and status never seen, so a
// different failure is never hidden by a flood of another. The repeats are counted into a summary at each power of two
// from 256.
class RepeatedFailureFilter {
 public:
  enum class Verdict { kLog, kSkip, kSummary };

  Verdict Check(std::string_view operation, uint32_t status, std::string_view path) noexcept {
    const size_t failure = (std::hash<std::string_view>{}(operation) * 31 + status) % 256;
    const size_t identity = (std::hash<std::string_view>{}(path) * 131 + failure) % 4096;
    const bool new_path = paths_.IsFirst(identity);
    const bool new_failure = failures_.IsFirst(failure);
    if (new_path || new_failure) {
      return Verdict::kLog;
    }
    const uint32_t count = repeats_.fetch_add(1, std::memory_order_relaxed) + 1;
    return count >= 256 && (count & (count - 1)) == 0 ? Verdict::kSummary : Verdict::kSkip;
  }

  uint32_t repeats() const noexcept { return repeats_.load(std::memory_order_relaxed); }

 private:
  ::rex::log::OncePerKey<4096> paths_;
  ::rex::log::OncePerKey<256> failures_;
  std::atomic<uint32_t> repeats_{0};
};

}  // namespace rex::filesystem
