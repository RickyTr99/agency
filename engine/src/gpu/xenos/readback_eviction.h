#pragma once

#include <cstddef>
#include <cstdint>

namespace rex::gpu {

// Over the entry cap even last frame's buffer is taken, so retire() must release behind the submission fence.
template <typename EntryMap, typename Retire>
void EvictReadbackEntries(EntryMap& entries, uint64_t current_frame, uint64_t max_age_frames, size_t max_entries,
                          Retire&& retire) {
  const uint64_t frame_floor = current_frame > max_age_frames ? current_frame - max_age_frames : 0;
  for (auto it = entries.begin(); it != entries.end();) {
    if (entries.size() <= max_entries && it->second.last_used_frame >= frame_floor) {
      ++it;
      continue;
    }
    retire(it->second);
    it = entries.erase(it);
  }
}

// Direct3D 12: each slot is one resource, released by the list once `submission` completes.
template <typename Entry, typename DeletionList>
void RetireReadbackResources(Entry& entry, uint64_t submission, DeletionList& resources) {
  for (uint32_t i = 0; i < 2; ++i) {
    if (!entry.buffers[i]) {
      continue;
    }
    if (entry.mapped_data[i]) {
      entry.buffers[i]->Unmap(0, nullptr);
    }
    resources.emplace_back(submission, entry.buffers[i]);
  }
}

// Vulkan: each slot is a buffer and its own allocation; buffers must be destroyed before their memory is freed.
template <typename Entry, typename Unmap, typename BufferList, typename MemoryList>
void RetireReadbackHandles(Entry& entry, uint64_t submission, Unmap&& unmap, BufferList& buffers,
                           MemoryList& memories) {
  for (uint32_t i = 0; i < 2; ++i) {
    if (entry.mapped_data[i] && entry.memories[i]) {
      unmap(entry.memories[i]);
    }
    if (entry.buffers[i]) {
      buffers.emplace_back(submission, entry.buffers[i]);
    }
    if (entry.memories[i]) {
      memories.emplace_back(submission, entry.memories[i]);
    }
  }
}

}  // namespace rex::gpu
