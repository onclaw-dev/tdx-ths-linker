#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <winrt/Windows.Data.Xml.Dom.h>
#include "ths_session.h"
#include <algorithm>
#include <sstream>
#include <ctime>

namespace sectors::ths {
namespace {
using Internet = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
void Http(bool ok) { Require(ok, "ths_network_error"); }
void Auth(bool ok) { Require(ok, "ths_interaction_required"); }
std::string Encode(const std::string& s) {
  static constexpr char hex[] = "0123456789ABCDEF";
  std::string r;
  for (unsigned char c : s) {
    if (c < 128 && isalnum(c))
      r += c;
    else {
      r += '%';
      r += hex[c >> 4];
      r += hex[c & 15];
    }
  }
  return r;
}
std::string Encrypt(const std::string& pem, const std::string& input) {
  DWORD n = 0;
  Auth(CryptStringToBinaryA(pem.c_str(), 0, CRYPT_STRING_BASE64HEADER, nullptr,
                            &n, nullptr, nullptr));
  std::vector<BYTE> der(n);
  Auth(CryptStringToBinaryA(pem.c_str(), 0, CRYPT_STRING_BASE64HEADER,
                            der.data(), &n, nullptr, nullptr));
  CERT_PUBLIC_KEY_INFO* info = nullptr;
  DWORD size = 0;
  Auth(CryptDecodeObjectEx(X509_ASN_ENCODING, X509_PUBLIC_KEY_INFO, der.data(),
                           n, CRYPT_DECODE_ALLOC_FLAG, nullptr, &info, &size));
  std::unique_ptr<void, decltype(&LocalFree)> owner(info, LocalFree);
  BCRYPT_KEY_HANDLE handle = nullptr;
  Auth(CryptImportPublicKeyInfoEx2(X509_ASN_ENCODING, info, 0, nullptr,
                                   &handle));
  std::unique_ptr<void, decltype(&BCryptDestroyKey)> key(handle,
                                                         BCryptDestroyKey);
  auto encrypt = [&](BYTE* out, DWORD cap) {
    Auth(BCryptEncrypt(handle, (BYTE*)input.data(),
                       static_cast<ULONG>(input.size()), nullptr, nullptr, 0,
                       out, cap, &size, BCRYPT_PAD_PKCS1) == 0);
  };
  encrypt(nullptr, 0);
  std::vector<BYTE> cipher(size);
  encrypt(cipher.data(), size);
  constexpr auto flags = CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF;
  Auth(CryptBinaryToStringA(cipher.data(), size, flags, nullptr, &n));
  std::string out(n, 0);
  Auth(CryptBinaryToStringA(cipher.data(), size, flags, out.data(), &n));
  out.resize(n);
  return Encode(out);
}
std::string Trim(std::string s) {
  s.erase(0, s.find_first_not_of(" \t"));
  s.erase(s.find_last_not_of(" \t") + 1);
  return s;
}
std::string Lower(std::string s) {
  for (char& c : s) c = static_cast<char>(tolower((unsigned char)c));
  return s;
}
}  // namespace

Reply Send(Host host, const std::string& path, const std::string& body,
           const std::string& cookie, Deadline deadline) {
  const wchar_t* domain = host == Host::Groups ? L"ugc.10jqka.com.cn"
                          : host == Host::Auth ? L"auth.10jqka.com.cn"
                                               : L"upass.10jqka.com.cn";
  Internet session(
      WinHttpOpen(L"OnClaw", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, 0),
      WinHttpCloseHandle);
  Http(bool(session));
  auto timeout = [&](HINTERNET h) {
    auto now = GetTickCount64();
    Require(now < deadline, "ths_batch_timeout");
    int ms = static_cast<int>(std::min<Deadline>(5000, deadline - now));
    Http(WinHttpSetTimeouts(h, ms, ms, ms, ms));
  };
  timeout(session.get());
  Internet con(WinHttpConnect(session.get(), domain, 443, 0),
               WinHttpCloseHandle);
  Http(bool(con));
  auto url = to_hstring(path);
  Internet req(WinHttpOpenRequest(con.get(), body.empty() ? L"GET" : L"POST",
                                  url.c_str(), nullptr, nullptr, nullptr,
                                  WINHTTP_FLAG_SECURE),
               WinHttpCloseHandle);
  DWORD flags = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES |
                WINHTTP_DISABLE_AUTHENTICATION;
  Http(req && WinHttpSetOption(req.get(), WINHTTP_OPTION_DISABLE_FEATURE,
                               &flags, sizeof(flags)));
  std::wstring headers = L"Content-Type: application/x-www-form-urlencoded\r\n";
  if (!cookie.empty()) {
    Auth(host == Host::Groups && cookie.size() <= 16384 &&
         std::all_of(cookie.begin(), cookie.end(),
                     [](unsigned char c) { return c >= 32 && c < 127; }));
    headers += L"Cookie: ";
    headers += to_hstring(cookie);
    headers += L"\r\n";
  }
  DWORD len = static_cast<DWORD>(body.size());
  bool sent = WinHttpSendRequest(req.get(), headers.c_str(), -1L,
                                 body.empty() ? nullptr : (void*)body.data(),
                                 len, len, 0);
  SecureZeroMemory(headers.data(), headers.size() * sizeof(wchar_t));
  Http(sent && WinHttpReceiveResponse(req.get(), nullptr));
  DWORD status = 0, size = sizeof(status);
  Http(WinHttpQueryHeaders(
      req.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr,
      &status, &size, nullptr));
  Require(status == 200, "ths_http_error");
  Reply reply;
  if (host == Host::Passport) {
    DWORD idx = 0;
    for (;;) {
      wchar_t header[8192];
      size = sizeof(header);
      if (!WinHttpQueryHeaders(req.get(), WINHTTP_QUERY_SET_COOKIE, nullptr,
                               header, &size, &idx)) {
        Http(GetLastError() == ERROR_WINHTTP_HEADER_NOT_FOUND);
        break;
      }
      Auth(idx <= 64);
      reply.cookies.push_back(to_string(header));
    }
  }
  for (;;) {
    timeout(req.get());
    char buf[8192];
    DWORD read = 0;
    Http(WinHttpReadData(req.get(), buf, sizeof(buf), &read));
    if (!read) break;
    reply.body.append(buf, read);
    Http(reply.body.size() <= (host == Host::Groups ? 4194304u : 131072u));
  }
  return reply;
}

JsonObject AuthItem(const std::string& raw) {
  using namespace winrt::Windows::Data::Xml::Dom;
  try {
    auto header = Lower(raw.substr(0, raw.find("?>")));
    auto cp = header.find("gb") != std::string::npos ? 54936u : CP_UTF8;
    int n = MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, raw.data(),
                                (int)raw.size(), nullptr, 0);
    Auth(n > 0);
    std::wstring xml(n, 0);
    Auth(MultiByteToWideChar(cp, MB_ERR_INVALID_CHARS, raw.data(),
                             (int)raw.size(), xml.data(), n) == n);
    XmlLoadSettings opts;
    opts.ProhibitDtd(true);
    opts.ResolveExternals(false);
    opts.MaxElementDepth(12);
    XmlDocument doc;
    doc.LoadXml(xml, opts);
    auto node = doc.SelectSingleNode(L"/*/item");
    Auth(bool(node));
    auto item = node.as<XmlElement>();
    JsonObject result;
    for (auto key : {L"account", L"pubkey", L"rsa_version", L"userid",
                     L"sessionid", L"passport"})
      Put(result, key, to_string(item.GetAttribute(key)));
    return result;
  } catch (...) {
    throw Error("ths_interaction_required");
  }
}

