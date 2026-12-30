#pragma once
#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <functional>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace sectors {
using namespace winrt::Windows::Data::Json;
using winrt::to_hstring;
using winrt::to_string;
using Codes = std::set<std::string>;
struct Group {
  std::string id, name;
};
struct Provider {
  virtual ~Provider() = default;
  virtual bool CanReplace() const { return false; }
  virtual std::vector<Group> List() = 0;
  virtual Codes Read(const Group&) = 0;
  virtual void Create(const std::string&) = 0;
  virtual void Change(const Group&, const std::string& action,
                      const std::string& newName, const Codes&) = 0;
};
struct Error : std::runtime_error {
  using runtime_error::runtime_error;
};
inline void Require(bool ok, const char* reason = "invalid_sector_request") {
  if (!ok) throw Error(reason);
}
inline void Put(JsonObject obj, const wchar_t* key, const std::string& value) {
  obj.SetNamedValue(key, JsonValue::CreateStringValue(to_hstring(value)));
}
inline void Number(JsonObject obj, const wchar_t* key, double value) {
  obj.SetNamedValue(key, JsonValue::CreateNumberValue(value));
}
inline std::string Field(JsonObject obj, const wchar_t* key) {
  return obj.HasKey(key) ? to_string(obj.GetNamedString(key)) : "";
}
bool ValidSectorName(const std::string&);
std::string Market(const std::string& code);
JsonObject Execute(Provider&, JsonObject, const std::string& prefix,
                   bool writable);
using WebCall = std::function<JsonObject(const std::string&, std::string)>;
std::unique_ptr<Provider> TdxFileProvider(const std::wstring& directory);
std::unique_ptr<Provider> ThsProvider(WebCall call);
Codes ParseThsCodes(JsonObject row);
std::string Dispatch(const std::string& body, int& status,
                     const std::function<std::wstring()>& linkedTdx = {});
}  // namespace sectors
