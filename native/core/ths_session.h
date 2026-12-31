#pragma once
#include "sectors.h"
#include <filesystem>
#include <cstdint>

namespace sectors {
class SectorFile {
  std::filesystem::path directory;
  winrt::handle lock;

 public:
  explicit SectorFile(const std::string& target,
                      std::filesystem::path root = {});
  JsonObject Read() const;
  void Write(JsonObject data);
};
namespace ths {
using Deadline = std::uint64_t;
struct Reply {
  std::string body;
  std::vector<std::string> cookies;
};
enum class Host { Auth, Passport, Groups };
Reply Send(Host host, const std::string& path, const std::string& body,
           const std::string& cookie, Deadline deadline);
JsonObject AuthItem(const std::string&);
bool Expired(JsonObject);
bool Successful(JsonObject);
struct Ticket {
  std::string user, cookie;
  std::int64_t expires = 0;
};
Ticket ParseCookies(const std::vector<std::string>&, const std::string& user);
inline constexpr char GroupQuery[] =
    "group/v1/query?from=sjcg_gphone&types=0%2C1";
using Request =
    std::function<Reply(Host, const std::string&, const std::string&,
                        const std::string&, Deadline)>;
JsonObject Groups(const std::string& path, const std::string& body,
                  const std::string& cookie, Deadline deadline,
                  const Request& send);
Ticket Exchange(const std::string&, const std::string&, Deadline,
                const Request&);
Ticket ImportCookie(const std::string&, Deadline, const Request& = Send);
struct Record {
  bool writable = false, blocked = false;
  std::string method;
  std::string binding, prefix = "LK", account, password;
  Ticket ticket;
  std::int64_t retryAt = 0;
  void Forget();
  ~Record();
};
std::string NewId();
class Store {
  SectorFile file;

 public:
  Record record;
  explicit Store(std::filesystem::path root = {});
  void Save();
  void Clear();
  void Update(const std::string& prefix, bool writable, bool forget);
  void Initialize(JsonObject q, const std::string& prefix, bool writable,
                  bool remember, const Request& send = Send);
  void Install(Ticket value, const std::string& account,
               const std::string& password, const std::string& prefix = "LK",
               bool writable = false, const std::string& method = "cookie");
  void CheckBinding(JsonObject request) const;
  void Renew(Deadline deadline, const Request& send);
};
WebCall ManagedCall(Store&, Request send = Send);
}  // namespace ths
}  // namespace sectors
