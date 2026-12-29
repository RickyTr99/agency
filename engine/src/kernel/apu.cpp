#include "kernel/apu.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>

#include <rex/platform/perf.h>
#include <rex/logging/log_category.h>
#include <rex/apu/audio_driver.h>
#include <rex/kernel/title_runtime.h>
#include <rex/kernel/types/status.h>
#include <rex/kernel/function_dispatcher.h>
#include <rex/kernel/object/object_table.h>
#include <rex/kernel/thread_registry.h>
#include <rex/kernel/heap.h>
#include <rex/kernel/object/object.h>
#include <rex/kernel/object/kernel_thread.h>
#include <rex/platform/sync.h>

#include "kernel/thread_wait.h"
#include "kernel/xma/decoder.h"
#include "kernel/title_state.h"

namespace rex::kernel {

namespace {

constexpr std::chrono::milliseconds kWorkerShutdownTimeout{500};
constexpr std::chrono::milliseconds kCallbackExitTimeout{500};
constexpr u32 kDefaultQueuedFrames = 8;

void FadeOut(std::array<f32, rex::apu::kAudioFrameSamples>& frame) {
  constexpr u32 kSamples = rex::apu::kAudioChannelSamples;
  for (u32 channel = 0; channel < rex::apu::kAudioFrameChannels; ++channel) {
    for (u32 n = 0; n < kSamples; ++n) {
      frame[(channel * kSamples) + n] *=
          static_cast<f32>(kSamples - 1 - n) / static_cast<f32>(kSamples);
    }
  }
}

void DrainSemaphore(platform::Semaphore* semaphore) {
  while (platform::Wait(semaphore, false, std::chrono::milliseconds(0)) ==
         platform::WaitResult::kSuccess) {}
}

}  // namespace

APU::APU(TitleRuntime& runtime, rex::apu::IAudioSystem* audio)
    : runtime_(runtime),
      audio_(audio),
      queued_frames_(audio ? audio->GetSettings().max_queued_frames.Get() : kDefaultQueuedFrames) {
  for (u32 i = 0; i < kMaxClients; ++i) {
    semaphores_[i] = platform::Semaphore::Create(0, static_cast<i32>(queued_frames_));
    wait_handles_[i] = semaphores_[i].get();
  }
  shutdown_event_ = platform::Event::CreateAutoResetEvent(false);
  wait_handles_[kMaxClients] = shutdown_event_.get();
  xma_decoder_ = std::make_unique<XMADecoder>(StateOf(runtime).GetFunctionDispatcher());
  resume_event_ = platform::Event::CreateAutoResetEvent(false);
}

APU::~APU() {
  Shutdown();
}

Result<void> APU::Setup() {
  if (X_STATUS status = xma_decoder_->Setup(); status != X_STATUS_SUCCESS) {
    return Err(StatusError(status));
  }
  worker_running_ = true;
  auto thread = std::make_unique<KernelThread>(runtime_, 128 * 1024, 0, [this]() {
    WorkerMain();
    return 0;
  });
  thread->SetName("Audio Worker");
  auto launched = runtime_.GetThreadRegistry().Launch(std::move(thread));
  if (!launched) {
    worker_running_ = false;
    return std::unexpected(launched.error());
  }
  worker_thread_ = *launched;
  return Ok();
}

// False on timeout. The worker never waits on itself, so a callback may unregister its own client.
bool APU::WaitForCallbackExit(u32 index) {
  if (std::this_thread::get_id() == worker_id_.load(std::memory_order_acquire)) {
    return true;
  }
  const auto deadline = std::chrono::steady_clock::now() + kCallbackExitTimeout;
  while (running_client_.load(std::memory_order_acquire) == static_cast<i32>(index)) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    platform::SleepFor(std::chrono::milliseconds(1));
  }
  return true;
}

