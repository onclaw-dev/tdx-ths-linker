#include <windows.h>
#include <shellapi.h>
#include <shlobj_core.h>
#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <future>
#include <optional>
#include <sstream>
#include <string>
#include <thread>

#include "linker_runtime.h"
#include "http_transport.h"
#include "resource.h"
#include "sectors.h"

#ifndef ONCLAW_TDX_THS_VERSION
#define ONCLAW_TDX_THS_VERSION "0.2.7"
#endif

namespace {
#ifdef ONCLAW_TEST_SESSION_ROOT
constexpr wchar_t kWindowClass[] = L"OnclawSectorFixtureWindow";
constexpr wchar_t kMutexName[] = L"Local\\OnclawSectorFixture";
constexpr unsigned short kPort = 17655;
#else
constexpr wchar_t kWindowClass[] = L"OnclawTdxThsAgentWindow";
constexpr wchar_t kMutexName[] = L"Local\\OnclawTdxThsAgent";
constexpr unsigned short kPort = 17654;
#endif
constexpr wchar_t kProtocol[] = L"onclaw-tdx-ths";
constexpr int kMaxRequestBytes = 32768;
constexpr std::uint32_t kClientIoTimeoutMs = 1000;
constexpr UINT kActivateMessage = WM_APP + 1;
constexpr char kAgentVersion[] = ONCLAW_TDX_THS_VERSION;

std::atomic<bool> running{true};
onclaw_tdx_ths::Runtime runtime;

std::string Utf8(const std::wstring& value) {
  if (value.empty()) return {};
  const auto size = WideCharToMultiByte(CP_UTF8, 0, value.data(),
                                        static_cast<int>(value.size()), nullptr,
                                        0, nullptr, nullptr);
  std::string result(size, 0);
  WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()),
                      result.data(), size, nullptr, nullptr);
  return result;
}

std::string Lower(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return value;
}

std::string Trim(std::string value) {
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())))
    value.erase(value.begin());
  while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())))
    value.pop_back();
  return value;
}

std::string UrlDecode(const std::string& value) {
  std::string result;
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '%' && i + 2 < value.size()) {
      char hex[3]{value[i + 1], value[i + 2], 0};
      char* end = nullptr;
      const auto parsed = std::strtoul(hex, &end, 16);
      if (end && !*end) {
        result.push_back(static_cast<char>(parsed));
        i += 2;
        continue;
      }
    }
    result.push_back(value[i] == '+' ? ' ' : value[i]);
  }
  return result;
}

bool ValidPercentEncoding(const std::string& value) {
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (value[i] != '%') continue;
    if (i + 2 >= value.size() ||
        !std::isxdigit(static_cast<unsigned char>(value[i + 1])) ||
        !std::isxdigit(static_cast<unsigned char>(value[i + 2])))
      return false;
    i += 2;
  }
  return true;
}

bool SafeIdentifier(const std::string& value) {
  return !value.empty() && value.size() <= 128 &&
         std::all_of(value.begin(), value.end(), [](unsigned char ch) {
           return std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' ||
                  ch == ':';
         });
}

bool Activate(const std::string& uri) {
  constexpr char prefix[] = "onclaw-tdx-ths://activate?";
  constexpr char slashPrefix[] = "onclaw-tdx-ths://activate/?";
  if (uri.size() > 2048) return false;
  std::size_t queryAt = 0;
  if (uri.rfind(prefix, 0) == 0)
    queryAt = sizeof(prefix) - 1;
  else if (uri.rfind(slashPrefix, 0) == 0)
    queryAt = sizeof(slashPrefix) - 1;
  else
    return false;

  const auto queryText = uri.substr(queryAt);
  if (queryText.empty() || queryText.front() == '&' || queryText.back() == '&')
    return false;

  std::string version;
  bool sawVersion = false, sawOrigin = false;
  std::stringstream query(queryText);
  std::string part;
  while (std::getline(query, part, '&')) {
    const auto equals = part.find('=');
    if (equals == std::string::npos || equals == 0) return false;
    const auto key = part.substr(0, equals);
    const auto encodedValue = part.substr(equals + 1);
    if (!ValidPercentEncoding(encodedValue)) return false;
    const auto value = UrlDecode(encodedValue);
    if (key == "v" && !sawVersion) {
      version = value;
      sawVersion = true;
    } else if (key == "origin" && !sawOrigin) {
      sawOrigin = true;
    } else {
      return false;
    }
  }
  return sawVersion && version == "1";
}

