#include "http_transport.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <limits>

namespace onclaw_tdx_ths::http {
namespace {

std::string Lower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char ch) {
                   return static_cast<char>(std::tolower(ch));
                 });
  return value;
}

bool Complete(const std::string& raw, std::size_t maxBytes) {
  const auto headers = raw.find("\r\n\r\n");
  if (headers == std::string::npos) return false;
  const auto lower = Lower(raw.substr(0, headers));
  const auto marker = lower.find("content-length:");
  if (marker == std::string::npos) return true;
  const auto valueAt = marker + 15;
  char* end = nullptr;
  const auto length = std::strtoull(lower.c_str() + valueAt, &end, 10);
  if (end == lower.c_str() + valueAt ||
      length > (std::numeric_limits<std::size_t>::max)() ||
      length > maxBytes) {
    return false;
  }
  return raw.size() >= headers + 4 + static_cast<std::size_t>(length);
}

}  // namespace

bool ConfigureClient(SOCKET client, std::uint32_t timeoutMs) {
  const DWORD timeout = timeoutMs;
  return setsockopt(client, SOL_SOCKET, SO_RCVTIMEO,
                    reinterpret_cast<const char*>(&timeout),
                    sizeof(timeout)) != SOCKET_ERROR &&
         setsockopt(client, SOL_SOCKET, SO_SNDTIMEO,
                    reinterpret_cast<const char*>(&timeout),
                    sizeof(timeout)) != SOCKET_ERROR;
}

bool ReceiveRequest(SOCKET client, std::size_t maxBytes, std::string* raw) {
  raw->clear();
  char buffer[4096];
  while (raw->size() < maxBytes) {
    const auto remaining = maxBytes - raw->size();
    const auto wanted = static_cast<int>((std::min)(remaining, sizeof(buffer)));
    const auto count = recv(client, buffer, wanted, 0);
    if (count <= 0) return false;
    raw->append(buffer, static_cast<std::size_t>(count));
    if (Complete(*raw, maxBytes)) return true;
  }
  return false;
}

}  // namespace onclaw_tdx_ths::http
