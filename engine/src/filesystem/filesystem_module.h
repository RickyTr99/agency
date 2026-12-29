#pragma once

#include <array>
#include <format>
#include <functional>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include <rex/filesystem/file_system.h>
#include <rex/filesystem/file_system_factory.h>
#include <rex/logging/log_category.h>
#include <rex/logging/logger.h>
#include <rex/memory/host.h>
#include <rex/module.h>

#include "filesystem/container.h"
#include "filesystem/file_system.h"
#include "filesystem/xdbf_title_data.h"
#include "filesystem/xex_image.h"
#include <rex/kernel/types/xex.h>

REXLOG_TABLE(kFileSystemLog, filesystem)

namespace rex::filesystem {

class FileSystemModule final : public Module, public IFileSystemFactory {
 public:
  REX_MODULE_NAME("rexfilesystem")
  REX_SERVES(::rex::filesystem::IFileSystemFactory)
  REX_NEEDS(ILogger)

  [[nodiscard]] Result<void> Connect(IInterfaceFactory& factory) override {
    memory::SetTagName(kFilesystem, "Filesystem");
    logger_ = factory.Get<ILogger>();
    return logger_->AddCategories(log::kFileSystemLog);
  }

  void Disconnect() override {
    logger_->RemoveCategories(log::kFileSystemLog);
    logger_ = nullptr;
  }

  std::unique_ptr<IFileSystem> Create() override { return std::make_unique<FileSystem>(); }

  Result<std::unique_ptr<IXEXImage>> ParseXEX(std::span<const u8> file) override {
    auto image = XEXImage::Parse(file);
    if (!image) {
      return Err<std::unique_ptr<IXEXImage>>(image.error());
    }
    return std::unique_ptr<IXEXImage>(std::make_unique<XEXImage>(std::move(*image)));
  }

  Result<std::unique_ptr<IContainerImage>> OpenContainer(
      const std::filesystem::path& path) override {
    auto container = Container::Open(path);
    if (!container) {
      return Err<std::unique_ptr<IContainerImage>>(container.error());
    }
    return std::unique_ptr<IContainerImage>(std::make_unique<Container>(std::move(*container)));
  }

  std::unique_ptr<IXDBFTitleData> OpenXDBF(const u8* data, size_t data_size) override {
    return std::make_unique<XDBFTitleData>(data, data_size);
  }

  Result<XEXTitleXDBF> OpenXEXTitleXDBF(std::span<const u8> xex_file) override {
    auto parsed = XEXImage::Parse(xex_file);
    if (!parsed) {
      return Err<XEXTitleXDBF>(parsed.error());
    }
    XEXImage& image = *parsed;
    const auto* execution =
        image.GetOptHeader<kernel::XEXOptExecutionInfo>(kernel::kXEXHeaderExecutionInfo);
    const auto* resources =
        image.GetOptHeader<kernel::XEXOptResourceInfo>(kernel::kXEXHeaderResourceInfo);
    const std::optional<u32> base = image.GetOptHeaderValue(kernel::kXEXHeaderImageBaseAddress);
    if (!execution || !resources || !base) {
      return Err<XEXTitleXDBF>(ErrorCategory::kNotFound,
                               "the XEX has no execution info, resource table or base address");
    }
    const std::span<const u8> header = image.GetHeaderBytes();
    const u8* table = reinterpret_cast<const u8*>(resources);
    const u8* header_end = header.data() + header.size();
    const u32 table_size = static_cast<u32>(resources->size);
    if (table < header.data() || static_cast<size_t>(header_end - table) < sizeof(be_u32) ||
        table_size < sizeof(be_u32) || table_size > static_cast<size_t>(header_end - table)) {
      return Err<XEXTitleXDBF>(ErrorCategory::kFormat,
                               "the XEX resource table lies outside the header");
    }
    XEXTitleXDBF out;
    out.title_id = static_cast<u32>(execution->title_id);
    const std::string name = std::format("{:08X}", out.title_id);
    const size_t count = (table_size - sizeof(be_u32)) / sizeof(kernel::XEXResource);
    const kernel::XEXResource* found = nullptr;
    for (size_t i = 0; i < count; ++i) {
      if (std::string_view(resources->resources[i].name, 8) == name) {
        found = &resources->resources[i];
        break;
      }
    }
    if (!found) {
      return Err<XEXTitleXDBF>(ErrorCategory::kNotFound, "the XEX has no title resource");
    }
    constexpr u32 kMaxImageSize = 512u * 1024u * 1024u;
    const u32 image_size = image.GetImageSize();
    if (image_size == 0 || image_size > kMaxImageSize) {
      return Err<XEXTitleXDBF>(ErrorCategory::kFormat, "the XEX image size is not usable");
    }
    std::vector<u8> decoded(image_size);
    if (auto result = image.Decode(xex_file, decoded); !result) {
      return Err<XEXTitleXDBF>(result.error());
    }
    const u32 address = static_cast<u32>(found->address);
    const u32 size = static_cast<u32>(found->size);
    if (address < *base || size == 0 ||
        static_cast<u64>(address - *base) + size > decoded.size()) {
      return Err<XEXTitleXDBF>(ErrorCategory::kFormat, "the title resource lies outside the image");
    }
    const u8* first = decoded.data() + (address - *base);
    out.data.assign(first, first + size);
    out.xdbf = std::make_unique<XDBFTitleData>(out.data.data(), out.data.size());
    if (!out.xdbf->IsValid()) {
      return Err<XEXTitleXDBF>(ErrorCategory::kFormat, "the title resource is not a valid XDBF");
    }
    return out;
  }

