#include <windows.h>
// Tool Help declarations depend on the Windows SDK base types.
#include <tlhelp32.h>
#include <winhttp.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>

#include "sectors.h"

namespace sectors {
namespace fs = std::filesystem;
namespace {
std::string ThsMarket(const std::string& c) {
  auto m = Market(c);
  if (m == "BJ") return "71";
  if (m == "SZ") return c[0] == '3' ? "38" : "33";
  return c.substr(0, 3) == "688" ? "18" : "17";
}
std::map<std::string, std::string> ThsTypes(JsonObject row);
std::string Env(const wchar_t* name) {
  auto size = GetEnvironmentVariableW(name, nullptr, 0);
  if (!size) return {};
  std::wstring buffer(size, L'\0');
  auto n = GetEnvironmentVariableW(name, buffer.data(), size);
  Require(n && n < size, "sector_configuration");
  buffer.resize(n);
  return to_string(buffer);
}
std::string Scalar(JsonObject obj, const wchar_t* key) {
  if (!obj.HasKey(key)) return {};
  auto v = obj.GetNamedValue(key);
  if (v.ValueType() == JsonValueType::Number) return to_string(v.Stringify());
  return to_string(v.GetString());
}
fs::path TdxHome() {
  auto home = fs::u8path(Env(L"ONCLAW_TDX_HOME"));
  if (!home.empty()) {
    Require(home.is_absolute(), "tdx_home_invalid");
    return home;
  }
  winrt::handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
  PROCESSENTRY32W info{sizeof(info)};
  DWORD session = 0;
  Require(ProcessIdToSessionId(GetCurrentProcessId(), &session),
          "tdx_unavailable");
  for (BOOL more = Process32FirstW(snapshot.get(), &info); more;
       more = Process32NextW(snapshot.get(), &info)) {
    DWORD other = 0;
    if (_wcsicmp(info.szExeFile, L"TdxW.exe") ||
        !ProcessIdToSessionId(info.th32ProcessID, &other) || other != session)
      continue;
    winrt::handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                      info.th32ProcessID));
    wchar_t path[32768];
    DWORD n = 32768;
    if (process && QueryFullProcessImageNameW(process.get(), 0, path, &n)) {
      Require(home.empty(), "tdx_ambiguous");
      home = fs::path(path).parent_path();
    }
  }
  Require(!home.empty(), "tdx_unavailable");
  return home;
}

std::string Escape(const std::string& s) {
  const char* hex = "0123456789ABCDEF";
  std::string encoded;
  for (unsigned char c : s) {
    if (c < 128 && isalnum(c))
      encoded += c;
    else {
      encoded += '%';
      encoded += hex[c >> 4];
      encoded += hex[c & 15];
    }
  }
  return encoded;
}
std::string Cookie() {
  auto value = Env(L"ONCLAW_THS_COOKIE");
  if (value.empty()) {
    auto path = fs::u8path(Env(L"ONCLAW_THS_COOKIE_FILE"));
    Require(path.is_absolute(), "ths_cookie_required");
    std::ifstream file(path, std::ios::binary);
    value.resize(16385);
    file.read(value.data(), value.size());
    value.resize(file.gcount());
    while (!value.empty() && (value.back() == '\r' || value.back() == '\n'))
      value.pop_back();
  }
  Require(value.size() <= 16384 && value.find('=') != std::string::npos &&
              std::all_of(value.begin(), value.end(),
                          [](unsigned char c) { return c >= 32 && c < 127; }),
          "ths_cookie_required");
  return value;
}
using Internet = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
void HttpCheck(bool ok) { Require(ok, "ths_network_error"); }
std::map<std::string, std::string> ThsTypes(JsonObject row) {
  auto raw = Field(row, L"content");
  auto pos = raw.find(',');
  auto count = Scalar(row, L"num");
  if ((raw.empty() || raw == ",") && count == "0") return {};
  Require(pos != std::string::npos, "ths_invalid_content");
  std::istringstream codes(raw.substr(0, pos)), types(raw.substr(pos + 1));
  std::string code, type;
  std::map<std::string, std::string> result;
  while (std::getline(codes, code, '|')) {
    Require(bool(std::getline(types, type, '|')), "ths_invalid_content");
    auto m = Market(code);
    Require(type == ThsMarket(code) ||
                (m == "SH" && (type == "17" || type == "22")) ||
                (m == "SZ" && type == "33") || (m == "BJ" && type == "151"),
            "ths_unsupported_member");
    Require(result.emplace(code, type).second, "ths_invalid_content");
  }
  Require(
      !std::getline(types, type, '|') && count == std::to_string(result.size()),
      "ths_invalid_content");
  return result;
}
class WebSession {
  Internet session{nullptr, WinHttpCloseHandle},
      connection{nullptr, WinHttpCloseHandle};
  std::string cookie;
  ULONGLONG deadline = GetTickCount64() + 90000;