std::string JsonEscape(const std::string& value) {
  std::string result;
  for (const char ch : value) {
    if (ch == '"' || ch == '\\') result.push_back('\\');
    if (static_cast<unsigned char>(ch) >= 0x20) result.push_back(ch);
  }
  return result;
}

std::string JsonString(const std::string& body, const std::string& key) {
  const auto marker = "\"" + key + "\"";
  auto at = body.find(marker);
  if (at == std::string::npos) return {};
  at = body.find(':', at + marker.size());
  if (at == std::string::npos) return {};
  at = body.find('"', at + 1);
  if (at == std::string::npos) return {};
  std::string result;
  for (++at; at < body.size(); ++at) {
    if (body[at] == '"') return result;
    if (body[at] == '\\' && at + 1 < body.size()) ++at;
    result.push_back(body[at]);
  }
  return {};
}

bool JsonBool(const std::string& body, const std::string& key) {
  const auto marker = "\"" + key + "\"";
  const auto field = body.find(marker);
  if (field == std::string::npos) return false;
  const auto colon = body.find(':', field + marker.size());
  if (colon == std::string::npos) return false;
  const auto value = body.find_first_not_of(" \t\r\n", colon + 1);
  return value != std::string::npos && body.compare(value, 4, "true") == 0;
}

struct Request {
  std::string method;
  std::string path;
  std::string origin;
  std::string body;
};

bool ParseRequest(const std::string& raw, Request* request) {
  const auto headerEnd = raw.find("\r\n\r\n");
  if (headerEnd == std::string::npos) return false;
  std::istringstream stream(raw.substr(0, headerEnd));
  std::string line;
  if (!std::getline(stream, line)) return false;
  if (!line.empty() && line.back() == '\r') line.pop_back();
  std::istringstream first(line);
  std::string version;
  if (!(first >> request->method >> request->path >> version) ||
      version.rfind("HTTP/1.", 0) != 0)
    return false;
  std::size_t contentLength = 0;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const auto separator = line.find(':');
    if (separator == std::string::npos) continue;
    const auto key = Lower(Trim(line.substr(0, separator)));
    const auto value = Trim(line.substr(separator + 1));
    if (key == "origin") request->origin = value;
    else if (key == "content-length")
      contentLength = std::strtoul(value.c_str(), nullptr, 10);
  }
  if (contentLength > 16384 || headerEnd + 4 + contentLength > raw.size())
    return false;
  request->body = raw.substr(headerEnd + 4, contentLength);
  return true;
}

std::string EndpointJson(const onclaw_tdx_ths::EndpointState& value) {
  return "{\"name\":\"" + JsonEscape(value.name) + "\",\"code\":\"" +
         JsonEscape(value.code) + "\",\"health\":\"" +
         JsonEscape(value.health) + "\",\"lastError\":\"" +
         JsonEscape(value.lastError) + "\",\"updatedAt\":" +
         std::to_string(value.updatedAt) + ",\"lastScanAt\":" +
         std::to_string(value.lastScanAt) + ",\"lastResolvedOffset\":" +
         std::to_string(value.lastOffset) + ",\"available\":" +
         (value.available ? "true" : "false") + ",\"usingFallback\":" +
         (value.usingFallback ? "true" : "false") +
         ",\"directRead\":" + (value.directRead ? "true" : "false") +
         ",\"pid\":" + std::to_string(value.pid) + "}";
}

