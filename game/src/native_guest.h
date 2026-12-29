#pragma once

#include <cstdint>

#include <rex/ppc/context.h>

namespace crackdown::native {

// Direct3D function that hands the command buffer to the GPU and starts another one. Set by the guest bindings.
inline void (*submit_commands)(PPCContext&, uint8_t*) = nullptr;

// True when the renderer written for the game replaces the GPU emulation (gpu.xenos.native_shaders is set).
bool Enabled();

// Makes the game draw the screen in one tile of 1280x720. Runs before it creates its surfaces and textures.
void UseSingleTile(uint8_t* base);

// Sends a Direct3D clear to the renderer as a NOP packet, instead of rectangles over a reinterpreted surface.
void WriteClear(PPCContext& ctx, uint8_t* base);

}  // namespace crackdown::native
