// Clean-room HLE64 implementations of vcruntime140.dll exports missing from SwARc.

#include "win32/hle.h"
#include "x86/runtime.h"

namespace recomp::hle {
namespace {

// _se_translator_function _set_se_translator(_se_translator_function fn)
// Stores the per-thread translator pointer and returns the previous one.
HLE64("vcruntime140.dll", _set_se_translator, kCdecl) {
  static thread_local gaddr t_translator = 0;
  const gaddr prev = t_translator;
  t_translator = Arg(c, 0);
  return prev;
}

}  // namespace
}  // namespace recomp::hle
