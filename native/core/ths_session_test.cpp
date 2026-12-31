#include <windows.h>
#include "ths_session.h"
#include <iostream>
#include <fstream>
#include <process.h>
#include <wincrypt.h>
using namespace sectors;
using namespace ths;

template <class F>
void Reject(F fn, const char* code) {
  try {
    fn();
  } catch (const Error& e) {
    Require(std::string(e.what()) == code);
    return;
  }
  throw std::runtime_error("expected error");
}
int wmain(int argc, wchar_t** argv) try {
  winrt::init_apartment();
  struct Guard {
    ~Guard() { winrt::uninit_apartment(); }
  } guard;
  if (argc == 3) {
    if (std::wstring(argv[1]) == L"busy")
      Reject([&] { Store other(argv[2]); }, "sector_busy");
    else {
      Store other(argv[2]);
      Require(other.record.ticket.user == "123" && other.record.writable &&
              other.record.password == "sentinel-password");
    }
    return 0;
  }
  int step = 0;
  auto fixture = [&](Host host, const std::string& url, const std::string& body,
                     const std::string& cookie, Deadline) -> Reply {
    Require(body.empty() && url.find("test-password") == std::string::npos &&
            url.find("test-account") == std::string::npos);
    switch (++step) {
      case 1:
        Require(host == Host::Auth);
        return {
            R"(<root><item rsa_version="v1" pubkey="-----BEGIN PUBLIC KEY----- MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAtqyzOKb77cL85xctl7P8 I4MVE07/I7gE3ksh7xwICIs5q18X7sBaeeeds4Cn+cJ6CF6jPfpyX291FcVwLg+L muZnaWinzrJem7o4bOQmRCO6PnlQaLTA5x78y8xNJOV64VG8p/OBZTn/fmO4dju4 8/zcwpbBcEj5myYL8JCcG6Rc1wLfVPJ0GneKmPHcRrlu3qBSerP+5r2LP4j/fb6M Pk4qDWb5WUYlm5mQBLiPr98n/7kOUnueq5VkLsRQuYuC5TqK1n81YxO+D0D0Emg/ IWvAkW/WeZW+StuGRCwm95jJzxp4sar1bWCDEfwL3w1mO9u57KtYF//IGQmRfGZ/ lwIDAQAB -----END PUBLIC KEY-----"/></root>)"};
      case 2:
        Require(host == Host::Auth &&
                url.find("unified_login") != std::string::npos);
        return {"<root><item userid='123' sessionid='test'/></root>"};
      case 3:
        Require(host == Host::Auth &&
                url.find("mainverify") != std::string::npos);
        return {"<root><item passport='signvalid=valid|'/></root>"};
      case 4:
        Require(host == Host::Passport &&
                url.find("signvalid=valid") != std::string::npos);
        return {"",
                {"userid=123; Domain=.10jqka.com.cn",
                 "old=gone; Max-Age=0; Domain=.10jqka.com.cn"}};
      default:
        Require(host == Host::Groups && cookie == "userid=123");
        return {R"({"status_code":0,"data":{"version":1,"group_list":[]}})"};
    }
  };

  auto item = AuthItem(
      "<?xml version=\"1.0\" encoding=\"gb2312\"?><root><item userid=\"123\" "
      "account=\"\xb2\xe2\xca\xd4\"/></root>");
  Require(Field(item, L"userid") == "123" && Field(item, L"account") == "测试");
  for (auto xml : {"<root error='wrong password'/>",
                   "<root challenge='captcha'/>", "<!DOCTYPE root><root/>"})
    Reject([&] { AuthItem(xml); }, "ths_interaction_required");
  for (int code : {401, 429, 409, 999}) {
    auto obj = JsonObject::Parse(
        to_hstring("{\"status_code\":" + std::to_string(code) + "}"));
    Require(Expired(obj) == (code == 401));
  }
  namespace fs = std::filesystem;
  auto root = fs::temp_directory_path() / NewId();
  auto child = [&](const wchar_t* mode) {
    auto quoted = L"\"" + root.wstring() + L"\"";
    Require(_wspawnl(_P_WAIT, argv[0], L"session-test", mode, quoted.c_str(),
                     nullptr) == 0);
  };
  auto path = root / "ths" / "session.bin";
  auto credentials = JsonObject::Parse(
      LR"({"username":"test-account","password":"test-password"})");
  for (bool remember : {true, false, true}) {
    step = 0;
    {
      Store store(root);
      store.Initialize(credentials, "QA", true, remember, fixture);
    }
    Store loaded(root);
    Require(loaded.record.prefix == "QA" && loaded.record.writable);
    Require(step == 5 && loaded.record.ticket.cookie == "userid=123" &&
            loaded.record.password == (remember ? "test-password" : "") &&
            loaded.record.account == (remember ? "test-account" : ""));
  }
  {
    Store store(root);
    Require(store.record.method == "password");
    auto before = store.record.binding;
    store.Update("QA", true, true);
    Require(before == store.record.binding);
  }
  {
    Store store(root);
    Require(store.record.password.empty() && store.record.account.empty() &&
            store.record.ticket.cookie == "userid=123" && store.record.writable);
    auto cookie = JsonObject::Parse(LR"({"cookie":"userid=123"})");
    auto prior = store.record.binding;
    store.Initialize(cookie, "QA", false, false, fixture);
    Require(!store.record.writable && store.record.binding != prior);
    prior = store.record.binding;
    store.Initialize(cookie, "DEV", false, false, fixture);
    Require(store.record.binding != prior);
  }
  {
    Store loaded(root);
    Require(loaded.record.method == "cookie" && loaded.record.prefix == "DEV" && !loaded.record.writable);
    Require(loaded.record.password.empty() && loaded.record.account.empty());
  }
  auto ticket = ParseCookies({"userid=123; Path=/; Domain=.10jqka.com.cn",
                              "secret=abc; Domain=upass.10jqka.com.cn"},
                             "123");
  Require(ticket.cookie == "userid=123");
  Reject([] { ParseCookies({"userid=456; Domain=.10jqka.com.cn"}, "123"); },
         "ths_interaction_required");
  std::string binding;
  {
    Store store(root);
    child(L"busy");
    store.Install(ticket, "123456", "sentinel-password", "LK", true);
    binding = store.record.binding;
  }
  {
    child(L"read");
    std::ifstream in(path, std::ios::binary);
    std::string data(std::istreambuf_iterator<char>{in}, {});
    Require(!data.empty() &&
            data.find("sentinel-password") == std::string::npos);
  }
  {
    Store store(root);
    auto& r = store.record;
    Require(r.password == "sentinel-password" && r.binding == binding &&
            r.writable);
    auto q = JsonObject::Parse(L"{\"action\":\"delete\"}");
    Reject([&] { store.CheckBinding(q); }, "ths_binding_required");
    Put(q, L"expectedBindingId", "stale");
    Reject([&] { store.CheckBinding(q); }, "ths_binding_changed");
    Put(q, L"expectedBindingId", binding);
    store.CheckBinding(q);
    step = 0;
    int queries = 0;
    auto expired = ManagedCall(store, [&](Host h, auto& url, auto& body,
                                          auto& cookie, Deadline deadline) {
      if (h == Host::Groups && ++queries == 1)
        return Reply{R"({"status_code":401})"};
      return fixture(h, url, body, cookie, deadline);
    });
    Require(Successful(expired(GroupQuery, "")) && queries == 3 && step == 6);
    Reject([&] { store.Renew(123, fixture); }, "ths_retry_later");
    Require(step == 6 && r.binding == binding);
    store.Install(ticket, "", "");
    Require(r.binding != binding);
    store.Install({"456", "userid=456"}, "second", "");
    Require(!r.writable && r.account.empty() && r.password.empty());
    int reads = 0;
    auto sessionOnly = ManagedCall(store, [&](Host, auto, auto, auto&, auto) {
      ++reads;
      return Reply{R"({"status_code":401})"};
    });
    Reject([&] { sessionOnly("query", ""); }, "ths_login_required");
    Reject([&] { sessionOnly("query", ""); }, "ths_login_required");
    Require(reads == 1 && step == 6);
    for (int code : {409, 429, 999}) {
      store.Install(ticket, "123456", "sentinel-password");
      auto failure = ManagedCall(store, [&](Host, auto, auto, auto&, auto) {
        return Reply{"{\"status_code\":" + std::to_string(code) + "}"};
      });
      Require(!Successful(failure("query", "")));
      Require(!r.blocked && !r.retryAt && !r.ticket.expires);
    }
    int calls = 0;
    auto web = ManagedCall(store, [&](Host, auto, auto, auto&, auto) {
      ++calls;
      return Reply{R"({"status_code":401})"};
    });
    Reject([&] { web("mutation", "payload"); }, "sector_unverified");
    Reject([&] { web("query", ""); }, "sector_unverified");
    Require(calls == 1);
    store.Install(ticket, "123456", "sentinel-password");
    store.Install({"456", "userid=456"}, "fixture", "password");
    step = 0;
    Reject([&] { store.Renew(123, fixture); }, "ths_interaction_required");
  }
  {
    Store store(root);
    Require(store.record.blocked && store.record.ticket.user == "456");
    store.record.Forget();
    store.Save();
  }
  {
    Store store(root);
    Require(store.record.password.empty() && store.record.account.empty());
    auto check = [](Host h, auto&, auto&, const std::string& cookie, auto) {
      Require(h == Host::Groups && cookie == "userid=123; token=demo");
      return Reply{
          R"({"status_code":0,"data":{"group_list":[],"version":"1"}})"};
    };
    auto ticket = ImportCookie("userid=123; token=demo", 123, check);
    store.Install(ticket, "", "");
    Reject([&] { ImportCookie("userid=123; userid=456", 123, check); },
           "invalid_sector_request");
  }
  {
    Store store(root);
    store.Install(ticket, "123456", "sentinel-password");
    Reject([&] {
      store.Renew(123, [](Host, auto&, auto&, auto&, Deadline) -> Reply {
        throw Error("ths_network_error");
      });
    }, "ths_network_error");
  }
  {
    Store store(root);
    Require(!store.record.blocked && !store.record.password.empty());
    Reject([&] { store.Renew(123, fixture); }, "ths_retry_later");
    store.record.retryAt = 0;
    step = 0;
    Require(Successful(ManagedCall(store, fixture)(GroupQuery, "")));
    auto old = store.record.binding;
    store.Update("QA", true, false);
    Require(old != store.record.binding && !store.record.password.empty());
    store.Clear();
  }
  {
    Store store(root);
    Require(store.record.binding.empty() && store.record.ticket.cookie.empty() &&
            store.record.password.empty() && !store.record.writable);
  }
  std::string future = R"({"schema":1000})";
  DATA_BLOB clear{(DWORD)future.size(), (BYTE*)future.data()}, encoded{};
  Require(CryptProtectData(&clear, nullptr, nullptr, nullptr, nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN, &encoded));
  std::ofstream(path, std::ios::binary)
      .write((char*)encoded.pbData, encoded.cbData);
  LocalFree(encoded.pbData);
  Reject([&] { Store store(root); }, "sector_storage_unavailable");
  Require(fs::file_size(path) == encoded.cbData);
  std::ofstream(path, std::ios::binary) << "bad";
  Reject([&] { Store store(root); }, "sector_storage_unavailable");
  fs::remove_all(root);
  std::cout << "THS session tests passed\n";
} catch (const std::exception& e) {
  std::cerr << e.what() << " win32 " << GetLastError() << '\n';
  return 1;
}