Ticket ParseCookies(const std::vector<std::string>& headers,
                    const std::string& user) {
  Ticket ticket{user};
  bool matched = false;
  for (auto& header : headers) {
    std::istringstream stream(header);
    std::string pair, attr;
    std::getline(stream, pair, ';');
    auto eq = pair.find('=');
    if (eq == std::string::npos || !eq || eq + 1 == pair.size()) continue;
    std::string domain, path;
    std::int64_t expires = 0;
    bool maxAge = false;
    while (std::getline(stream, attr, ';')) {
      auto pos = attr.find('=');
      if (pos == std::string::npos) continue;
      auto key = Lower(Trim(attr.substr(0, pos))),
           value = Trim(attr.substr(pos + 1));
      if (key == "domain") domain = Lower(value);
      if (key == "path") path = value;
      if (key == "max-age") {
        char* end = nullptr;
        auto seconds = std::strtoll(value.c_str(), &end, 10);
        if (end != value.c_str() && !*end) {
          maxAge = true;
          expires = seconds <= 0 ? 1
                                 : time(nullptr) + std::min<std::int64_t>(
                                                       seconds, 315360000);
        }
      }
      if (key == "expires" && !maxAge) {
        SYSTEMTIME t{};
        if (WinHttpTimeToSystemTime(to_hstring(value).c_str(), &t)) {
          FILETIME f{};
          if (SystemTimeToFileTime(&t, &f))
            expires =
                ((std::int64_t(f.dwHighDateTime) << 32) | f.dwLowDateTime) /
                    10000000 -
                11644473600LL;
        }
      }
    }
    if ((domain != ".10jqka.com.cn" && domain != "10jqka.com.cn") ||
        (!path.empty() && path != "/") || (expires && expires <= time(nullptr)))
      continue;
    if (Lower(pair.substr(0, eq)) == "userid") {
      Auth(!matched && pair.substr(eq + 1) == user);
      matched = true;
    }
    if (expires && (!ticket.expires || expires < ticket.expires))
      ticket.expires = expires;
    if (!ticket.cookie.empty()) ticket.cookie += "; ";
    ticket.cookie += pair;
  }
  Auth(matched && !user.empty() && ticket.cookie.size() <= 16384);
  return ticket;
}
static bool IsCode(JsonObject obj, int code) {
  if (!obj.HasKey(L"status_code")) return false;
  auto value = obj.GetNamedValue(L"status_code");
  return value.ValueType() == JsonValueType::Number
             ? value.GetNumber() == code
             : value.ValueType() == JsonValueType::String &&
                   value.GetString() == to_hstring(code);
}
bool Expired(JsonObject obj) { return IsCode(obj, 401); }
bool Successful(JsonObject obj) { return IsCode(obj, 0); }
JsonObject Groups(const std::string& path, const std::string& body,
                  const std::string& cookie, Deadline deadline,
                  const Request& send) {
  auto reply = send(Host::Groups, "/optdata/selfgroup/open/api/" + path, body,
                    cookie, deadline);
  JsonObject obj{nullptr};
  Require(JsonObject::TryParse(to_hstring(reply.body), obj),
          "ths_invalid_response");
  return obj;
}
static void CheckSession(const Ticket& ticket, Deadline deadline,
                         const Request& send) {
  auto obj = Groups(GroupQuery, "", ticket.cookie, deadline, send);
  Auth(Successful(obj));
  auto data = obj.GetNamedObject(L"data");
  Auth(data.HasKey(L"version") && bool(data.GetNamedArray(L"group_list")));
}
Ticket ImportCookie(const std::string& cookie, Deadline deadline,
                    const Request& send) {
  Require(!cookie.empty() && cookie.size() <= 16384 &&
          std::all_of(cookie.begin(), cookie.end(),
                      [](unsigned char c) { return c >= 32 && c < 127; }));
  Ticket ticket{"", cookie};
  std::istringstream stream(cookie);
  std::string pair;
  while (std::getline(stream, pair, ';')) {
    pair = Trim(pair);
    auto eq = pair.find('=');
    Require(eq != std::string::npos && eq > 0);
    if (Lower(Trim(pair.substr(0, eq))) == "userid") {
      Require(ticket.user.empty());
      ticket.user = pair.substr(eq + 1);
      Require(!ticket.user.empty() &&
              ticket.user.find_first_not_of("0123456789") == std::string::npos);
    }
  }
  Require(!ticket.user.empty());
  CheckSession(ticket, deadline, send);
  return ticket;
}
Ticket Exchange(const std::string& account, const std::string& password,
                Deadline deadline, const Request& send) {
  Auth(!account.empty() && !password.empty());
  auto verify = [&](std::string args) {
    return AuthItem(
        send(Host::Auth, "/verify2?" + args, "", "", deadline).body);
  };
  auto key = verify("reqtype=do_rsa&type=get_pubkey");
  auto pem = Field(key, L"pubkey"), version = Field(key, L"rsa_version");
  Auth(!version.empty() && !pem.empty());
  auto login = verify(
      "reqtype=unified_login&msg=1&ta_appid=2022021114090152&rsa_version=" +
      Encode(version) + "&account=" + Encrypt(pem, account) +
      "&passwd=" + Encrypt(pem, password));
  auto user = Field(login, L"userid"), session = Field(login, L"sessionid");
  Auth(!user.empty() && !session.empty());
  if (!Field(login, L"rsa_version").empty())
    version = Field(login, L"rsa_version");
  auto ids = "userid=" + Encode(user) + "&sessionid=" + Encode(session);
  auto result = verify(
      "reqtype=mainverify&" + ids +
      "&qsid=8003&product=S01&version=11.4.1.3&nohqlist=0&sdsn=&rsa_version=" +
      Encode(version) + "&securities=" + Encode(Encode("同花顺远航版")));
  std::istringstream fields(Field(result, L"passport"));
  std::string field, sign;
  while (std::getline(fields, field, '|'))
    if (field.rfind("signvalid=", 0) == 0) sign = Trim(field.substr(10));
  Auth(!sign.empty());
  auto reply = send(Host::Passport,
                    "/docookie2.php?" + ids + "&signvalid=" + Encode(sign), "",
                    "", deadline);
  auto ticket = ParseCookies(reply.cookies, user);
  CheckSession(ticket, deadline, send);
  return ticket;
}
}  // namespace sectors::ths
