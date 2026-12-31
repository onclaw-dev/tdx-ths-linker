#include <windows.h>
#include "sectors.h"
#include <filesystem>
#include <fstream>
#include <iostream>

namespace {
using namespace sectors;
namespace fs = std::filesystem;
std::string Bytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  Require(in.good(), "missing_fixture");
  return {std::istreambuf_iterator<char>(in), {}};
}
void Write(const fs::path& path, const std::string& data) {
  std::ofstream out(path, std::ios::binary);
  out << data;
  Require(out.good(), "fixture_write");
}
template <class F>
void Reject(F fn) {
  try {
    fn();
  } catch (const Error&) {
    return;
  }
  throw std::runtime_error("expected rejection");
}
std::string Record(std::string name, std::string id) {
  name.resize(50, 0);
  name += id;
  name.resize(120, 0);
  return name;
}
}  // namespace

void TestTdxFiles() {
  auto base = fs::temp_directory_path() /
              ("onclaw-files-" + std::to_string(GetCurrentProcessId()) + "-" +
               std::to_string(GetTickCount64()));
  Require(fs::create_directory(base));
  auto root = base / "T0002" / "blocknew";
  fs::create_directories(root);
  auto index = root / "blocknew.cfg", a = root / "LKCS.blk",
       b = root / "LKCSE.blk";
  auto p = TdxFileProvider(root.wstring());
  auto run = [&](std::string fields) {
    return Execute(
        *p,
        JsonObject::Parse(to_hstring("{\"target\":\"tdx\"," + fields + "}")),
        "LK", true);
  };
  try {
    Require(p->List().empty());
    Write(root / "LK1000.blk", "orphan");
    auto g = run(R"("action":"create","name":"LK新建")");
    Require(Field(g, L"id") == "LK1001" &&
            Bytes(root / "LK1000.blk") == "orphan");
    auto mixed = run(R"("action":"update","name":"LK新建","mode":"add","codes":["111001","123001","588001","589001"])");
    Require(mixed.GetNamedBoolean(L"verified") &&
            Bytes(root / "LK1001.blk") == "\r\n1111001\r\n0123001\r\n1588001\r\n1589001");
    run(R"("action":"delete","name":"LK新建")");
    Require(Bytes(index).empty() && !fs::exists(root / "LK1001.blk"));
    auto first = Record("LK\xb2\xe2\xca\xd4", "LKCS");
    auto second = Record("LK\xb2\xe2\xca\xd4\xb6\xfe", "LKCSE");
    auto raw = "\r\n1600000\r\n0000001\r\n0300750\r\n2920171";
    Write(index, first + second);
    Write(a, raw);
    Write(b, "");
    Require(p->List().size() == 2);
    Require(run(R"("action":"get","name":"LK测试")")
                .GetNamedArray(L"codes")
                .Size() == 4);
    auto r = run(
        R"("action":"update","id":"LKCS","mode":"replace","codes":["920171","600000","600519","600519"])");
    Require(r.GetNamedBoolean(L"verified") &&
            Bytes(a) == "\r\n1600000\r\n2920171\r\n1600519");
    Require(Bytes(root / "LKCS.blk.onclaw.bak") == raw);
    run(R"("action":"update","id":"LKCS","mode":"clear")");
    Require(Bytes(a).empty());
    run(R"("action":"update","id":"LKCSE","mode":"add","codes":["000001"])");
    Require(Bytes(b) == "\r\n0000001");
    run(R"("action":"rename","id":"LKCSE","newName":"LK2")");
    Require(Bytes(index) == first + Record("LK2", "LKCSE") &&
            Bytes(b) == "\r\n0000001");
    Reject([&] { run(R"("action":"rename","id":"LKCSE","newName":"LK😀")"); });
    auto group = p->List().back();
    p->Read(group);
    Write(b, "\r\n1600000");
    Reject([&] { p->Change(group, "replace", "", {}); });
    Require(Bytes(b) == "\r\n1600000");
    Write(index, first + second);
    Reject([&] { p->Change(group, "rename", "LK3", {}); });
    Write(b, "unknown");
    Reject([&] { run(R"("action":"delete","id":"LKCSE")"); });
    Require(Bytes(index) == first + second && Bytes(b) == "unknown");
    Write(b, "\r\n0000001");
    {
      // Simulate a desktop reader that prevents moving the member file.
      winrt::handle held(CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                     nullptr, OPEN_EXISTING, 0, nullptr));
      Require(held.get() != INVALID_HANDLE_VALUE);
      Reject([&] { run(R"("action":"delete","id":"LKCSE")"); });
      Require(Bytes(index) == first + second && Bytes(b) == "\r\n0000001");
    }
    run(R"("action":"delete","id":"LKCSE")");
    Require(Bytes(index) == first && !fs::exists(b) &&
            Bytes(root / "LKCSE.blk.onclaw.bak") == "\r\n0000001");
    for (auto bad : {first + "!", first + first, Record("LK", "..\\ZXG"),
                     Record("LK", "CON")}) {
      Write(index, bad);
      Reject([&] { p->List(); });
    }
    Write(index, Record("LK1", "zxg") + Record("LK2", "TJG"));
    Require(p->List().empty());
    Write(index, first);
    fs::create_hard_link(a, root / "other.blk");
    Reject([&] { run(R"("action":"get","id":"LKCS")"); });
    int status;
    auto linked = [&] { return base.wstring(); };
    auto query = R"({"action":"authState","target":"tdx"})";
    auto authenticated = [&](auto resolve) {
      auto result =
          JsonObject::Parse(to_hstring(Dispatch(query, status, resolve)));
      return result.GetNamedBoolean(L"authenticated");
    };
    auto disconnected = [] { return std::wstring{}; };
    Require(authenticated(linked) && !authenticated(disconnected));
    auto init = JsonObject::Parse(
        LR"({"action":"initialize","target":"tdx","writable":true})");
    Put(init, L"path", base.u8string());
    auto state = JsonObject::Parse(
        to_hstring(Dispatch(to_string(init.Stringify()), status)));
    Require(status == 200 && state.GetNamedBoolean(L"authenticated"));
    Require(authenticated(disconnected));
    auto created = JsonObject::Parse(to_hstring(Dispatch(
        R"({"action":"update","target":"tdx","name":"LK自动","mode":"add","codes":["600000"],"createIfMissing":true})",
        status)));
    Require(status == 200 && Field(created, L"verificationScope") == "disk" &&
            Field(created, L"warning") == "tdx_catalog_reload_unverified");
    const auto saved = Bytes(index);
    const std::string id = "1798563959955035100";
    const auto numeric = root / (id + ".blk");
    Write(index, saved + Record("LKlong", id));
    Write(numeric, "1600000\r\n0000001");
    {
      auto result = Dispatch(R"({"action":"list","target":"tdx"})", status);
      Require(status == 200 && result.find("LKCS") != std::string::npos);
      auto update = JsonObject::Parse(to_hstring(Dispatch(
          R"({"action":"update","target":"tdx","name":"LKlong","mode":"replace","codes":["600000","920171"]})",
          status)));
      Require(status == 200 && update.GetNamedBoolean(L"verified") &&
              Field(update, L"verificationScope") == "disk" &&
              Field(update, L"id") == id &&
              Bytes(numeric) == "1600000\r\n2920171");
      Write(numeric, "1600000\r\n0000001");
      fs::rename(root, base / "offline");
      result = Dispatch(R"({"action":"list","target":"tdx"})", status);
      Require(status == 400 && result == R"({"error":"tdx_unsafe_directory"})");
      auto inspect = [&](const std::string& body) {
        return JsonObject::Parse(to_hstring(Dispatch(body, status)));
      };
      auto offline = inspect(query);
      Require(Field(offline, L"status") == "unavailable" &&
              offline.GetNamedBoolean(L"configured"));
      fs::rename(base / "offline", root);
      auto restored = inspect(R"({"action":"initialize","target":"tdx","mode":"restore"})");
      auto original = Field(state, L"bindingId");
      Require(!original.empty() && Field(restored, L"bindingId") == original &&
              restored.GetNamedBoolean(L"writable") && !restored.HasKey(L"path"));
      auto bad = inspect(R"({"action":"initialize","target":"tdx","mode":"replace","path":"relative"})");
      Require(Field(bad, L"error") == "tdx_home_invalid" &&
              Field(inspect(query), L"bindingId") == original);
      auto change = JsonObject::Parse(
          LR"({"action":"initialize","target":"tdx","mode":"update","prefix":"QA"})");
      Put(change, L"expectedBindingId", original);
      auto updated = inspect(to_string(change.Stringify()));
      Require(updated.GetNamedBoolean(L"writable") && Field(updated, L"prefix") == "QA" &&
              Field(updated, L"bindingId") != original);
      Require(Field(inspect(to_string(change.Stringify())), L"error") == "tdx_binding_changed");
      auto stale = JsonObject::Parse(LR"({"target":"tdx","action":"create","name":"QA1"})");
      Put(stale, L"expectedBindingId", original);
      Require(Field(inspect(to_string(stale.Stringify())), L"error") == "tdx_binding_changed");
      change.Remove(L"prefix");
      Put(change, L"mode", "clear");
      Put(change, L"expectedBindingId", Field(updated, L"bindingId"));
      auto cleared = inspect(to_string(change.Stringify()));
      Require(Field(cleared, L"status") == "unconfigured" && !authenticated(linked) &&
              !cleared.GetNamedBoolean(L"configured") && fs::exists(index));
    }
  } catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    throw;
  }
  fs::remove_all(base);
}
