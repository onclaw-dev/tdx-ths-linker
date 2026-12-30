#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace onclaw_tdx_ths {

struct EndpointConfig {
  std::string name;
  std::vector<std::string> processes;
  std::string moduleName;
  std::string pattern;
  std::vector<std::uint32_t> fallbacks;
  bool directRead = false;
};

struct RuntimeConfig {
  std::uint32_t pollMs = 300;
  std::uint32_t scanRetryMs = 5000;
  std::uint32_t commandTimeoutMs = 1500;
  std::uint32_t payloadGraceMs = 5000;
  std::uint32_t timeoutGraceMs = 30000;
  std::uint32_t burstWindowMs = 300;
  std::uint32_t stateFreshnessMs = 500;
  std::uint32_t discoveryRetryMinMs = 250;
  std::uint32_t discoveryRetryMaxMs = 2000;
  std::uint32_t scanRetryMaxMs = 120000;
  std::uint32_t dedupeCapacity = 256;
  std::function<void(const std::string&, const std::string&)> commandObserver;
  std::function<bool(const std::string&, const std::string&, std::string*)>
      commandExecutor;
  std::function<bool(const std::string&, std::string*, std::uint32_t*)>
      thsAttemptExecutor;
  std::function<void(const std::string&)> pollObserver;
  std::function<void(const std::string&)> readObserver;
  std::function<void(const std::string&, const std::string&)> discoveryObserver;
  std::function<void(const std::string&)> writeSessionObserver;
  std::function<void(const std::string&, std::uintptr_t)>
      remoteAllocationObserver;
  std::function<bool(const std::string&, std::uintptr_t, void*, std::size_t,
                     std::size_t*)>
      memoryReader;
  std::function<std::uint64_t(const std::string&, std::uint64_t)>
      processIdentity;
  std::function<std::chrono::steady_clock::time_point()> steadyNow;
  std::function<std::uint64_t()> tickNow;
  EndpointConfig ths;
  EndpointConfig tdx;
};

struct EndpointState {
  std::string name;
  std::string code;
  std::string health = "idle";
  std::string lastError;
  std::uint64_t updatedAt = 0;
  std::uint64_t lastScanAt = 0;
  std::uint32_t lastOffset = 0;
  bool available = false;
  bool usingFallback = false;
  bool directRead = false;
  std::uint32_t pid = 0;
};

struct RuntimeState {
  bool initialized = false;
  bool supported = true;
  bool active = false;
  std::uint64_t lastActivityAt = 0;
  std::string activityState = "cold";
  std::uint64_t stateGeneration = 0;
  bool stale = true;
  std::uint64_t refreshedAt = 0;
  std::string runtimeHealth = "idle";
  std::string licenseState = "unaccepted";
  std::string message;
  EndpointState ths{"ths"};
  EndpointState tdx{"tdx"};
};

struct InitResult {
  bool ok = false;
  std::string licenseState;
  std::string message;
  std::string runtimeHealth;
};

struct CommandResult {
  bool ok = false;
  bool accepted = false;
  std::string status;
  std::string target;
  std::string code;
  std::string clientId;
  std::string requestId;
  std::string message;
};

RuntimeConfig DefaultRuntimeConfig();

class Linker;
class Runtime {
 public:
  Runtime();
  explicit Runtime(RuntimeConfig config);
  ~Runtime();
  Runtime(const Runtime&) = delete;
  Runtime& operator=(const Runtime&) = delete;

  InitResult Init(bool licenseAccepted);
  RuntimeState State();
  RuntimeState Snapshot();
  std::wstring LinkedTdxHome();
  CommandResult Queue(const std::string& target, const std::string& code,
                      const std::string& clientId = "anonymous",
                      const std::string& requestId = "");
  void Stop();

 private:
  using TimePoint = std::chrono::steady_clock::time_point;
  struct Command {
    std::string target;
    std::string code;
    std::uint64_t identity = 0;
  };
  struct CommandLane {
    std::optional<Command> ready;
    std::optional<Command> trailing;
    TimePoint deadline{};

    bool readDue = false;
    TimePoint lastPoll{};
    std::uint64_t identity = 0;
    std::unique_ptr<Linker> linker;
  };
  void Schedule();
  void StopWorkers();
  void ReadLoop(CommandLane& lane);
  void WriteLoop(CommandLane& lane);
  void Recover();
  void RecomputeHealth();
  TimePoint SteadyNow() const;
  std::uint64_t TickNow() const;
  void PromoteDueLocked(CommandLane* lane, TimePoint now);
  CommandLane& Lane(const std::string& target);
  std::string CommandKey(const std::string& clientId,
                         const std::string& requestId) const;

  std::mutex lifecycle_;
  std::mutex mutex_;
  RuntimeConfig config_;
  RuntimeState state_;
  std::condition_variable condition_;
  CommandLane thsCommands_, tdxCommands_;
  std::deque<std::string> recentRequestOrder_;
  std::unordered_set<std::string> recentRequests_;
  bool running_ = false;
  std::vector<std::thread> workers_;
};
}  // namespace onclaw_tdx_ths
