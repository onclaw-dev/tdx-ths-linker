#include <windows.h>
#include "sectors.h"

#include <algorithm>
#include <filesystem>
#include <map>
#include <optional>

namespace sectors {
namespace {
using Path = std::filesystem::path;
using Snapshot = std::optional<std::string>;
constexpr size_t kStride = 120, kId = 50, kMaxBytes = 1024 * 1024;

void ValidateDirectory(Path path) {
  Require(path.is_absolute() && path.root_name().native().size() == 2,
          "tdx_home_invalid");
  for (; path != path.root_path(); path = path.parent_path()) {
    const DWORD attr = GetFileAttributesW(path.c_str());
    Require(attr != INVALID_FILE_ATTRIBUTES &&
                (attr & FILE_ATTRIBUTE_DIRECTORY) &&
                !(attr & FILE_ATTRIBUTE_REPARSE_POINT),
            "tdx_unsafe_directory");
  }
}

Snapshot Load(const Path& path) {
  auto h = CreateFileW(path.c_str(), GENERIC_READ,
                       FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                       OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h == INVALID_HANDLE_VALUE) {
    if (GetLastError() == ERROR_FILE_NOT_FOUND) return std::nullopt;
    throw Error("tdx_file_unavailable");
  }
  winrt::handle file(h);
  BY_HANDLE_FILE_INFORMATION info{};
  Require(GetFileInformationByHandle(h, &info) && info.nNumberOfLinks == 1 &&
              !(info.dwFileAttributes &
                (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) &&
              !info.nFileSizeHigh && info.nFileSizeLow <= kMaxBytes,
          "tdx_unsafe_file");
  std::string data(info.nFileSizeLow, '\0');
  DWORD n = 0;
  Require(ReadFile(h, data.data(), info.nFileSizeLow, &n, nullptr) &&
              n == data.size(),
          "tdx_read_failed");
  return data;
}

Path Backup(Path path) { return path += L".onclaw.bak"; }

// A failed write never truncates the destination. Keep the last complete
// version alongside it so the operator can recover after a process crash.
void Publish(const Path& path, const Snapshot& expected,
             const std::string& data) {
  Require(data.size() <= kMaxBytes, "tdx_file_limit");
  ValidateDirectory(path.parent_path());
  Path stage = path;
  stage += L".onclaw." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
  HANDLE h = CreateFileW(stage.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  Require(h != INVALID_HANDLE_VALUE, "tdx_stage_failed");
  try {
    winrt::handle file(h);
    DWORD n = 0;
    Require(WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &n,
                      nullptr) &&
                n == data.size() && FlushFileBuffers(h),
            "tdx_write_failed");
    file.close();
    if (expected) Load(Backup(path));  // reject links and non-regular backups
    Require(Load(path) == expected, "tdx_file_conflict");
    if (expected) {
      Require(ReplaceFileW(path.c_str(), stage.c_str(), Backup(path).c_str(), 0,
                           nullptr, nullptr),
              "tdx_replace_failed");
    } else {
      Require(MoveFileExW(stage.c_str(), path.c_str(), MOVEFILE_WRITE_THROUGH),
              "tdx_file_conflict");
    }
  } catch (...) {
    DeleteFileW(stage.c_str());
    throw;
  }
}

std::string EncodeName(const std::string& name) {
  auto wide = to_hstring(name);
  char buffer[48]{};
  BOOL substituted = FALSE;
  int n = WideCharToMultiByte(936, WC_NO_BEST_FIT_CHARS, wide.c_str(),
                              wide.size(), buffer, 47, nullptr, &substituted);
  Require(n > 0 && !substituted, "tdx_invalid_name");
  return std::string(buffer, n);
}
std::string DecodeName(const std::string& bytes) {
  wchar_t buffer[kId]{};
  int n = MultiByteToWideChar(936, MB_ERR_INVALID_CHARS, bytes.data(),
                              static_cast<int>(bytes.size()), buffer, kId);
  Require(n > 0, "tdx_invalid_name");
  return to_string(std::wstring_view(buffer, n));
}

std::string SafeId(std::string id) {
  Require(
      !id.empty() && id.size() < kStride - kId &&
          id.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstu"
                               "vwxyz0123456789_-") == std::string::npos,
      "tdx_invalid_group_id");
  for (auto& ch : id)
    if (ch >= 'a' && ch <= 'z') ch -= 32;
  Require(id != "CON" && id != "AUX" && id != "NUL" && id != "PRN" &&
              !(id.size() == 4 &&
                (id.substr(0, 3) == "COM" || id.substr(0, 3) == "LPT") &&
                id[3] >= '0' && id[3] <= '9'),
          "tdx_invalid_group_id");
  return id;
}
char Prefix(const std::string& code) {
  auto market = Market(code);
  return market == "SH" ? '1' : market == "SZ" ? '0' : '2';
}

std::vector<std::string> ParseRows(const std::string& raw) {
  std::vector<std::string> order;
  Codes seen;
  size_t pos = raw.compare(0, 2, "\r\n") == 0 ? 2 : 0;
  while (pos < raw.size()) {
    auto row = raw.substr(pos, 7);
    Require(row.size() == 7 && row.front() == Prefix(row.substr(1)) &&
                seen.insert(row.substr(1)).second,
            "tdx_unsupported_member");
    order.push_back(row.substr(1));
    pos += 7;
    if (pos == raw.size()) break;
    Require(raw.compare(pos, 2, "\r\n") == 0, "tdx_invalid_blk");
    pos += 2;
  }
  return order;
}

class FileGroups final : public Provider {
  Path root, index;
  Snapshot cfg;
  std::map<std::string, size_t> offsets;
  std::map<std::string, std::string> snapshots;
  Path Member(const Group& g) const {
    Require(offsets.count(g.id) != 0, "sector_not_found");
    return root / (g.id + ".blk");
  }
  void Guard() const {
    ValidateDirectory(root);
    Require(Load(index) == cfg, "tdx_file_conflict");
  }

