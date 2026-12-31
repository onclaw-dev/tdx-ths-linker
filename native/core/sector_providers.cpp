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
fs::path TdxHome(const std::string& path) {
  auto home = fs::u8path(path);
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
void SetFlag(JsonObject out, const wchar_t* name, bool value) {
  out.SetNamedValue(name, JsonValue::CreateBooleanValue(value));
}
JsonObject State(const std::string& target, const std::string& status,
                 const std::string& binding, const std::string& prefix, bool write) {
  JsonObject out;
  Put(out, L"target", target);
  Put(out, L"status", status);
  Put(out, L"prefix", prefix);
  if (!binding.empty()) Put(out, L"bindingId", binding);
  SetFlag(out, L"configured", !binding.empty());
  SetFlag(out, L"authenticated", status == "ready");
  SetFlag(out, L"writable", write);
  return out;
}
bool Flag(JsonObject q, const wchar_t* key) {
  if (!q.HasKey(key)) return false;
  Require(q.GetNamedValue(key).ValueType() == JsonValueType::Boolean);
  return q.GetNamedBoolean(key);
}
std::string ThsStatus(ths::Store& store) {
  auto& r = store.record;
  if (r.ticket.user.empty()) return "unconfigured";
  if (r.blocked) return "interaction_required";
  try {
    ThsProvider(ths::ManagedCall(store))->List();
    return "ready";
  } catch (const Error& e) {
    std::string reason = e.what();
    if (reason == "ths_login_required") return "login_required";
    if (reason == "ths_interaction_required") return "interaction_required";
    if (reason == "ths_network_error" || reason == "ths_http_error" ||
        reason == "ths_batch_timeout" || reason == "ths_retry_later" ||
        reason == "ths_request_rejected" || reason == "ths_invalid_response")
      return "unavailable";
    throw;
  }
}

JsonObject Run(JsonObject q, const std::function<std::wstring()>& linked) {
  auto target = Field(q, L"target"), action = Field(q, L"action");
  Require(target == "tdx" || target == "ths");
  const bool init = action == "initialize", state = action == "authState";
  const bool legacy = init && !q.HasKey(L"mode");
  const auto mode = init ? Field(q, L"mode") : "";
  const bool replace = legacy || mode == "replace";
  const bool update = mode == "update", clear = mode == "clear";
  const bool guarded = q.HasKey(L"expectedBindingId");
  const bool cookie = q.HasKey(L"cookie");
  std::string prefix = "LK";
  bool write = false;
  if (init || state) {
    Require(state || replace || update || clear || mode == "restore");
    for (auto field : q) {
      auto k = to_string(field.Key());
      if (k == "target" || k == "action") continue;
      Require(init);
      if (k == "mode") continue;
      if (k == "expectedBindingId" && (replace || update || clear)) continue;
      Require(replace || update);
      if (k == "prefix" || k == "writable") continue;
      if (target == "tdx")
        Require(replace && k == "path");
      else if (update)
        Require(k == "rememberPassword" && !Flag(q, L"rememberPassword"));
      else if (cookie)
        Require(k == "cookie");
      else
        Require(k == "username" || k == "password" || k == "rememberPassword");
    }
    if (update)
      Require(q.HasKey(L"prefix") || q.HasKey(L"writable") ||
              q.HasKey(L"rememberPassword"));
    if (q.HasKey(L"prefix")) prefix = Field(q, L"prefix");
    Require(ValidSectorName(prefix));
    write = Flag(q, L"writable");
  }
  if (target == "ths") {
    ths::Store store;
    auto& r = store.record;
    if (init || state) {
      if (guarded || update || clear) store.CheckBinding(q);
      if (replace)
        store.Initialize(q, prefix, write, Flag(q, L"rememberPassword"));
      if (update)
        store.Update(q.HasKey(L"prefix") ? prefix : r.prefix,
                     q.HasKey(L"writable") ? write : r.writable,
                     q.HasKey(L"rememberPassword"));
      if (clear) store.Clear();
      auto status = replace ? std::string("ready") : ThsStatus(store);
      auto out = State(target, status, r.binding, r.prefix, r.writable);
      if (!r.method.empty()) Put(out, L"authMethod", r.method);
      SetFlag(out, L"passwordSaved", !r.password.empty());
      return out;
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
  auto saved = file.Read();
  const bool cleared = saved && Flag(saved, L"cleared");
  auto settings = saved && !cleared ? saved : JsonObject{};
  auto binding = Field(settings, L"binding");
  auto path = Field(settings, L"path");
  const auto oldPrefix = saved && !cleared ? Field(settings, L"prefix") : "LK";
  const bool oldWrite = Flag(settings, L"writable");
  if (!replace) {
    if (!update || !q.HasKey(L"prefix")) prefix = oldPrefix;
    if (!update || !q.HasKey(L"writable")) write = oldWrite;
  }

  // Bind follow mode to the directory actually selected for this request.
  const auto current = path.empty() && !cleared && linked ? linked() : L"";
  auto effective = path.empty() ? to_string(current) : path;
  bool changed = !binding.empty() && Field(settings, L"home") != effective;
  if (guarded || update || clear) {
    auto expected = Field(q, L"expectedBindingId");
    Require(!expected.empty(), "tdx_binding_required");
    Require(!changed && expected == binding, "tdx_binding_changed");
    q.Remove(L"expectedBindingId");
  }
  if (clear) {
    JsonObject empty;
    SetFlag(empty, L"cleared", true);
    file.Write(empty);
    auto out = State(target, "unconfigured", "", "LK", false);
    SetFlag(out, L"explicitDirectory", false);
    return out;
  }
  if (replace) {
    Require(legacy || q.HasKey(L"path"));
    auto next = Field(q, L"path");
    changed = changed || path != next;
    if (next.empty() && (!path.empty() || cleared))
      effective = linked ? to_string(linked()) : "";
    else if (!next.empty())
      effective = next;
    path = next;
  }
  const bool configured = replace || (saved && !cleared) || !effective.empty();
  std::unique_ptr<Provider> provider;
  try {
    auto home = TdxHome(effective);
    if (!home.empty())
      provider = TdxFileProvider((home / L"T0002" / L"blocknew").wstring());
    if ((init || state) && provider) provider->List();
  } catch (const Error&) {
    if ((!init && !state) || (replace && !path.empty())) throw;
    provider.reset();
  }
  if (configured && (binding.empty() || changed || oldPrefix != prefix ||
                     oldWrite != write)) {
    binding = ths::NewId();
    Put(settings, L"binding", binding);
    Put(settings, L"home", effective);
    Put(settings, L"path", path);
    Put(settings, L"prefix", prefix);
    SetFlag(settings, L"writable", write);
    file.Write(settings);
  }
  if (init || state) {
    auto out = State(target, provider ? "ready" : configured ? "unavailable" : "unconfigured",
                     binding, prefix, write);
    SetFlag(out, L"explicitDirectory", !path.empty());
    return out;
  }
  Require(bool(provider), "tdx_unavailable");
  auto result = Execute(*provider, q, prefix, write);
  if (action == "list" || action == "get") Put(result, L"bindingId", binding);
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
