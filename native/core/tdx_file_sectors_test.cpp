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
  auto index = root / "blocknew.cfg", a = root / "AICS.blk",
       b = root / "AICSE.blk";
  auto p = TdxFileProvider(root.wstring());
  auto run = [&](std::string fields) {
    return Execute(
        *p,
        JsonObject::Parse(to_hstring("{\"target\":\"tdx\"," + fields + "}")),
        "AI", true);
  };
  try {
    Require(p->List().empty());
    Write(root / "AI1000.blk", "orphan");
    auto g = run(R"("action":"create","name":"AI新建")");
    Require(Field(g, L"id") == "AI1001" &&
            Bytes(root / "AI1000.blk") == "orphan");
    run(R"("action":"delete","name":"AI新建")");
    Require(Bytes(index).empty() && !fs::exists(root / "AI1001.blk"));
    auto first = Record("AI\xb2\xe2\xca\xd4", "AICS");
    auto second = Record("AI\xb2\xe2\xca\xd4\xb6\xfe", "AICSE");
    auto raw = "\r\n1600000\r\n0000001\r\n0300750\r\n2920171";
    Write(index, first + second);
    Write(a, raw);
    Write(b, "");
    Require(p->List().size() == 2);
    Require(run(R"("action":"get","name":"AI测试")")
                .GetNamedArray(L"codes")
                .Size() == 4);
    auto r = run(
        R"("action":"update","id":"AICS","mode":"replace","codes":["920171","600000","600519","600519"])");
    Require(r.GetNamedBoolean(L"verified") &&
            Bytes(a) == "\r\n1600000\r\n2920171\r\n1600519");
    Require(Bytes(root / "AICS.blk.onclaw.bak") == raw);
    run(R"("action":"update","id":"AICS","mode":"clear")");
    Require(Bytes(a).empty());
    run(R"("action":"update","id":"AICSE","mode":"add","codes":["000001"])");
    Require(Bytes(b) == "\r\n0000001");
    run(R"("action":"rename","id":"AICSE","newName":"AI2")");
    Require(Bytes(index) == first + Record("AI2", "AICSE") &&
            Bytes(b) == "\r\n0000001");
    Reject([&] { run(R"("action":"rename","id":"AICSE","newName":"AI😀")"); });
    auto group = p->List().back();
    p->Read(group);
    Write(b, "\r\n1600000");
    Reject([&] { p->Change(group, "replace", "", {}); });
    Require(Bytes(b) == "\r\n1600000");
    Write(index, first + second);
    Reject([&] { p->Change(group, "rename", "AI3", {}); });
    Write(b, "unknown");
    Reject([&] { run(R"("action":"delete","id":"AICSE")"); });
    Require(Bytes(index) == first + second && Bytes(b) == "unknown");
    Write(b, "\r\n0000001");
    {
      // Simulate a desktop reader that prevents moving the member file.
      winrt::handle held(CreateFileW(b.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                     nullptr, OPEN_EXISTING, 0, nullptr));
      Require(held.get() != INVALID_HANDLE_VALUE);
      Reject([&] { run(R"("action":"delete","id":"AICSE")"); });
      Require(Bytes(index) == first + second && Bytes(b) == "\r\n0000001");
    }
    run(R"("action":"delete","id":"AICSE")");
    Require(Bytes(index) == first && !fs::exists(b) &&
            Bytes(root / "AICSE.blk.onclaw.bak") == "\r\n0000001");
    for (auto bad : {first + "!", first + first, Record("AI", "..\\ZXG"),
                     Record("AI", "CON")}) {
      Write(index, bad);
      Reject([&] { p->List(); });
    }
    Write(index, Record("AI1", "zxg") + Record("AI2", "TJG"));
    Require(p->List().empty());
    Write(index, first);
    fs::create_hard_link(a, root / "other.blk");
    Reject([&] { run(R"("action":"get","id":"AICS")"); });
    SetEnvironmentVariableW(L"ONCLAW_TDX_HOME", base.c_str());
    SetEnvironmentVariableW(L"ONCLAW_TDX_SECTOR_ENABLED", L"true");
    SetEnvironmentVariableW(L"ONCLAW_SECTOR_PREFIX", L"AI");
    SetEnvironmentVariableW(L"ONCLAW_SECTOR_WRITE_ENABLED", L"true");
    SetEnvironmentVariableW(L"ONCLAW_TDX_SECTOR_DRIVER", L"file");
    int status;
    auto created = JsonObject::Parse(to_hstring(Dispatch(
        R"({"action":"update","target":"tdx","name":"AI自动","mode":"add","codes":["600000"],"createIfMissing":true})",
        status)));
    Require(status == 200 && Field(created, L"verificationScope") == "disk" &&
            Field(created, L"warning") == "tdx_catalog_reload_unverified");
    const auto saved = Bytes(index);
    for (auto mode : {L"tq", L"bad"}) {
      SetEnvironmentVariableW(L"ONCLAW_TDX_SECTOR_DRIVER", mode);
      auto result = Dispatch(
          R"({"action":"create","target":"tdx","name":"AIblocked"})", status);
      Require(status == 400 && result == R"({"error":"tdx_invalid_driver"})" &&
              Bytes(index) == saved);
    }
    const std::string id = "1798563959955035100";
    const auto numeric = root / (id + ".blk");
    Write(index, saved + Record("AIlong", id));
    Write(numeric, "1600000\r\n0000001");
    const wchar_t* modes[] = {nullptr, L"auto", L"file"};
    for (auto mode : modes) {
      SetEnvironmentVariableW(L"ONCLAW_TDX_SECTOR_DRIVER", mode);
      auto result = Dispatch(R"({"action":"list","target":"tdx"})", status);
      Require(status == 200 && result.find("AICS") != std::string::npos);
      auto update = JsonObject::Parse(to_hstring(Dispatch(
          R"({"action":"update","target":"tdx","name":"AIlong","mode":"replace","codes":["600000","920171"]})",
          status)));
      Require(status == 200 && update.GetNamedBoolean(L"verified") &&
              Field(update, L"verificationScope") == "disk" &&
              Field(update, L"id") == id &&
              Bytes(numeric) == "1600000\r\n2920171");
      Write(numeric, "1600000\r\n0000001");
      fs::rename(root, base / "offline");
      result = Dispatch(R"({"action":"list","target":"tdx"})", status);
      Require(status == 400 && result == R"({"error":"tdx_unsafe_directory"})");
      fs::rename(base / "offline", root);
    }
  } catch (const std::exception& e) {
    std::cerr << e.what() << std::endl;
    throw;
  }
  fs::remove_all(base);
}