 public:
  explicit FileGroups(const Path& path)
      : root(path), index(path / "blocknew.cfg") {}
  bool CanReplace() const override { return true; }
  std::vector<Group> List() override {
    ValidateDirectory(root);
    cfg = Load(index);
    offsets.clear();
    snapshots.clear();
    std::vector<Group> groups;
    if (!cfg) return groups;
    Require(cfg->size() % kStride == 0, "tdx_invalid_cfg");
    Codes ids;
    for (size_t pos = 0; pos < cfg->size(); pos += kStride) {
      auto record = cfg->substr(pos, kStride);
      if (record.find_first_not_of('\0') == std::string::npos) continue;
      auto end = record.find('\0'), idEnd = record.find('\0', kId);
      Require(end < kId && idEnd != std::string::npos, "tdx_invalid_cfg");
      auto name = DecodeName(record.substr(0, end));
      auto id = record.substr(kId, idEnd - kId);
      auto upper = SafeId(id);
      Require(ids.insert(upper).second, "tdx_duplicate_id");
      if (upper == "ZXG" || upper == "TJG") continue;
      offsets.emplace(id, pos);
      groups.push_back({id, name});
    }
    return groups;
  }
  Codes Read(const Group& g) override {
    Guard();
    auto data = Load(Member(g));
    Require(data.has_value(), "tdx_missing_blk");
    auto rows = ParseRows(*data);
    snapshots[g.id] = *data;
    return Codes(rows.begin(), rows.end());
  }
  void Create(const std::string& name) override {
    auto bytes = EncodeName(name);
    Guard();
    Codes used;
    for (auto& entry : offsets) used.insert(SafeId(entry.first));
    for (int n = 1000; n <= 9999; ++n) {
      auto id = "LK" + std::to_string(n);
      auto path = root / (id + ".blk");
      if (used.count(id) || Load(path)) continue;
      auto data = cfg.value_or("");
      bytes.resize(kId, 0);
      bytes += id;
      bytes.resize(kStride, 0);
      Publish(path, std::nullopt, "");
      try {
        Publish(index, cfg, data + bytes);
      } catch (...) {
        if (Load(index) == cfg && Load(path) == std::string())
          DeleteFileW(path.c_str());
        throw;
      }
      return;
    }
    throw Error("tdx_no_free_id");
  }
  void Change(const Group& g, const std::string& action,
              const std::string& name, const Codes& codes) override {
    Guard();
    auto path = Member(g);
    auto pos = offsets.at(g.id);
    if (action == "rename") {
      auto next = *cfg;
      auto bytes = EncodeName(name);
      size_t oldLen = next.find('\0', pos) - pos;
      Require(
          oldLen < 48 &&
              next.substr(pos + oldLen, 48 - oldLen).find_first_not_of('\0') ==
                  std::string::npos,
          "tdx_unknown_metadata");
      bytes.resize(48, 0);
      next.replace(pos, 48, bytes);
      Publish(index, cfg, next);
      return;
    }
    if (action == "delete") {
      Read(g);
      auto next = *cfg;
      next.erase(pos, kStride);
      Load(Backup(path));
      Publish(index, cfg, next);
      try {
        Require(Load(index) == next && Load(path) == snapshots.at(g.id),
                "tdx_file_conflict");
        Require(MoveFileExW(path.c_str(), Backup(path).c_str(),
                            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH),
                "tdx_delete_failed");
      } catch (...) {
        Publish(index, next, *cfg);
        throw;
      }
      return;
    }
    Require(action == "replace", "unsupported_sector_operation");
    auto& raw = snapshots.at(g.id);
    Codes pending = codes;
    std::string next;
    auto append = [&](const std::string& c) {
      next += "\r\n";
      next += Prefix(c);
      next += c;
    };
    for (auto& c : ParseRows(raw))
      if (pending.erase(c)) append(c);
    for (auto& c : pending) append(c);
    if (!next.empty() && !raw.empty() && raw.front() != '\r') {
      next.erase(0, 2);
      if (raw.back() == '\n') next += "\r\n";
    }
    Guard();
    Publish(path, raw, next);
  }
};
}  // namespace

std::unique_ptr<Provider> TdxFileProvider(const std::wstring& directory) {
  return std::make_unique<FileGroups>(Path(directory));
}
}  // namespace sectors
