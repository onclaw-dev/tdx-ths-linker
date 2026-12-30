#include <windows.h>
#include "ths_session.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <sstream>

#include "sectors.h"

namespace sectors {
namespace fs = std::filesystem;
namespace {
std::string ThsMarket(const std::string& c) {
  auto m = Market(c);
  if (c.substr(0, 2) == "11") return "19";
  if (c.substr(0, 2) == "12") return "35";
  if (c[0] == '5') return "20";
  if (m == "BJ") return "71";
  if (m == "SZ") return c[0] == '3' ? "38" : "33";
  return c.substr(0, 3) == "688" ? "18" : "17";
}
std::map<std::string, std::string> ThsTypes(JsonObject row);
std::string Scalar(JsonObject obj, const wchar_t* key) {
  if (!obj.HasKey(key)) return {};
  auto v = obj.GetNamedValue(key);
  if (v.ValueType() == JsonValueType::Number) return to_string(v.Stringify());
  return to_string(v.GetString());
}
fs::path TdxHome(const std::string& path,
                 const std::function<std::wstring()>& linked) {
  auto home =
      path.empty() ? fs::path(linked ? linked() : L"") : fs::u8path(path);
  if (home.empty()) return {};
  Require(path.find('\0') == std::string::npos && home.is_absolute() &&
              home.root_name().native().size() == 2 &&
              GetDriveTypeW(home.root_path().c_str()) == DRIVE_FIXED,
          "tdx_home_invalid");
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
                (code[0] == '6' && (type == "17" || type == "22")) ||
                (code[0] == '3' && type == "33") || (m == "BJ" && type == "151"),
            "ths_unsupported_member");
    Require(result.emplace(code, type).second, "ths_invalid_content");
  }
  Require(
      !std::getline(types, type, '|') && count == std::to_string(result.size()),
      "ths_invalid_content");
  return result;
}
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
    auto data = Request(ths::GroupQuery);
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
namespace {
JsonObject State(const std::string& target, bool authenticated) {
  JsonObject out;
  Put(out, L"target", target);
  out.SetNamedValue(L"authenticated",
                    JsonValue::CreateBooleanValue(authenticated));
  return out;
}
bool Flag(JsonObject q, const wchar_t* key) {
  if (!q.HasKey(key)) return false;
  Require(q.GetNamedValue(key).ValueType() == JsonValueType::Boolean);
  return q.GetNamedBoolean(key);
}
JsonObject Run(JsonObject q, const std::function<std::wstring()>& linked) {
  auto target = Field(q, L"target"), action = Field(q, L"action");
  Require(target == "tdx" || target == "ths");
  bool init = action == "initialize", state = action == "authState";
  bool cookie = q.HasKey(L"cookie");
  std::string prefix = "LK";
  bool write = false;
  if (init || state) {
    for (auto field : q) {
      auto k = to_string(field.Key());
      if (k == "target" || k == "action") continue;
      Require(init);
      if (k == "prefix" || k == "writable") continue;
      if (target == "tdx")
        Require(k == "path");
      else if (cookie)
        Require(k == "cookie");
      else
        Require(k == "username" || k == "password" || k == "rememberPassword");
    }
    if (q.HasKey(L"prefix")) prefix = Field(q, L"prefix");
    Require(ValidSectorName(prefix));
    write = Flag(q, L"writable");
  }
  if (target == "ths") {
    ths::Store store;
    auto& r = store.record;
    if (init) {
      store.Initialize(q, prefix, write, Flag(q, L"rememberPassword"));
      auto result = State(target, true);
      Put(result, L"bindingId", r.binding);
      return result;
    }
    if (state) {
      if (r.ticket.user.empty() || r.blocked) return State(target, false);
      try {
        ThsProvider(ths::ManagedCall(store))->List();
        return State(target, true);
      } catch (const Error& e) {
        std::string reason = e.what();
        if (reason == "ths_login_required" ||
            reason == "ths_interaction_required")
          return State(target, false);
        throw;
      }
    }
    Require(!r.ticket.user.empty(), "ths_login_required");
    store.CheckBinding(q);
    auto result =
        Execute(*ThsProvider(ths::ManagedCall(store)), q, r.prefix, r.writable);
    if (action == "get" || action == "list")
      Put(result, L"bindingId", r.binding);
    return result;
  }
  SectorFile file("tdx");
  JsonObject settings;
  if (init) {
    Put(settings, L"path", Field(q, L"path"));
    Put(settings, L"prefix", prefix);
    settings.SetNamedValue(L"writable", JsonValue::CreateBooleanValue(write));
  } else if (auto saved = file.Read()) {
    settings = saved;
    prefix = Field(settings, L"prefix");
    write = Flag(settings, L"writable");
  }
  auto path = Field(settings, L"path");
  std::unique_ptr<Provider> provider;
  try {
    auto home = TdxHome(path, linked);
    if (!home.empty())
      provider = TdxFileProvider((home / L"T0002" / L"blocknew").wstring());
    if ((init || state) && provider) provider->List();
  } catch (const Error&) {
    if (!state && !(init && path.empty())) throw;
    provider.reset();
  }
  if (init) file.Write(settings);
  if (init || state) return State(target, bool(provider));
  Require(bool(provider), "tdx_unavailable");
  auto result = Execute(*provider, q, prefix, write);
  Put(result, L"verificationScope", "disk");
  if (!result.HasKey(L"warning") &&
      (result.GetNamedBoolean(L"created", false) || action == "rename" ||
       action == "delete")) {
    Put(result, L"warning", "tdx_catalog_reload_unverified");
  }
  return result;
}
}  // namespace
std::string Dispatch(const std::string& body, int& status,
                     const std::function<std::wstring()>& linked) {
  status = 400;
  try {
    JsonObject q{nullptr};
    Require(JsonObject::TryParse(to_hstring(body), q));
    auto data = to_string(Run(q, linked).Stringify());
    status = 200;
    return data;
  } catch (const Error& e) {
    return std::string("{\"error\":\"") + e.what() + "\"}";
  } catch (...) {
    return R"({"error":"invalid_sector_data"})";
  }
}
}  // namespace sectors
