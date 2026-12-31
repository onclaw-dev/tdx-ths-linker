#include <windows.h>
#include <wincrypt.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <sddl.h>
#include <ctime>
#include "ths_session.h"

namespace sectors {
namespace fs = std::filesystem;
namespace {
using namespace ths;
void Check(bool ok) { Require(ok, "sector_storage_unavailable"); }
void Wipe(std::string& s) {
  SecureZeroMemory(s.data(), s.size());
  s.clear();
}
struct Blob {
  DATA_BLOB data{};
  ~Blob() {
    if (data.pbData) {
      SecureZeroMemory(data.pbData, data.cbData);
      LocalFree(data.pbData);
    }
  }
};
fs::path Root() {
#ifdef ONCLAW_TEST_SESSION_ROOT
  // Only linked into isolated CTest executables. Never consult a real account.
  struct TestRoot {
    fs::path path = fs::temp_directory_path() / NewId();
    ~TestRoot() {
      std::error_code ec;
      for (auto target : {"ths", "tdx"}) {
        fs::remove(path / target / "session.bin", ec);
        fs::remove(path / target / "session.lock", ec);
        fs::remove(path / target, ec);
      }
      fs::remove(path, ec);
    }
  };
  static TestRoot root;
  return root.path;
#else
  PWSTR path = nullptr;
  Check(SUCCEEDED(
      SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path)));
  std::unique_ptr<void, decltype(&CoTaskMemFree)> freePath(path, CoTaskMemFree);
  return fs::path(path) / L"OnclawTdxThsData";
#endif
}
void Directory(const fs::path& path) {
  PSECURITY_DESCRIPTOR sd = nullptr;
  Check(ConvertStringSecurityDescriptorToSecurityDescriptorW(
      L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;OW)", SDDL_REVISION_1, &sd, nullptr));
  std::unique_ptr<void, decltype(&LocalFree)> freeSd(sd, LocalFree);
  SECURITY_ATTRIBUTES attrs{sizeof(attrs), sd, FALSE};
  Check(CreateDirectoryW(path.c_str(), &attrs) ||
        GetLastError() == ERROR_ALREADY_EXISTS);
  auto flags = GetFileAttributesW(path.c_str());
  Check((flags & FILE_ATTRIBUTE_DIRECTORY) &&
        !(flags & FILE_ATTRIBUTE_REPARSE_POINT));
}
winrt::handle Open(const fs::path& path, DWORD access, DWORD mode) {
  auto raw = CreateFileW(path.c_str(), access, 0, nullptr, mode,
                         FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (raw == INVALID_HANDLE_VALUE) {
    auto error = GetLastError();
    if (error == ERROR_FILE_NOT_FOUND && mode == OPEN_EXISTING) return {};
    Require(error != ERROR_SHARING_VIOLATION, "sector_busy");
    Check(false);
  }
  winrt::handle h(raw);
  BY_HANDLE_FILE_INFORMATION info{};
  Check(GetFileInformationByHandle(h.get(), &info) &&
        info.nNumberOfLinks == 1 &&
        !(info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT));
  return h;
}
JsonObject Serialize(const Record& r) {
  JsonObject o;
  Number(o, L"schema", 1);
  Put(o, L"binding", r.binding);
  Put(o, L"method", r.method);
  Put(o, L"prefix", r.prefix);
  Put(o, L"account", r.account);
  Put(o, L"password", r.password);
  Put(o, L"user", r.ticket.user);
  Put(o, L"cookie", r.ticket.cookie);
  Number(o, L"expires", double(r.ticket.expires));
  Number(o, L"retry", double(r.retryAt));
  auto flag = [&](auto k, bool v) {
    o.SetNamedValue(k, JsonValue::CreateBooleanValue(v));
  };
  flag(L"write", r.writable);
  flag(L"blocked", r.blocked);
  return o;
}
void Load(JsonObject o, Record& r) {
  Check(o.GetNamedNumber(L"schema") == 1);
  r.binding = Field(o, L"binding");
  r.prefix = Field(o, L"prefix");
  r.account = Field(o, L"account");
  r.password = Field(o, L"password");
  r.method = Field(o, L"method");
  if (r.method.empty() && !r.password.empty()) r.method = "password";
  r.ticket.user = Field(o, L"user");
  r.ticket.cookie = Field(o, L"cookie");
  r.ticket.expires = static_cast<int64_t>(o.GetNamedNumber(L"expires"));
  r.retryAt = static_cast<int64_t>(o.GetNamedNumber(L"retry"));
  r.writable = o.GetNamedBoolean(L"write");
  r.blocked = o.GetNamedBoolean(L"blocked");
  Check(!r.binding.empty() && !r.prefix.empty() && !r.ticket.user.empty() &&
        !r.ticket.cookie.empty());
}
}  // namespace

namespace ths {
std::string NewId() {
  BYTE bytes[16];
  Check(BCryptGenRandom(nullptr, bytes, sizeof(bytes),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0);
  std::string id;
  for (auto b : bytes) {
    id += "0123456789abcdef"[b >> 4];
    id += "0123456789abcdef"[b & 15];
  }
  return id;
}
void Record::Forget() {
  Wipe(account);
  Wipe(password);
}
Record::~Record() {
  Forget();
  Wipe(ticket.cookie);
}
}  // namespace ths
SectorFile::SectorFile(const std::string& target, fs::path root) {
  Require(target == "tdx" || target == "ths");
  if (root.empty()) root = Root();
  Directory(root);
  directory = root / target;
  Directory(directory);
  lock = Open(directory / L"session.lock", GENERIC_READ | GENERIC_WRITE,
              OPEN_ALWAYS);
}
JsonObject SectorFile::Read() const try {
  auto file = Open(directory / L"session.bin", GENERIC_READ, OPEN_EXISTING);
  if (!file) return nullptr;
  LARGE_INTEGER len{};
  Check(GetFileSizeEx(file.get(), &len) && len.QuadPart > 0 &&
        len.QuadPart <= 131072);
  std::vector<BYTE> bytes(len.LowPart);
  DWORD n = 0;
  Check(ReadFile(file.get(), bytes.data(), len.LowPart, &n, nullptr) &&
        n == len.LowPart);
  DATA_BLOB input{n, bytes.data()};
  Blob clear;
  Check(CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN, &clear.data));
  return JsonObject::Parse(to_hstring(
      std::string_view((char*)clear.data.pbData, clear.data.cbData)));
} catch (const Error&) {
  throw;
} catch (...) {
  throw Error("sector_storage_unavailable");
}

void SectorFile::Write(JsonObject data) {
  auto raw = to_string(data.Stringify());
  DATA_BLOB input{static_cast<DWORD>(raw.size()), (BYTE*)raw.data()};
  Blob sealed;
  auto ok = CryptProtectData(&input, L"Onclaw Sectors", nullptr, nullptr,
                             nullptr, CRYPTPROTECT_UI_FORBIDDEN, &sealed.data);
  Wipe(raw);
  Check(ok && sealed.data.cbData <= 131072);
  auto path = directory / L"session.tmp";
  // A crashed writer can leave only an encrypted staging file.
  if (!DeleteFileW(path.c_str())) Check(GetLastError() == ERROR_FILE_NOT_FOUND);
  auto out = Open(path, GENERIC_WRITE, CREATE_NEW);
  try {
    DWORD n = 0;
    Check(WriteFile(out.get(), sealed.data.pbData, sealed.data.cbData, &n,
                    nullptr) &&
          n == sealed.data.cbData && FlushFileBuffers(out.get()));
    out.close();
    Check(MoveFileExW(path.c_str(), (directory / L"session.bin").c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH));
  } catch (...) {
    out.close();
    DeleteFileW(path.c_str());
    throw;
  }
}
namespace ths {
Store::Store(fs::path root) : file("ths", root) {
  if (auto data = file.Read()) {
    if (!data.GetNamedBoolean(L"cleared", false)) Load(data, record);
  }
}
void Store::Save() { file.Write(Serialize(record)); }
void Store::Clear() {
  JsonObject empty;
  empty.SetNamedValue(L"cleared", JsonValue::CreateBooleanValue(true));
  file.Write(empty);
  record.Forget();
  Wipe(record.ticket.cookie);
  record = Record{};
}
void Store::Update(const std::string& prefix, bool writable, bool forget) {
  if (record.prefix != prefix || record.writable != writable)
    record.binding = NewId();
  record.prefix = prefix;
  record.writable = writable;
  if (forget) record.Forget();
  Save();
}
void Store::Initialize(JsonObject q, const std::string& prefix, bool writable,
                       bool remember, const Request& send) {
  const auto deadline = GetTickCount64() + 90000;
  const bool cookie = q.HasKey(L"cookie");
  auto user = Field(q, L"username"), pass = Field(q, L"password");
  Require(cookie || (!user.empty() && !pass.empty() && user.size() <= 256 &&
                     pass.size() <= 1024));
  auto ticket = cookie ? ImportCookie(Field(q, L"cookie"), deadline, send)
                       : Exchange(user, pass, deadline, send);
  Install(std::move(ticket), remember ? user : "", remember ? pass : "", prefix,
          writable, cookie ? "cookie" : "password");
  Wipe(pass);
}
void Store::Install(Ticket value, const std::string& account,
                    const std::string& password, const std::string& prefix,
                    bool writable, const std::string& method) {
  auto& r = record;
  r.method = method;
  if (value.user != r.ticket.user || r.prefix != prefix ||
      r.writable != writable)
    r.binding = NewId();
  r.prefix = prefix;
  r.writable = writable;
  r.blocked = false;
  r.retryAt = 0;
  r.Forget();
  Wipe(r.ticket.cookie);
  r.ticket = std::move(value);
  if (!password.empty()) {
    r.account = account;
    r.password = password;
  }
  Save();
}
void Store::CheckBinding(JsonObject q) const {
  auto action = Field(q, L"action");
  if (action == "list" || action == "get") return;
  auto expected = Field(q, L"expectedBindingId");
  Require(!expected.empty(), "ths_binding_required");
  Require(expected == record.binding, "ths_binding_changed");
  q.Remove(L"expectedBindingId");
}
void Store::Renew(Deadline deadline, const Request& send) {
  auto& r = record;
  Require(!r.blocked, "ths_interaction_required");
  if (r.password.empty()) {
    if (r.ticket.expires != 1) {
      r.ticket.expires = 1;
      Save();
    }
    throw Error("ths_login_required");
  }
  Require(time(nullptr) >= r.retryAt, "ths_retry_later");
  r.ticket.expires = 1;
  r.retryAt = time(nullptr) + 900;
  // Persist the cooldown before sending. A timeout or crash must be recoverable.
  Save();
  Ticket candidate;
  try {
    candidate = Exchange(r.account, r.password, deadline, send);
    Require(candidate.user == r.ticket.user, "ths_interaction_required");
  } catch (const Error& e) {
    if (std::string(e.what()) == "ths_interaction_required") {
      r.blocked = true;
      Save();
    }
    throw;
  }
  Wipe(r.ticket.cookie);
  r.ticket = std::move(candidate);
  r.blocked = false;
  Save();
}
WebCall ManagedCall(Store& store, Request send) {
  return [&store, send, deadline = GetTickCount64() + 90000, mutated = false,
          renewed = false](const std::string& path, std::string body) mutable {
    auto& r = store.record;
    Require(!r.blocked, "ths_interaction_required");
    auto renew = [&] {
      if (mutated || renewed || !body.empty()) {
        r.ticket.expires = 1;
        store.Save();
        throw Error(mutated ? "sector_unverified" : "ths_login_required");
      }
      renewed = true;
      store.Renew(deadline, send);
    };
    if (r.ticket.expires && r.ticket.expires <= time(nullptr)) renew();
    if (!body.empty()) mutated = true;
    JsonObject result{nullptr};
    try {
      result = Groups(path, body, r.ticket.cookie, deadline, send);
      if (Expired(result)) {
        renew();
        result = Groups(path, body, r.ticket.cookie, deadline, send);
        if (Expired(result)) renew();
      }
    } catch (...) {
      if (mutated) throw Error("sector_unverified");
      throw;
    }
    return result;
  };
}
}  // namespace ths
}  // namespace sectors
