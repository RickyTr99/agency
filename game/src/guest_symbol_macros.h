#pragma once

// These definitions replace the ones of the generated code (crackdown_pch.h): every function stays in a section of its
// own, and the hooks (guest_binding.h) can name a function from its address.

#define CRACKDOWN_GUEST_JOIN_(a, b) a##b
#define CRACKDOWN_GUEST_JOIN(a, b) CRACKDOWN_GUEST_JOIN_(a, b)
#define CRACKDOWN_GUEST_STR_(x) #x
#define CRACKDOWN_GUEST_STR(x) CRACKDOWN_GUEST_STR_(x)

#define DECLARE_REX_FUNC(name) \
  REX_EXTERN(name);            \
  REX_EXTERN(CRACKDOWN_GUEST_JOIN(__imp__, name))

#define DEFINE_REX_FUNC(name)                                                     \
  __attribute__((alias("__imp__" CRACKDOWN_GUEST_STR(name))))                     \
  __attribute__((weak, noinline)) extern "C" REX_FUNC(name);                      \
  REX_EXTERN(CRACKDOWN_GUEST_JOIN(__imp__, name))
