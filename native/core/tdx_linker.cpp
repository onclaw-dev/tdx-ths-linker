#include <windows.h>

#include <charconv>

#include "linker.h"

namespace onclaw_tdx_ths {
std::optional<std::uint32_t> TdxLinker::StockMessage(std::string_view code) {
  // Alias conversion retains the Shanghai market despite the leading zeros.
  if (code == "1A0001") return 7000001;
  if (code == "1B0688") return 7000688;
  if (code.size() != 6) return std::nullopt;
  std::uint32_t number = 0;
  const auto end = code.data() + code.size();
  const auto parsed = std::from_chars(code.data(), end, number);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;

  const auto pair = code.substr(0, 2);
  const auto group = code.substr(0, 3);
  if (code[0] == '6' || code == "999999" ||
      group == "880" || group == "881" || group == "888" ||
      group == "110" || group == "111" || group == "113" || group == "118" ||
      pair == "50" || pair == "51" || pair == "52" || pair == "56" || pair == "58")
    return 7000000 + number;
  if (code[0] == '0' || code[0] == '3' ||
      group == "123" || group == "127" || group == "128" ||
      pair == "15" || pair == "16" || pair == "18")
    return 6000000 + number;
  // Beijing instruments (899 and 920) and the legacy numeric fallback.
  return 4000000 + number;
}

bool TdxLinker::Dispatch(const std::string& code, std::string* error,
                         std::uint32_t* win32Error, std::uint64_t&) {
  const auto value = StockMessage(code);
  if (!value) {
    *error = "invalid tdx command code";
    return false;
  }
  const auto message = RegisterWindowMessageA("stock");
  if (!message || !PostMessageA(HWND_BROADCAST, message, *value, 0)) {
    *win32Error = GetLastError();
    *error = "failed to dispatch tdx command";
    return false;
  }
  return true;
}

}  // namespace onclaw_tdx_ths