  Result<PEInfo> ParsePE(std::span<const u8> image) override { return filesystem::ParsePE(image); }

  std::optional<XEXOptHeaderEntry> FindXEXOptHeader(std::span<const u8> header,
                                                    kernel::XEXHeaderKey key) override {
    return FindOptHeaderEntry(header, key);
  }

  Result<XContentPackageHeader> ReadPackageHeader(std::span<const u8> bytes) override {
    return ReadSTFSHeader(bytes);
  }

  Result<XContentPackageHeader> ReadPackageHeader(const std::filesystem::path& path) override {
    return ReadSTFSHeader(path);
  }

  Result<std::array<u8, 0x14>> ReadImageDigest(IFileSystemProvider& source,
                                               std::string_view entry) override {
    auto open = [&source](std::string_view path) -> Result<HeaderSource> {
      auto reader = source.Open(path);
      if (!reader) {
        return Err<HeaderSource>(reader.error());
      }
      std::shared_ptr<IFileReader> file = std::move(*reader);
      return HeaderSource{file->GetSize(), [file](std::span<u8> buffer, u64 offset) {
                            return file->Read(buffer, offset);
                          }};
    };
    const std::string patch_path = std::string(entry) + "p";
    return ReadDigest(open, entry,
                      source.Stat(patch_path) ? std::string_view(patch_path) : std::string_view());
  }

  Result<std::array<u8, 0x14>> ReadImageDigest(IFileSystem& files, std::string_view path,
                                               std::string_view patch_override) override {
    auto open = [&files](std::string_view file_path) -> Result<HeaderSource> {
      auto opened = files.Open(file_path, OpenOptions{});
      if (!opened) {
        return Err<HeaderSource>(opened.error());
      }
      std::shared_ptr<IFile> file = std::move(opened->file);
      return HeaderSource{file->GetInfo().size, [file](std::span<u8> buffer, u64 offset) {
                            return file->Read(buffer, offset);
                          }};
    };
    if (!patch_override.empty()) {
      return ReadDigest(open, path, patch_override);
    }
    const std::string patch_path = std::string(path) + "p";
    return ReadDigest(open, path,
                      files.Stat(patch_path) ? std::string_view(patch_path) : std::string_view());
  }

 private:
  struct HeaderSource {
    u64 size = 0;
    std::function<Result<size_t>(std::span<u8> buffer, u64 offset)> read;
  };

  static Result<XEXImage> ReadHeaders(const HeaderSource& source) {
    constexpr size_t kPrefixSize = 0x18;
    alignas(4) std::array<u8, kPrefixSize> prefix{};
    auto got = source.read(prefix, 0);
    if (!got) {
      return Err<XEXImage>(got.error());
    }
    if (*got < prefix.size()) {
      return Err<XEXImage>(
          BuildError(FileSystemError::kCorrupt, "the executable is shorter than an XEX header"));
    }
    const u32 header_size = reinterpret_cast<const kernel::XEXHeader*>(prefix.data())->header_size;
    if (header_size < kPrefixSize || header_size > source.size) {
      return Err<XEXImage>(
          BuildError(FileSystemError::kCorrupt, "the XEX header size is out of range"));
    }
    std::vector<u8> header(header_size);
    got = source.read(header, 0);
    if (!got) {
      return Err<XEXImage>(got.error());
    }
    if (*got < header.size()) {
      return Err<XEXImage>(
          BuildError(FileSystemError::kCorrupt, "the executable is shorter than its XEX header"));
    }
    return XEXImage::Parse(header);
  }

  template <typename Open>
  static Result<std::array<u8, 0x14>> ReadDigest(Open& open, std::string_view path,
                                                 std::string_view patch_path) {
    auto source = open(path);
    if (!source) {
      return Err<std::array<u8, 0x14>>(source.error());
    }
    auto image = ReadHeaders(*source);
    if (!image) {
      return Err<std::array<u8, 0x14>>(image.error());
    }
    if (patch_path.empty()) {
      return image->GetSecurity().section_digest;
    }
    auto patch_source = open(patch_path);
    if (!patch_source) {
      return Err<std::array<u8, 0x14>>(patch_source.error());
    }
    auto patch = ReadHeaders(*patch_source);
    if (!patch) {
      return Err<std::array<u8, 0x14>>(patch.error());
    }
    auto patched = image->ApplyHeaderDelta(*patch);
    if (!patched) {
      return Err<std::array<u8, 0x14>>(patched.error());
    }
    return (*patched)->GetSecurity().section_digest;
  }

  ILogger* logger_ = nullptr;
};

}  // namespace rex::filesystem
