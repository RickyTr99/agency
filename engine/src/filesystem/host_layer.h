/**
 * @file        filesystem/host_layer.h
 * @brief       A host folder as a layer
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 *
 * @remarks     Derived from Xenia's xenia/vfs/devices/host_path_device.h and host_path_entry.h
 *              (Ben Vanik, 2020).
 */

#pragma once

#include <filesystem>
#include <memory>
#include <string_view>
#include <vector>

#include "filesystem/host_file.h"
#include "filesystem/layer.h"

namespace rex::filesystem {

/**
 * Reports whether a name is one Windows treats as a device whatever its extension, such as NUL,
 * con.txt or COM1. Compares by name only and never touches the host.
 */
bool IsReservedDeviceName(std::string_view name);

/**
 * Reports whether a name is one path component the layer serves: not empty, not made only of dots,
 * without separators, wildcard or stream characters or control characters, and on Windows not a device
 * name and not ending in a dot or a space.
 */
bool IsHostName(std::string_view name);

/** Serves a host folder. A path is looked up on the host at each call. */
class HostLayer final : public Layer {
 public:
  /**
   * @param root The host folder.
   * @param writable True to create, write, move and remove files.
   * @param hides_bookkeeping True to hide the whiteout file and the copies in progress of a write
   *        folder from List and Stat.
   */
  HostLayer(std::filesystem::path root, bool writable, bool hides_bookkeeping);

  [[nodiscard]] bool IsWritable() const override { return writable_; }
  [[nodiscard]] bool CanChange() const override { return true; }
  [[nodiscard]] VolumeStat GetVolume() const override;
  [[nodiscard]] Result<LayerEntry> Stat(std::string_view path) override;
  [[nodiscard]] Result<std::vector<LayerEntry>> List(std::string_view path) override;
  [[nodiscard]] Result<std::unique_ptr<NodeStream>> Open(std::string_view path,
                                                         Access access) override;
  [[nodiscard]] Result<LayerEntry> Create(std::string_view path,
                                          FileAttributes attributes) override;
  [[nodiscard]] Result<void> Remove(std::string_view path) override;
  [[nodiscard]] Result<void> Move(std::string_view from, std::string_view to,
                                  bool replace_existing) override;
  [[nodiscard]] Result<void> Truncate(std::string_view path) override;

 private:
  [[nodiscard]] std::filesystem::path HostPath(std::string_view path) const;
  [[nodiscard]] bool IsHidden(std::string_view path) const;
  [[nodiscard]] LayerEntry MakeEntry(const HostFileStat& info) const;

  std::filesystem::path root_;
  bool writable_;
  bool hides_bookkeeping_;
};

}  // namespace rex::filesystem
