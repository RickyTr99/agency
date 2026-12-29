#include "native_guest.h"

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <bit>
#include <fstream>

#include <rex/logging/log_category.h>
#include <rex/ppc/hook.h>

#include "guest_hooks.h"
#include "guest_memory.h"
#include "setting_access.h"

namespace crackdown::native {
namespace {

using guest::Load32;
using guest::LoadFloat;
using guest::Store32;

// Offsets in the Direct3D device.
constexpr uint32_t kWritePosition = 48, kWriteLimit = 56, kSurfaceInfo = 10240, kColorInfo = 10244, kDepthInfo = 10248,
                   kScissorEnabled = 11576, kColorSurface = 12160, kDepthSurface = 12176, kViewport = 12368,
                   kScissor = 12396;
// Same values as NativeRenderer in the engine.
constexpr uint32_t kClearMagic = 0x4E434C52, kClearWords = 15;

}  // namespace

bool Enabled() {
  // The engine goes back to the emulation when it cannot read the package.
  static const bool enabled = std::ifstream(SettingText("gpu.xenos.native_shaders")).good();
  return enabled;
}

void UseSingleTile(uint8_t* base) {
  if (!Enabled()) return;
  // Tile counts {2, 1}: the first belongs to the 2x MSAA mode the game uses.
  for (const uint32_t address : {0x82071C30u, 0x8206F2F0u}) {
    if (Load32(base, address) != 2) continue;
    // This table is in the read-only part of the title image.
    const uintptr_t size = uintptr_t(sysconf(_SC_PAGESIZE));
    void* const page = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(base + address) & ~(size - 1));
    if (mprotect(page, size, PROT_READ | PROT_WRITE) != 0) {
      REXLOG_ERROR("Native: tile count at {:08X} cannot be changed", address);
      continue;
    }
    Store32(base, address, 1);
    mprotect(page, size, PROT_READ);
  }
  // Bottom of the first tile, rectangle {0, 0, 1280, 484}.
  for (const uint32_t address : {0x82BA7034u, 0x82BA707Cu, 0x82BAA340u, 0x82BAA374u}) {
    const uint32_t bottom = Load32(base, address);
    if (bottom == 484) {
      Store32(base, address, 720);
    } else if (bottom != 720) {
      REXLOG_ERROR("Native: tile table {:08X} holds {}", address, bottom);
    }
  }
}

void WriteClear(PPCContext& ctx, uint8_t* base) {
  const uint32_t device = ctx.r3.u32, rectangle = ctx.r5.u32, color = ctx.r6.u32, stencil = ctx.r8.u32;
  const float depth = float(ctx.f1.f64);
  uint32_t flags = ctx.r4.u32;
  if (!Load32(base, device + kColorSurface)) flags &= ~0xFu;
  if (!Load32(base, device + kDepthSurface)) flags &= ~0x30u;
  if (!flags) return;
  std::array<int32_t, 4> area{int32_t(LoadFloat(base, device + kViewport)), int32_t(LoadFloat(base, device + kViewport + 4)), 0, 0};
  area[2] = area[0] + int32_t(LoadFloat(base, device + kViewport + 8));
  area[3] = area[1] + int32_t(LoadFloat(base, device + kViewport + 12));
  const auto intersect = [&](uint32_t address) {
    for (uint32_t i = 0; i < 4; ++i) {
      const int32_t edge = int32_t(Load32(base, address + i * 4));
      area[i] = i < 2 ? std::max(area[i], edge) : std::min(area[i], edge);
    }
  };
  if (rectangle) intersect(rectangle);
  if (Load32(base, device + kScissorEnabled)) intersect(device + kScissor);
  if (area[0] >= area[2] || area[1] >= area[3]) return;

  std::array<uint32_t, kClearWords + 1> packet{0xC0001000u | (kClearWords - 1) << 16, kClearMagic, flags};
  for (uint32_t i = 0; i < 4; ++i) packet[3 + i] = uint32_t(area[i]);
  for (uint32_t i = 0; i < 4; ++i) packet[7 + i] = color ? Load32(base, color + i * 4) : 0;
  packet[11] = std::bit_cast<uint32_t>(depth);
  packet[12] = stencil;
  packet[13] = Load32(base, device + kSurfaceInfo);
  packet[14] = Load32(base, device + kColorInfo);
  packet[15] = Load32(base, device + kDepthInfo);
  if (Load32(base, device + kWritePosition) > Load32(base, device + kWriteLimit)) {
    PPCContext call = ctx;
    submit_commands(call, base);
  }
  // The position is that of the last word written.
  uint32_t position = Load32(base, device + kWritePosition);
  for (const uint32_t word : packet) Store32(base, position += 4, word);
  Store32(base, device + kWritePosition, position);
}

}  // namespace crackdown::native

void crackdown::hooks::CreateScreenTextures(PPCContext& ctx, uint8_t* base, GuestFunction original) {
  native::UseSingleTile(base);
  original(ctx, base);
}

void crackdown::hooks::CreateDeviceSurfaces(PPCContext& ctx, uint8_t* base, GuestFunction original) {
  native::UseSingleTile(base);
  original(ctx, base);
}

void crackdown::hooks::Clear(PPCContext& ctx, uint8_t* base, GuestFunction original) {
  if (native::Enabled()) return native::WriteClear(ctx, base);
  original(ctx, base);
}

// Each change runs a fixed block of 24 points that only drains the Xbox GPU.
void crackdown::hooks::SetShaderGprAllocation(PPCContext& ctx, uint8_t* base, GuestFunction original) {
  if (native::Enabled()) return;
  original(ctx, base);
}
