#include <windows.h>

#include <algorithm>
#include <chrono>

#include "linker.h"

namespace onclaw_tdx_ths {
bool TdxLinker::Dispatch(const std::string& code, std::string* error,
                         std::uint32_t* win32Error, std::uint64_t&) {
  const std::string value =
      (code[0] == '6' ? "7"
                      : ((code[0] == '0' || code[0] == '3') ? "6" : "4")) +
      code;
  const auto message = RegisterWindowMessageA("stock");
  try {
    if (!message || !PostMessageA(HWND_BROADCAST, message,
                                  static_cast<WPARAM>(std::stoul(value)), 0)) {
      *win32Error = GetLastError();
      *error = "failed to dispatch tdx command";
      return false;
    }
  } catch (...) {
    *error = "invalid tdx command code";
    return false;
  }
  return true;
}

}  // namespace onclaw_tdx_ths