std::string StateJson() {
  const auto value = runtime.State();
  return "{\"initialized\":" + std::string(value.initialized ? "true" : "false") +
         ",\"isSupported\":true,\"active\":" +
         (value.active ? "true" : "false") + ",\"lastActivityAt\":" +
         std::to_string(value.lastActivityAt) + ",\"activityState\":\"" +
         JsonEscape(value.activityState) + "\",\"stateGeneration\":" +
         std::to_string(value.stateGeneration) + ",\"stale\":" +
         (value.stale ? "true" : "false") + ",\"refreshedAt\":" +
         std::to_string(value.refreshedAt) + ",\"runtimeHealth\":\"" +
         JsonEscape(value.runtimeHealth) + "\",\"licenseState\":\"" +
         JsonEscape(value.licenseState) + "\",\"message\":\"" +
         JsonEscape(value.message) + "\",\"ths\":" + EndpointJson(value.ths) +
         ",\"tdx\":" + EndpointJson(value.tdx) + "}";
}

std::string Response(int status, const std::string& body,
                     const std::string& origin = {}) {
  const char* text = status == 200   ? "OK"
                     : status == 204 ? "No Content"
                     : status == 400 ? "Bad Request"
                     : status == 401 ? "Unauthorized"
                     : status == 403 ? "Forbidden"
                                     : "Not Found";
  std::string headers =
      "HTTP/1.1 " + std::to_string(status) + " " + text +
      "\r\nContent-Type: application/json; charset=utf-8\r\n"
      "Cache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
      std::to_string(body.size()) + "\r\n";
  if (!origin.empty()) {
    headers += "Access-Control-Allow-Origin: *"
               "\r\nAccess-Control-Allow-Headers: Content-Type\r\n"
               "Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"
               "Access-Control-Allow-Private-Network: true\r\n"
               "Access-Control-Max-Age: 300\r\n";
  }
  return headers + "\r\n" + body;
}

std::string Handle(const Request& request) {
  if (request.method == "OPTIONS") return Response(204, "", request.origin);
  if (request.method == "GET" && request.path == "/v1/health") {
    return Response(200,
                    "{\"ok\":true,\"protocolVersion\":1,\"agentVersion\":\"" +
                    std::string(kAgentVersion) +
                        "\",\"writableTargets\":[\"tdx\",\"ths\"],\"writeAuthorized\":true}",
                    request.origin);
  }
#ifdef ONCLAW_TEST_SESSION_ROOT
  // The HTTP fixture must never acquire desktop linkage resources.
  return Response(404, "{}", request.origin);
#endif
  if (request.method == "GET" && request.path == "/v1/state")
    return Response(200, StateJson(), request.origin);
  if (request.method == "POST" && request.path == "/v1/initialize") {
    const auto accepted = JsonBool(request.body, "licenseAccepted");
    const auto current = runtime.State();
    const auto value = current.initialized && accepted
                           ? onclaw_tdx_ths::InitResult{true, current.licenseState,
                                                       current.message,
                                                       current.runtimeHealth}
                           : runtime.Init(accepted);
    return Response(200,
                    "{\"ok\":" + std::string(value.ok ? "true" : "false") +
                        ",\"licenseState\":\"" + JsonEscape(value.licenseState) +
                        "\",\"message\":\"" + JsonEscape(value.message) +
                        "\",\"runtimeHealth\":\"" +
                        JsonEscape(value.runtimeHealth) + "\"}",
                    request.origin);
  }
  if (request.method == "POST" && request.path == "/v1/set-code") {
    const auto clientId = JsonString(request.body, "clientId");
    const auto requestId = JsonString(request.body, "requestId");
    if (!SafeIdentifier(clientId) || !SafeIdentifier(requestId))
      return Response(400, "{\"error\":\"invalid_caller_identity\"}",
                      request.origin);
    const auto value = runtime.Queue(JsonString(request.body, "target"),
                                     JsonString(request.body, "code"), clientId,
                                     requestId);
    return Response(200,
                    "{\"ok\":" + std::string(value.ok ? "true" : "false") +
                        ",\"accepted\":" + (value.accepted ? "true" : "false") +
                        ",\"status\":\"" + JsonEscape(value.status) +
                        "\",\"target\":\"" + JsonEscape(value.target) +
                        "\",\"code\":\"" + JsonEscape(value.code) +
                        "\",\"clientId\":\"" + JsonEscape(value.clientId) +
                        "\",\"requestId\":\"" + JsonEscape(value.requestId) +
                        "\",\"message\":\"" + JsonEscape(value.message) + "\"}",
                    request.origin);
  }
  return Response(404, "{\"error\":\"not_found\"}", request.origin);
}

