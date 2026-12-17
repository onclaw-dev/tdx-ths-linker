#include "http_transport.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cassert>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>

#undef assert
#define assert(condition)                                                     \
  do {                                                                        \
    if (!(condition)) {                                                       \
      std::cerr << "Assertion failed: " #condition " at " << __FILE__ << ':' \
                << __LINE__ << '\n';                                          \
      std::abort();                                                           \
    }                                                                         \
  } while (false)

namespace {

struct SocketPair {
  SOCKET client = INVALID_SOCKET;
  SOCKET server = INVALID_SOCKET;
};

SocketPair ConnectPair() {
  const auto listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  assert(listener != INVALID_SOCKET);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  address.sin_port = 0;
  assert(bind(listener, reinterpret_cast<sockaddr*>(&address),
              sizeof(address)) == 0);
  assert(listen(listener, 1) == 0);
  int length = sizeof(address);
  assert(getsockname(listener, reinterpret_cast<sockaddr*>(&address),
                     &length) == 0);
  SocketPair pair;
  pair.client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  assert(pair.client != INVALID_SOCKET);
  assert(connect(pair.client, reinterpret_cast<sockaddr*>(&address),
                 sizeof(address)) == 0);
  pair.server = accept(listener, nullptr, nullptr);
  closesocket(listener);
  assert(pair.server != INVALID_SOCKET);
  return pair;
}

void Close(SocketPair pair) {
  if (pair.client != INVALID_SOCKET) closesocket(pair.client);
  if (pair.server != INVALID_SOCKET) closesocket(pair.server);
}

}  // namespace

int main() {
  WSADATA data{};
  assert(WSAStartup(MAKEWORD(2, 2), &data) == 0);

  auto partial = ConnectPair();
  assert(onclaw_tdx_ths::http::ConfigureClient(partial.server, 80));
  constexpr char fragment[] = "GET /v1/health HTTP/1.1\r\n";
  assert(send(partial.client, fragment, sizeof(fragment) - 1, 0) > 0);
  const auto started = std::chrono::steady_clock::now();
  std::string raw;
  assert(!onclaw_tdx_ths::http::ReceiveRequest(partial.server, 32768, &raw));
  const auto elapsed = std::chrono::steady_clock::now() - started;
  assert(elapsed >= std::chrono::milliseconds(40));
  assert(elapsed < std::chrono::milliseconds(500));
  Close(partial);

  auto complete = ConnectPair();
  assert(onclaw_tdx_ths::http::ConfigureClient(complete.server, 80));
  constexpr char request[] =
      "GET /v1/health HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
  assert(send(complete.client, request, sizeof(request) - 1, 0) > 0);
  assert(onclaw_tdx_ths::http::ReceiveRequest(complete.server, 32768, &raw));
  assert(raw == request);
  Close(complete);

  WSACleanup();
  return 0;
}