void APU::WorkerMain() {
  worker_id_.store(std::this_thread::get_id(), std::memory_order_release);
  // The device frees queue slots in bursts. Spacing callbacks just under the 5.33 ms frame duration
  // keeps the queue full without calling the title's mixer back to back, which returns silence.
  constexpr auto kCallbackInterval = std::chrono::microseconds(5333 * 39 / 40);
  std::array<std::chrono::steady_clock::time_point, kMaxClients> next_callback{};
  while (worker_running_) {
    auto result = platform::WaitAny(wait_handles_.data(), wait_handles_.size(), true,
                                    std::chrono::milliseconds(500));
    if (result.first == platform::WaitResult::kFailed) {
      REXAPU_WARN("Audio worker: WaitAny failed");
      continue;
    }

    if (result.first == platform::WaitResult::kSuccess && result.second == kMaxClients) {
      if (paused_) {
        pause_fence_.Signal();
        platform::Wait(resume_event_.get(), false);
      }
      continue;
    }

    bool pumped = false;
    if (result.first == platform::WaitResult::kSuccess) {
      const auto index = result.second;
      u32 client_callback;
      u32 client_callback_arg;
      {
        std::lock_guard lock(mutex_);
        client_callback = clients_[index].callback;
        client_callback_arg = clients_[index].wrapped_callback_arg;
      }
      if (client_callback) {
        if (audio_ && audio_->GetSettings().callback_pacing.Get()) {
          auto now = std::chrono::steady_clock::now();
          if (now < next_callback[index]) {
            platform::SleepFor(
                std::chrono::duration_cast<std::chrono::microseconds>(next_callback[index] - now));
            now = std::chrono::steady_clock::now();
          }
          // A late wake keeps the schedule so the average rate holds; after a stall it restarts from
          // now instead of catching up in a burst.
          next_callback[index] =
              std::max(next_callback[index] + kCallbackInterval, now + kCallbackInterval / 2);
        }
        {
          // The client may have been unregistered or the worker stopped during the pacing delay.
          std::lock_guard lock(mutex_);
          if (!worker_running_ || !clients_[index].in_use ||
              clients_[index].callback != client_callback ||
              clients_[index].wrapped_callback_arg != client_callback_arg) {
            next_callback[index] = {};
            continue;
          }
          running_client_.store(static_cast<i32>(index), std::memory_order_release);
        }
        struct RunningClientGuard {
          std::atomic<i32>& running;
          ~RunningClientGuard() { running.store(-1, std::memory_order_release); }
        } running_guard{running_client_};
        REX_PROFILE_SCOPE_TEXT("apu", "rex::kernel::APU->client_callback");
        u64 args[] = {client_callback_arg};
        StateOf(runtime_).GetFunctionDispatcher()->Execute(
            KernelThread::GetCallingThread()->GetThreadState(), client_callback, args,
            std::size(args));
      }
      pumped = true;
    }

    if (!worker_running_) {
      break;
    }

    if (!pumped) {
      REX_PROFILE_SCOPE_TEXT("apu", "Sleep");
      platform::SleepFor(std::chrono::milliseconds(500));
    }
  }
  worker_running_ = false;
}

void APU::StopWorker() {
  {
    std::lock_guard pause_lock(pause_mutex_);
    if (worker_running_) {
      xma_decoder_->Shutdown();
      worker_running_ = false;
      shutdown_event_->Set();
    }
    paused_ = false;
    if (parked_) {
      parked_ = false;
      resume_event_->Set();
    }
  }
  if (worker_thread_) {
    {
      if (ThreadPin pin = runtime_.GetThreadRegistry().FindByHandle(worker_thread_)) {
        pin->RequestStop();
        std::array<ThreadPin, 1> threads{std::move(pin)};
        WaitForThreadsToStop(threads, kWorkerShutdownTimeout, [](const ThreadPin&) {
          REXAPU_WARN("Audio worker still running after {} ms", kWorkerShutdownTimeout.count());
        });
      }
    }
    CloseOwned(runtime_.GetObjectTable(), worker_thread_);
    worker_thread_ = 0;
  }
}

void APU::Shutdown() {
  StopWorker();
  // Streams close outside the lock, so closing one cannot wait on a thread that needs the lock.
  std::array<Client, kMaxClients> detached{};
  {
    std::lock_guard lock(mutex_);
    for (u32 i = 0; i < kMaxClients; ++i) {
      if (!clients_[i].in_use) {
        continue;
      }
      detached[i] = clients_[i];
      clients_[i] = {};
      DrainSemaphore(semaphores_[i].get());
    }
  }
  for (const Client& client : detached) {
    if (!client.in_use) {
      continue;
    }
    audio_->CloseStream(client.stream);
    if (client.wrapped_callback_arg) {
      StateOf(runtime_).GetAddressSpace()->SystemHeapFree(client.wrapped_callback_arg);
    }
  }
}