struct WinrtApartment {
  WinrtApartment() { winrt::init_apartment(winrt::apartment_type::multi_threaded); }
  ~WinrtApartment() { winrt::uninit_apartment(); }
  WinrtApartment(const WinrtApartment&) = delete;
  WinrtApartment& operator=(const WinrtApartment&) = delete;
};

void HttpServer(std::promise<int> startup) {
  // C++/WinRT caches JSON factories across requests. Keep the MTA alive
  // between workers and through the final sectorWorker.wait().
  std::optional<WinrtApartment> apartment;
  try {
    apartment.emplace();
  } catch (...) {
    startup.set_value(winrt::to_hresult().value);
    return;
  }
  WSADATA data{};
  const auto startupError = WSAStartup(MAKEWORD(2, 2), &data);
  if (startupError != 0) {
    startup.set_value(startupError);
    return;
  }
  const auto server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (server == INVALID_SOCKET) {
    startup.set_value(WSAGetLastError());
    WSACleanup();
    return;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(kPort);
  inet_pton(AF_INET, "127.0.0.1", &address.sin_addr);
  if (bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)) ==
          SOCKET_ERROR ||
      listen(server, SOMAXCONN) == SOCKET_ERROR) {
    const auto error = WSAGetLastError();
    startup.set_value(error);
    closesocket(server);
    WSACleanup();
    return;
  }
  std::future<void> sectorWorker;
  startup.set_value(0);
  while (running) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(server, &set);
    timeval timeout{0, 200000};
    const auto selected = select(0, &set, nullptr, nullptr, &timeout);
    if (selected == SOCKET_ERROR) {
      running = false;
      const auto window = FindWindowW(kWindowClass, nullptr);
      if (window) PostMessageW(window, WM_CLOSE, 0, 0);
      break;
    }
    if (selected == 0) continue;
    const auto client = accept(server, nullptr, nullptr);
    if (client == INVALID_SOCKET) continue;
    if (!onclaw_tdx_ths::http::ConfigureClient(client, kClientIoTimeoutMs)) {
      closesocket(client);
      continue;
    }
    std::string raw;
    Request request;
    const auto received =
        onclaw_tdx_ths::http::ReceiveRequest(client, kMaxRequestBytes, &raw);
    const bool valid = received && ParseRequest(raw, &request);
    if (valid && request.method == "POST" && request.path == "/v1/sector") {
      if (!sectorWorker.valid() || sectorWorker.wait_for(std::chrono::seconds(
                                       0)) == std::future_status::ready) {
        try {
          sectorWorker = std::async(std::launch::async, [client, request] {
            try {
              WinrtApartment workerApartment;
              int status = 400;
              auto body = sectors::Dispatch(request.body, status,
                  [] { return runtime.LinkedTdxHome(); });
              auto data = Response(status, body, request.origin);
              for (size_t pos = 0; pos < data.size();) {
                int n = send(client, data.data() + pos,
                             static_cast<int>(data.size() - pos), 0);
                if (n <= 0) break;
                pos += n;
              }
            } catch (...) {
              // Socket ownership transfers to this worker even on
              // initialization failure.
            }
            shutdown(client, SD_BOTH);
            closesocket(client);
          });
          continue;
        } catch (const std::system_error&) {
        }
      }
      auto busy = Response(400, R"({"error":"sector_busy"})", request.origin);
      send(client, busy.data(), static_cast<int>(busy.size()), 0);
      closesocket(client);
      continue;
    }
    const auto response =
        valid ? Handle(request)
              : Response(400, "{\"error\":\"invalid_request\"}");
    send(client, response.data(), static_cast<int>(response.size()), 0);
    shutdown(client, SD_BOTH);
    closesocket(client);
  }
  closesocket(server);
  if (sectorWorker.valid()) sectorWorker.wait();
  WSACleanup();
}

