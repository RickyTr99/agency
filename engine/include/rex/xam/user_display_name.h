#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace rex::xam {

// XamUserGetName, XamUserGetGamerTag and X_USER_SIGNIN_INFO hold 16 bytes including the NUL.
inline constexpr size_t kUserNameBufferSize = 16;
inline constexpr size_t kUserDisplayNameMaxBytes = kUserNameBufferSize - 1;
inline constexpr uint32_t kLocalUserCount = 4;

enum class UserDisplayNameResult {
  Ok,
  Empty,
  TooLong,
  InvalidUtf8,
  ControlChar,
};

inline size_t Utf8SequenceLength(std::string_view text, uint32_t* code_point) {
  if (text.empty()) {
    return 0;
  }
  const auto byte = [&](size_t i) { return static_cast<uint8_t>(text[i]); };
  size_t length = 0;
  uint32_t value = 0;
  uint32_t minimum = 0;
  if (byte(0) < 0x80) {
    *code_point = byte(0);
    return 1;
  } else if ((byte(0) & 0xE0) == 0xC0) {
    length = 2;
    value = byte(0) & 0x1F;
    minimum = 0x80;
  } else if ((byte(0) & 0xF0) == 0xE0) {
    length = 3;
    value = byte(0) & 0x0F;
    minimum = 0x800;
  } else if ((byte(0) & 0xF8) == 0xF0) {
    length = 4;
    value = byte(0) & 0x07;
    minimum = 0x10000;
  } else {
    return 0;
  }
  if (text.size() < length) {
    return 0;
  }
  for (size_t i = 1; i < length; ++i) {
    if ((byte(i) & 0xC0) != 0x80) {
      return 0;
    }
    value = (value << 6) | (byte(i) & 0x3F);
  }
  if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) {
    return 0;
  }
  *code_point = value;
  return length;
}

inline size_t Utf8PrefixLength(std::string_view text, size_t max_bytes) {
  size_t length = 0;
  while (length < text.size()) {
    uint32_t code_point = 0;
    size_t step = Utf8SequenceLength(text.substr(length), &code_point);
    if (!step || length + step > max_bytes) {
      break;
    }
    length += step;
  }
  return length;
}

inline UserDisplayNameResult MeasureUserDisplayName(std::string_view text) {
  if (text.empty()) {
    return UserDisplayNameResult::Empty;
  }
  size_t utf16_units = 0;
  size_t offset = 0;
  while (offset < text.size()) {
    uint32_t cp = 0;
    const size_t step = Utf8SequenceLength(text.substr(offset), &cp);
    if (!step) {
      return UserDisplayNameResult::InvalidUtf8;
    }
    if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F)) {
      return UserDisplayNameResult::ControlChar;
    }
    utf16_units += cp > 0xFFFF ? 2 : 1;
    offset += step;
  }
  if (text.size() > kUserDisplayNameMaxBytes || utf16_units > kUserDisplayNameMaxBytes) {
    return UserDisplayNameResult::TooLong;
  }
  return UserDisplayNameResult::Ok;
}

inline std::string_view TrimUserDisplayName(std::string_view raw) {
  while (!raw.empty() && raw.front() == ' ') {
    raw.remove_prefix(1);
  }
  while (!raw.empty() && raw.back() == ' ') {
    raw.remove_suffix(1);
  }
  return raw;
}

inline bool NormalizeUserDisplayName(std::string_view raw, std::string* out) {
  raw = TrimUserDisplayName(raw);
  if (MeasureUserDisplayName(raw) != UserDisplayNameResult::Ok) {
    return false;
  }
  if (out) {
    out->assign(raw);
  }
  return true;
}

}  // namespace rex::xam
