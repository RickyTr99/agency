/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 *
 * @modified    Tom Clay, 2026 - Adapted for ReXGlue runtime
 */

#pragma once

#include <stdint.h>

#include <rex/types.h>

namespace rex::kernel::xma {

static constexpr u32 kMaxFrameLength = 0x7FFF;

/**
 * Counts the frames that begin in a packet. Valid only for XMA2 packets.
 */
inline u8 GetPacketFrameCount(const u8* packet) {
  return packet[0] >> 2;
}

/**
 * Locates the first frame in a packet.
 *
 * @return The offset in bits.
 */
inline u32 GetPacketFrameOffset(const u8* packet) {
  u32 val = static_cast<u16>(((packet[0] & 0x3) << 13) | (packet[1] << 5) | (packet[2] >> 3));
  return val + 32;
}

inline u8 GetPacketMetadata(const u8* packet) {
  return packet[2] & 0x7;
}

inline bool IsPacketXMA2Type(const u8* packet) {
  return GetPacketMetadata(packet) == 1;
}

inline u8 GetPacketSkipCount(const u8* packet) {
  return packet[3];
}

static constexpr u32 kBitsPerPacket = 2048 * 8;

struct StreamPacket {
  u8 buffer = 0;
  u32 packet = 0;
};

inline bool LocateStreamPacket(u8 current_buffer, u32 packet_index, const u32 packet_counts[2],
                               StreamPacket* location) {
  u8 buffer = current_buffer;
  if (packet_index >= packet_counts[buffer]) {
    packet_index -= packet_counts[buffer];
    buffer ^= 1;
    if (packet_index >= packet_counts[buffer]) {
      return false;
    }
  }
  *location = {buffer, packet_index};
  return true;
}

struct StreamAdvance {
  u32 buffers_finished = 0;
  bool found = false;
  u32 read_offset = 0;
  u32 pending_packet = 0;
};

template <typename FrameOffsetOf>
StreamAdvance AdvanceStream(u8 current_buffer, u32 packet_index, const u32 packet_counts[2],
                            const bool valid[2], FrameOffsetOf frame_offset_of) {
  StreamAdvance result;
  u8 buffer = current_buffer;
  while (result.buffers_finished < 2 && valid[buffer]) {
    for (; packet_index < packet_counts[buffer]; ++packet_index) {
      const u32 frame_offset = frame_offset_of(buffer, packet_index);
      if (frame_offset < kBitsPerPacket) {
        result.found = true;
        result.read_offset = packet_index * kBitsPerPacket + frame_offset;
        return result;
      }
    }
    packet_index -= packet_counts[buffer];
    buffer ^= 1;
    ++result.buffers_finished;
  }
  result.pending_packet = packet_index;
  return result;
}

}  // namespace rex::kernel::xma