std::wstring ExecutablePath() {
  wchar_t path[MAX_PATH]{};
  GetModuleFileNameW(nullptr, path, MAX_PATH);
  return path;
}

bool SetRegistry(bool remove) {
  const std::wstring root = L"Software\\Classes\\" + std::wstring(kProtocol);
  if (remove) {
    RegDeleteTreeW(HKEY_CURRENT_USER, root.c_str());
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
  }
  HKEY key = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, root.c_str(), 0, nullptr, 0, KEY_WRITE,
                      nullptr, &key, nullptr) != ERROR_SUCCESS)
    return false;
  const std::wstring description = L"URL:Onclaw TDX THS Protocol";
  const std::wstring empty;
  const std::wstring command = L"\"" + ExecutablePath() + L"\" \"%1\"";
  RegSetValueExW(key, nullptr, 0, REG_SZ,
                 reinterpret_cast<const BYTE*>(description.c_str()),
                 static_cast<DWORD>((description.size() + 1) * sizeof(wchar_t)));
  RegSetValueExW(key, L"URL Protocol", 0, REG_SZ,
                 reinterpret_cast<const BYTE*>(empty.c_str()), sizeof(wchar_t));
  RegCloseKey(key);
  const auto commandPath = root + L"\\shell\\open\\command";
  if (RegCreateKeyExW(HKEY_CURRENT_USER, commandPath.c_str(), 0, nullptr, 0,
                      KEY_WRITE, nullptr, &key, nullptr) != ERROR_SUCCESS)
    return false;
  RegSetValueExW(key, nullptr, 0, REG_SZ,
                 reinterpret_cast<const BYTE*>(command.c_str()),
                 static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
  RegCloseKey(key);
  SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
  return true;
}

bool VerifyRegistry() {
  const std::wstring path = L"Software\\Classes\\" +
                            std::wstring(kProtocol) +
                            L"\\shell\\open\\command";
  wchar_t value[2048]{};
  DWORD bytes = sizeof(value);
  return RegGetValueW(HKEY_CURRENT_USER, path.c_str(), nullptr, RRF_RT_REG_SZ,
                      nullptr, value, &bytes) == ERROR_SUCCESS &&
         std::wstring(value) == L"\"" + ExecutablePath() + L"\" \"%1\"";
}

bool ProbeHealth() {
  WSADATA data{};
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) return false;
  const auto client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (client == INVALID_SOCKET) {
    WSACleanup();
    return false;
  }
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(kPort);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  bool healthy = false;
  if (connect(client, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0) {
    constexpr char request[] =
        "GET /v1/health HTTP/1.1\r\nHost: 127.0.0.1:17654\r\nConnection: close\r\n\r\n";
    send(client, request, static_cast<int>(sizeof(request) - 1), 0);
    std::string response;
    char buffer[2048];
    int count = 0;
    while ((count = recv(client, buffer, sizeof(buffer), 0)) > 0)
      response.append(buffer, count);
    healthy = response.find("HTTP/1.1 200") != std::string::npos &&
              response.find("\"protocolVersion\":1") != std::string::npos;
  }
  closesocket(client);
  WSACleanup();
  return healthy;
}

bool WaitForHealthyAgent() {
  for (int attempt = 0; attempt < 50; ++attempt) {
    if (ProbeHealth()) return true;
    Sleep(100);
  }
  return false;
}

