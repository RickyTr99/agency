#include <rex/platform/thread.h>

#include <cassert>
#include <cstddef>
#include <cstdlib>

extern "C" void rex_android_fiber_switch(void* from, const void* to);

namespace rex::platform {

namespace {
thread_local Fiber* g_current_fiber = nullptr;
}  // namespace

Fiber* Fiber::GetCurrent() {
  return g_current_fiber;
}

Fiber* Fiber::ConvertCurrentThread() {
  auto* fiber = new Fiber();
  fiber->is_thread_fiber_ = true;
  g_current_fiber = fiber;
  return fiber;
}

Fiber* Fiber::Create(size_t stack_size, void (*entry)(void*), void* arg) {
  static_assert(sizeof(Context) == 192 && offsetof(Context, sp) == 96 &&
                offsetof(Context, fpcr) == 104 && offsetof(Context, fpsr) == 112 &&
                offsetof(Context, d) == 128);
  auto* fiber = new Fiber();
  fiber->stack_.resize(stack_size);
  fiber->entry_ = entry;
  fiber->arg_ = arg;
  fiber->context_.sp =
      reinterpret_cast<uintptr_t>(fiber->stack_.data() + fiber->stack_.size()) & ~uintptr_t(15);
  fiber->context_.x[11] = reinterpret_cast<uintptr_t>(&Fiber::Trampoline);
  asm volatile("mrs %0, fpcr" : "=r"(fiber->context_.fpcr));
  asm volatile("mrs %0, fpsr" : "=r"(fiber->context_.fpsr));
  return fiber;
}

void Fiber::Trampoline() {
  Fiber* fiber = g_current_fiber;
  fiber->entry_(fiber->arg_);
  // A guest fiber must switch or exit explicitly; it has no caller to return to.
  std::abort();
}

void Fiber::SwitchTo(Fiber* target) {
  Fiber* from = g_current_fiber;
  assert(from && target);
  g_current_fiber = target;
  rex_android_fiber_switch(&from->context_, &target->context_);
}

void Fiber::Destroy() {
  if (is_thread_fiber_) {
    g_current_fiber = nullptr;
  } else {
    assert(this != g_current_fiber);
  }
  delete this;
}

}  // namespace rex::platform
