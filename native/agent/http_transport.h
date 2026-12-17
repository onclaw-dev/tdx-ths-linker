#pragma once

#include <winsock2.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace onclaw_tdx_ths::http {

bool ConfigureClient(SOCKET client, std::uint32_t timeoutMs);
bool ReceiveRequest(SOCKET client, std::size_t maxBytes, std::string* raw);

}  // namespace onclaw_tdx_ths::http