int ShutdownExistingAgent() {
  const auto window = FindWindowW(kWindowClass, nullptr);
  if (!window) return 0;
  DWORD processId = 0;
  GetWindowThreadProcessId(window, &processId);
  if (!processId) return 1;
  const auto process = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, processId);
  if (!process) return 1;
  DWORD_PTR ignored = 0;
  SendMessageTimeoutW(window, WM_CLOSE, 0, 0, SMTO_ABORTIFHUNG, 2000, &ignored);
  auto stopped = WaitForSingleObject(process, 5000) == WAIT_OBJECT_0;
  if (!stopped) {
    stopped = TerminateProcess(process, 0) != FALSE &&
              WaitForSingleObject(process, 2000) == WAIT_OBJECT_0;
  }
  CloseHandle(process);
  return stopped ? 0 : 1;
}

LRESULT CALLBACK WindowProcedure(HWND window, UINT message, WPARAM wParam,
                                 LPARAM lParam) {
  if (message == WM_COPYDATA) {
    const auto* data = reinterpret_cast<COPYDATASTRUCT*>(lParam);
    if (data && data->dwData == kActivateMessage && data->lpData)
      Activate(Utf8(static_cast<const wchar_t*>(data->lpData)));
    return TRUE;
  }
  if (message == WM_DESTROY) {
    running = false;
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(window, message, wParam, lParam);
}
}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, wchar_t*, int) {
  int count = 0;
  auto** args = CommandLineToArgvW(GetCommandLineW(), &count);
  const std::wstring argument = count > 1 ? args[1] : L"";
  LocalFree(args);
  if (argument == L"--register" || argument == L"--repair")
    return SetRegistry(false) && VerifyRegistry() ? 0 : 1;
  if (argument == L"--unregister") return SetRegistry(true) ? 0 : 1;
  if (argument == L"--verify-registration") return VerifyRegistry() ? 0 : 2;
  if (argument == L"--shutdown") return ShutdownExistingAgent();
  if (argument == L"--verify-health") return WaitForHealthyAgent() ? 0 : 5;

  const auto mutex = CreateMutexW(nullptr, FALSE, kMutexName);
  if (GetLastError() == ERROR_ALREADY_EXISTS) {
    const auto window = FindWindowW(kWindowClass, nullptr);
    if (window && !argument.empty()) {
      COPYDATASTRUCT data{kActivateMessage,
                          static_cast<DWORD>((argument.size() + 1) * sizeof(wchar_t)),
                          const_cast<wchar_t*>(argument.c_str())};
      SendMessageTimeoutW(window, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data),
                          SMTO_ABORTIFHUNG, 2000, nullptr);
    }
    if (mutex) CloseHandle(mutex);
    return 0;
  }

  WNDCLASSW type{};
  type.lpfnWndProc = WindowProcedure;
  type.hInstance = instance;
  type.hIcon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_TDX_THS_LINKER));
  type.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
  type.lpszClassName = kWindowClass;
  RegisterClassW(&type);
  const auto window = CreateWindowExW(0, kWindowClass, L"Onclaw TDX THS",
                                      WS_OVERLAPPED, 0, 0, 0, 0, nullptr,
                                      nullptr, instance, nullptr);
  if (!argument.empty() && !Activate(Utf8(argument))) {
    MessageBoxW(nullptr, L"无效的 Onclaw TDX THS 唤起参数。",
                L"Onclaw TDX THS", MB_ICONWARNING);
    DestroyWindow(window);
    CloseHandle(mutex);
    return 3;
  }

  std::promise<int> startup;
  auto startupResult = startup.get_future();
  std::thread server(HttpServer, std::move(startup));
  const auto serverError = startupResult.get();
  if (serverError != 0) {
    running = false;
    server.join();
    DestroyWindow(window);
    runtime.Stop();
    CloseHandle(mutex);
    return 4;
  }
  MSG message{};
  while (GetMessageW(&message, nullptr, 0, 0) > 0) {
    TranslateMessage(&message);
    DispatchMessageW(&message);
  }
  running = false;
  server.join();
  runtime.Stop();
  CloseHandle(mutex);
  return 0;
}