Result<u32> APU::RegisterClient(u32 callback, u32 callback_arg) {
  if (!audio_) {
    REXAPU_ERROR("the program has no audio system, a render client is refused");
    return Err<u32>(StatusError(X_STATUS_UNSUCCESSFUL));
  }
  std::lock_guard lock(mutex_);
  auto free = std::ranges::find_if(clients_, [](const Client& c) { return !c.in_use; });
  if (free == clients_.end()) {
    return Err<u32>(StatusError(X_STATUS_NO_MEMORY));
  }
  const u32 index = static_cast<u32>(free - clients_.begin());
  platform::Semaphore* semaphore = semaphores_[index].get();
  auto stream = audio_->OpenStream([semaphore] { semaphore->Release(1, nullptr); });
  if (!stream) {
    REXAPU_ERROR("the audio system refused a stream, {}", stream.error().message);
    return Err<u32>(StatusError(X_STATUS_UNSUCCESSFUL));
  }
  semaphore->Release(static_cast<i32>(queued_frames_), nullptr);
  const u32 ptr = StateOf(runtime_).GetAddressSpace()->SystemHeapAlloc(0x4);
  *StateOf(runtime_).GetAddressSpace()->TranslateVirtual<be_u32*>(ptr) = callback_arg;
  *free = {*stream, callback, callback_arg, ptr, true};
  return index;
}

void APU::UnregisterClient(u32 index) {
  REX_PROFILE_SCOPE("apu");
  std::unique_lock lock(mutex_);
  if (index >= kMaxClients || !clients_[index].in_use) {
    return;
  }
  // No new dispatch starts, then a running callback must return before its argument is freed.
  clients_[index].callback = 0;
  lock.unlock();
  if (!WaitForCallbackExit(index)) {
    REXAPU_WARN("Audio client {} callback did not return within {} ms", index,
                kCallbackExitTimeout.count());
  }
  lock.lock();
  if (!clients_[index].in_use) {
    return;
  }
  const Client detached = clients_[index];
  clients_[index] = {};
  DrainSemaphore(semaphores_[index].get());
  lock.unlock();
  audio_->CloseStream(detached.stream);
  if (detached.wrapped_callback_arg) {
    StateOf(runtime_).GetAddressSpace()->SystemHeapFree(detached.wrapped_callback_arg);
  }
}

void APU::SubmitFrame(u32 index, u32 samples_ptr) {
  REX_PROFILE_SCOPE("apu");
  std::lock_guard lock(mutex_);
  if (index >= kMaxClients || !clients_[index].in_use) {
    return;
  }
  Client& client = clients_[index];
  const bool silenced = silenced_.load(std::memory_order_acquire);
  std::array<f32, rex::apu::kAudioFrameSamples> frame{};
  if (!silenced || !client.faded) {
    const auto* samples =
        StateOf(runtime_).GetAddressSpace()->TranslateVirtual<const be_f32*>(samples_ptr);
    for (size_t i = 0; i < frame.size(); ++i) {
      frame[i] = samples[i];
    }
    if (silenced) {
      FadeOut(frame);
      client.faded = true;
    }
  }
  if (auto submitted = audio_->Submit(client.stream, frame); !submitted && !client.refused_logged) {
    client.refused_logged = true;
    REXAPU_WARN("the audio system refused a frame for client {}, {}", index,
                submitted.error().message);
  }
}

void APU::Silence() {
  silenced_.store(true, std::memory_order_release);
}

u32 APU::GetOutputChannels() const {
  return audio_ ? audio_->GetOutputChannels() : 2;
}

void APU::SetPaused(bool paused) {
  std::lock_guard pause_lock(pause_mutex_);
  if (paused_ == paused) {
    return;
  }
  paused_ = paused;
  if (paused) {
    if (worker_running_) {
      shutdown_event_->Set();
      pause_fence_.Wait();
      parked_ = true;
    }
    xma_decoder_->Pause();
  } else {
    if (parked_) {
      parked_ = false;
      resume_event_->Set();
    }
    xma_decoder_->Resume();
  }
}

u32 APU::CountCredits(u32 index) {
  platform::Semaphore* semaphore = semaphores_[index].get();
  u32 count = 0;
  while (platform::Wait(semaphore, false, std::chrono::milliseconds(0)) ==
         platform::WaitResult::kSuccess) {
    ++count;
  }
  if (count > 0) {
    semaphore->Release(static_cast<i32>(count), nullptr);
  }
  return count;
}

bool APU::TakeCredit(u32 index) {
  return platform::Wait(semaphores_[index].get(), false, std::chrono::milliseconds(0)) ==
         platform::WaitResult::kSuccess;
}

}  // namespace rex::kernel
