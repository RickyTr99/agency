#include "audio_pcm_firewall.h"

#include <algorithm>

#include <rex/logging/log_category.h>
#include <rex/ppc/context.h>
#include <rex/ppc/hook.h>
#include <rex/memory/mapped_ptr.h>

#include "guest_hooks.h"
#include "guest_memory.h"

// Codegen midasm hook before the XAudioSubmitRenderDriverFrame call of the mixer callback.
void crackdown_audio_pcm_firewall(PPCRegister& samples) {
  uint8_t* base = crackdown::guest::Membase();
  uint8_t* frame = rex::memory::GuestPtr<uint8_t*>(base, samples.u32);
  crackdown::PcmFirewallCounts counts;
  crackdown::SanitizeBigEndianPcm(frame, crackdown::kPcmFirewallSamples, counts);
}

// The title's stereo reverb feeds on its own output, so one NaN from a voice kept the front channels, and with them the
// movies, silent until a restart. r4 is the input buffer: channel count at +13, samples at +20, 256 per channel.
void crackdown::hooks::AudioReverb(PPCContext& ctx, uint8_t* base, GuestFunction original) {
  if (guest::Plausible(ctx.r4.u32)) {
    const uint32_t channels = std::min<uint32_t>(guest::Load8(base, ctx.r4.u32 + 13), 2);
    const uint32_t samples = guest::Load32(base, ctx.r4.u32 + 20);
    if (guest::Plausible(samples)) {
      const size_t muted = MuteInvalidBigEndianPcm(rex::memory::GuestPtr<uint8_t*>(base, samples), channels * 256);
      static uint32_t reports = 0;
      if (muted && reports < 20) {
        ++reports;
        REXLOG_WARN("Audio reverb: {} invalid samples muted in {} channels", muted, channels);
      }
    }
  }
  original(ctx, base);
}
