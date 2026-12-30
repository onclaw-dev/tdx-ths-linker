#include "sectors.h"

#include <algorithm>
#include <iterator>

namespace sectors {
std::string Market(const std::string& code) {
  Require(code.size() == 6 &&
          code.find_first_not_of("0123456789") == std::string::npos);
  if (code[0] == '6' || code.substr(0, 2) == "11" ||
      code.substr(0, 3) == "588" || code.substr(0, 3) == "589")
    return "SH";
  if (code[0] == '0' || code[0] == '3' || code.substr(0, 2) == "12")
    return "SZ";
  if (code[0] == '4' || code[0] == '8' || code.substr(0, 2) == "92")
    return "BJ";
  throw Error("unsupported_market");
}
bool ValidSectorName(const std::string& name) {
  return !name.empty() && name.size() <= 128 && name.front() != ' ' &&
         name.back() != ' ' &&
         std::none_of(name.begin(), name.end(),
                      [](unsigned char c) { return c < 32; });
}
namespace {
Codes Minus(const Codes& a, const Codes& b) {
  Codes out;
  std::set_difference(a.begin(), a.end(), b.begin(), b.end(),
                      std::inserter(out, out.end()));
  return out;
}
JsonArray Array(const Codes& codes) {
  JsonArray values;
  for (auto& c : codes)
    values.Append(JsonValue::CreateStringValue(to_hstring(c)));
  return values;
}
JsonObject Info(const Group& g) {
  JsonObject obj;
  Put(obj, L"id", g.id);
  Put(obj, L"name", g.name);
  return obj;
}

Group Resolve(const std::vector<Group>& groups, const std::string& id,
              const std::string& name) {
  Group found;
  for (auto& g : groups) {
    if (id.empty() ? g.name == name : g.id == id) {
      Require(found.id.empty(), "ambiguous_sector");
      found = g;
    }
  }
  return found;
}
}  // namespace

JsonObject Execute(Provider& p, JsonObject q, const std::string& prefix,
                   bool writable) {
  const auto target = Field(q, L"target"), action = Field(q, L"action");
  const auto id = Field(q, L"id"), name = Field(q, L"name"),
             next = Field(q, L"newName");
  const auto mode = Field(q, L"mode");
  const bool create =
      q.HasKey(L"createIfMissing") && q.GetNamedBoolean(L"createIfMissing");
  Require(target == "tdx" || target == "ths");
  Require(ValidSectorName(prefix), "sector_disabled");
  Require(action == "list" || action == "get" || action == "create" ||
          action == "delete" || action == "rename" || action == "update");
  for (auto field : q) {
    const auto key = to_string(field.Key());
    Require(key == "action" || key == "target" ||
            (action != "list" && key == "name") ||
            (action != "list" && action != "create" && key == "id") ||
            (action == "rename" && key == "newName") ||
            (action == "update" &&
             (key == "mode" || key == "codes" || key == "createIfMissing")));
  }
  const bool write = action != "list" && action != "get";
  Require(!write || writable, "sector_read_only");
  auto allowed = [&](const std::string& s) {
    return ValidSectorName(s) && s.rfind(prefix, 0) == 0;
  };
  if (action != "list")
    Require((ValidSectorName(id) && name.empty()) || (id.empty() && allowed(name)));
  if (action == "rename") {
    Require(target == "tdx", "unsupported_sector_operation");
    Require(allowed(next));
  }
  if (action == "create" || create) Require(allowed(name));
  Require(!create ||
          (action == "update" && (mode == "replace" || mode == "add")));
  Codes input;
  if (action == "update") {
    Require(mode == "add" || mode == "remove" || mode == "replace" ||
            mode == "clear");
    if (mode == "clear")
      Require(!q.HasKey(L"codes"));
    else {
      Require(q.HasKey(L"codes") &&
              q.GetNamedValue(L"codes").ValueType() == JsonValueType::Array);
      auto codes = q.GetNamedArray(L"codes");
      Require(codes.Size() && codes.Size() <= 1000);
      for (auto value : codes) {
        Require(value.ValueType() == JsonValueType::String);
        auto code = to_string(value.GetString());
        Market(code);
        input.insert(code);
      }
    }
  } else
    Require(!q.HasKey(L"codes") && mode.empty());
  auto groups = p.List();
  JsonObject out;
  Put(out, L"target", target);
  if (action == "list") {
    JsonArray items;
    for (auto& g : groups)
      if (allowed(g.name)) items.Append(Info(g));
    out.SetNamedValue(L"sectors", items);
    return out;
  }
  auto g = Resolve(groups, id, name);
  bool created = false;
  if (action == "create") Require(g.id.empty(), "sector_exists");
  if (g.id.empty() && (action == "create" || create)) {
    p.Create(name);
    g = Resolve(p.List(), "", name);
    Require(!g.id.empty(), "sector_unverified");
    created = true;
  }
  Require(!g.id.empty() && allowed(g.name), "sector_not_found");
  out = Info(g);
  Put(out, L"target", target);
  if (action == "delete" || action == "rename") {
    if (action == "rename")
      Require(Resolve(groups, "", next).id.empty(), "sector_exists");
    p.Change(g, action, next, {});
    auto after = Resolve(p.List(), g.id, "");
    Require(action == "delete" ? after.id.empty() : after.name == next,
            "sector_unverified");
    if (action == "rename") Put(out, L"name", next);
  }
  if (action == "get") out.SetNamedValue(L"codes", Array(p.Read(g)));
  bool verified = true;
  if (action == "update") {
    auto before = p.Read(g);
    Codes desired = input;
    if (mode == "add") desired.insert(before.begin(), before.end());
    if (mode == "remove") desired = Minus(before, input);
    auto add = Minus(desired, before), drop = Minus(before, desired);
    auto actual = before;
    auto refresh = [&] {
      try {
        auto current = Resolve(p.List(), g.id, "");
        Require(current.name == g.name);
        actual = p.Read(current);
      } catch (...) {
        throw Error("sector_unverified");
      }
    };
    try {
      if (p.CanReplace() && desired != before) {
        p.Change(g, "replace", "", desired);
        refresh();
      } else if (!add.empty()) {
        p.Change(g, "add", "", add);
        refresh();
      }
      if (!p.CanReplace() && !drop.empty() && Minus(desired, actual).empty() &&
          Minus(actual, desired) == drop) {
        p.Change(g, mode == "clear" ? "clear" : "remove", "", drop);
        refresh();
      }
    } catch (const Error& e) {
      refresh();
      Put(out, L"warning", e.what());
    } catch (...) {
      refresh();
      Put(out, L"warning", "sector_provider_error");
    }
    auto missing = Minus(desired, actual), extra = Minus(actual, desired);
    verified = missing.empty() && extra.empty();
    missing.insert(extra.begin(), extra.end());
    out.SetNamedValue(L"failed", Array(missing));
    Number(out, L"requested", input.size());
    Number(out, L"added", Minus(actual, before).size());
    Number(out, L"removed", Minus(before, actual).size());
    Number(out, L"unchanged", before.size() - Minus(before, actual).size());
    Number(out, L"total", actual.size());
    Put(out, L"mode", mode);
  }
  out.SetNamedValue(L"created", JsonValue::CreateBooleanValue(created));
  out.SetNamedValue(L"verified", JsonValue::CreateBooleanValue(verified));
  return out;
}
}  // namespace sectors