 public:
  JsonObject Send(const std::string& path, std::string body) {
    if (!session) {
      cookie = Cookie();
      session.reset(WinHttpOpen(L"OnClaw", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                nullptr, nullptr, 0));
      HttpCheck(session &&
                WinHttpSetTimeouts(session.get(), 3000, 5000, 5000, 5000));
      connection.reset(
          WinHttpConnect(session.get(), L"ugc.10jqka.com.cn", 443, 0));
      HttpCheck(bool(connection));
    }
    bool post = !body.empty();
    if (post) {
      Require(GetTickCount64() < deadline, "ths_batch_timeout");
    }
    auto url = to_hstring("/optdata/selfgroup/open/api/" + path);
    Internet req(WinHttpOpenRequest(connection.get(), post ? L"POST" : L"GET",
                                    url.c_str(), nullptr, nullptr, nullptr,
                                    WINHTTP_FLAG_SECURE),
                 WinHttpCloseHandle);
    DWORD disable = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES;
    HttpCheck(req && WinHttpSetOption(req.get(), WINHTTP_OPTION_DISABLE_FEATURE,
                                      &disable, sizeof(disable)));
    auto headers = to_hstring(
        "Content-Type: application/x-www-form-urlencoded\r\nCookie: " + cookie +
        "\r\n");
    DWORD length = static_cast<DWORD>(body.size());
    HttpCheck(WinHttpSendRequest(req.get(), headers.c_str(), -1L,
                                 post ? body.data() : nullptr, length, length,
                                 0) &&
              WinHttpReceiveResponse(req.get(), nullptr));
    DWORD status = 0, size = sizeof(status);
    HttpCheck(WinHttpQueryHeaders(
        req.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        nullptr, &status, &size, nullptr));
    Require(status == 200, "ths_http_error");
    std::string raw;
    for (;;) {
      char buffer[8192];
      DWORD bytes = 0;
      HttpCheck(WinHttpReadData(req.get(), buffer, sizeof(buffer), &bytes));
      if (!bytes) break;
      raw.append(buffer, bytes);
      HttpCheck(raw.size() <= 4194304 && GetTickCount64() < deadline + 15000);
    }
    JsonObject result{nullptr};
    Require(JsonObject::TryParse(to_hstring(raw), result),
            "ths_invalid_response");
    return result;
  }
};
class Ths final : public Provider {
  WebCall send;
  std::string version;
  std::map<std::string, JsonObject> rows;
  JsonObject Request(const std::string& path, std::string body = "") {
    if (!body.empty()) {
      Require(!version.empty(), "ths_missing_version");
      body += "&from=sjcg_gphone&version=" + Escape(version);
    }
    auto result = send(path, std::move(body));
    auto code = Scalar(result, L"status_code");
    Require(code == "0",
            code == "409" ? "ths_version_conflict" : "ths_request_rejected");
    auto data = result.GetNamedObject(L"data");
    version = Scalar(data, L"version");
    return data;
  }

 public:
  explicit Ths(WebCall transport) : send(std::move(transport)) {}
  std::vector<Group> List() override {
    auto data = Request("group/v1/query?from=sjcg_gphone&types=0%2C1");
    rows.clear();
    std::vector<Group> groups;
    for (auto item : data.GetNamedArray(L"group_list")) {
      auto r = item.GetObject();
      Group g{Scalar(r, L"id"), Field(r, L"name")};
      if (g.id.rfind("1_", 0) == 0 || Scalar(r, L"type") != "0" ||
          g.id == "__selfstock__")
        continue;
      Require(!g.id.empty() && !g.name.empty() && rows.emplace(g.id, r).second,
              "ths_invalid_group");
      groups.push_back(g);
    }
    return groups;
  }
  Codes Read(const Group& g) override { return ParseThsCodes(rows.at(g.id)); }
  void Create(const std::string& name) override {
    Request("group/v1/add", "type=0&name=" + Escape(name));
  }
  void Change(const Group& g, const std::string& action, const std::string&,
              const Codes& codes) override {
    if (action == "delete") {
      Request("group/v1/delete", "ids=" + Escape(g.id));
      return;
    }
    auto types = ThsTypes(rows.at(g.id));
    for (auto& c : codes) {
      std::string type = action == "add" ? ThsMarket(c) : types.at(c);
      Request(
          action == "add" ? "content/v1/add" : "content/v1/delete",
          "id=" + Escape(g.id) + "&num=1&content=" + Escape(c + "," + type));
    }
  }
};
}  // namespace

std::unique_ptr<Provider> ThsProvider(WebCall call) {
  return std::make_unique<Ths>(std::move(call));
}
Codes ParseThsCodes(JsonObject row) {
  Codes result;
  for (auto& item : ThsTypes(row)) result.insert(item.first);
  return result;
}
std::string Dispatch(const std::string& body, int& status) {
  status = 400;
  try {
    JsonObject q{nullptr};
    Require(JsonObject::TryParse(to_hstring(body), q));
    auto target = Field(q, L"target");
    Require(target == "tdx" || target == "ths");
    Require(Env(target == "tdx" ? L"ONCLAW_TDX_SECTOR_ENABLED"
                                : L"ONCLAW_THS_SECTOR_ENABLED") == "true",
            "sector_disabled");
    auto prefix = Env(L"ONCLAW_SECTOR_PREFIX");
    bool write = Env(L"ONCLAW_SECTOR_WRITE_ENABLED") == "true";
    WebSession web;
    std::unique_ptr<Provider> provider;
    if (target == "ths") {
      provider = ThsProvider([&](const std::string& path, std::string body) {
        return web.Send(path, std::move(body));
      });
    } else {
      const auto driver = Env(L"ONCLAW_TDX_SECTOR_DRIVER");
      Require(driver.empty() || driver == "auto" || driver == "file",
              "tdx_invalid_driver");
      provider =
          TdxFileProvider((TdxHome() / L"T0002" / L"blocknew").wstring());
    }
    auto result = Execute(*provider, q, prefix, write);
    if (target == "tdx") {
      Put(result, L"verificationScope", "disk");
      auto action = Field(q, L"action");
      if (!result.HasKey(L"warning") &&
          (result.GetNamedBoolean(L"created", false) || action == "rename" ||
           action == "delete")) {
        Put(result, L"warning", "tdx_catalog_reload_unverified");
      }
    }
    auto data = to_string(result.Stringify());
    status = 200;
    return data;
  } catch (const Error& e) {
    return std::string("{\"error\":\"") + e.what() + "\"}";
  } catch (...) {
    return R"({"error":"invalid_sector_data"})";
  }
}
}  // namespace sectors
