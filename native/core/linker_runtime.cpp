#include "linker_runtime.h"

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <sstream>

namespace onclaw_tdx_ths {
namespace {
using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;

std::vector<std::string> Split(const std::string& value, char delimiter) {
  std::vector<std::string> result;
  std::stringstream stream(value);
  std::string part;
  while (std::getline(stream, part, delimiter)) {
    if (!part.empty()) result.push_back(part);
  }
  return result;
}

bool SixDigits(const std::string& code) {
  return code.size() == 6 &&
         std::all_of(code.begin(), code.end(), [](unsigned char ch) {
           return ch >= '0' && ch <= '9';
         });
}

std::string Digits(const char* data, std::size_t size, bool fromEnd,
                   bool allowThsLeadingZero = false) {
  std::vector<std::string> matches;
  for (std::size_t at = 0; at < size;) {
    if (data[at] < '0' || data[at] > '9') {
      ++at;
      continue;
    }
    const auto begin = at;
    while (at < size && data[at] >= '0' && data[at] <= '9') ++at;
    const auto length = at - begin;
    if (length == 6) {
      matches.emplace_back(data + begin, 6);
    } else if (allowThsLeadingZero && length == 7 && data[begin] == '0') {
      matches.emplace_back(data + begin + 1, 6);
    }
  }
  if (matches.empty()) return {};
  return fromEnd ? matches.back() : matches.front();
}

std::uint64_t ProcessCreationTime(HANDLE process) {
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
  ULARGE_INTEGER value{};
  value.LowPart = created.dwLowDateTime;
  value.HighPart = created.dwHighDateTime;
  return value.QuadPart;
}

DWORD FindProcess(const std::vector<std::string>& names) {
  const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return 0;
  PROCESSENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  DWORD pid = 0;
  if (Process32First(snapshot, &entry)) {
    do {
      for (const auto& name : names) {
        if (_stricmp(entry.szExeFile, name.c_str()) == 0) {
          pid = entry.th32ProcessID;
          break;
        }
      }
    } while (pid == 0 && Process32Next(snapshot, &entry));
  }
  CloseHandle(snapshot);
  return pid;
}

std::uintptr_t FindModule(DWORD pid, const std::string& name, DWORD* size) {
  const auto snapshot =
      CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
  if (snapshot == INVALID_HANDLE_VALUE) return 0;
  MODULEENTRY32 entry{};
  entry.dwSize = sizeof(entry);
  std::uintptr_t base = 0;
  if (Module32First(snapshot, &entry)) {
    do {
      if (_stricmp(entry.szModule, name.c_str()) == 0) {
        base = reinterpret_cast<std::uintptr_t>(entry.modBaseAddr);
        *size = entry.modBaseSize;
        break;
      }
    } while (Module32Next(snapshot, &entry));
  }
  CloseHandle(snapshot);
  return base;
}

struct WindowSearch {
  DWORD pid;
  std::vector<HWND> windows;
};

BOOL CALLBACK FindWindowCallback(HWND window, LPARAM value) {
  auto* search = reinterpret_cast<WindowSearch*>(value);
  DWORD pid = 0;
  GetWindowThreadProcessId(window, &pid);
  const auto exStyle = static_cast<LONG_PTR>(GetWindowLongPtrW(window, GWL_EXSTYLE));
  wchar_t className[256]{};
  wchar_t title[512]{};
  if (pid == search->pid && IsWindowVisible(window) &&
      GetWindow(window, GW_OWNER) == nullptr && (exStyle & WS_EX_TOOLWINDOW) == 0 &&
      GetClassNameW(window, className, 256) > 0 &&
      GetWindowTextW(window, title, 512) > 0) {
    search->windows.push_back(window);
  }
  return TRUE;
}
}  // namespace

RuntimeConfig DefaultRuntimeConfig() {
  RuntimeConfig config;
  config.ths = {
      "ths",
      {"hexin.exe"},
      "hexin.exe",
      "FF 35 ?? ?? ?? ?? 56 FF 15 ?? ?? ?? ?? 83 C4 08 85 C0 75 1F",
      {0x01B145F0, 0x01AA2680, 0x018F83C4, 0x0150E228, 0x017160E8},
      false,
  };
  config.tdx = {
      "tdx",
      {"tdxw.exe", "tdx.exe"},
      "Viewthem.dll",
      "B8 ?? ?? ?? ?? 8A 10 3A 11 75 1A 84 D2 74 12 8A 50 01 3A 51 01 "
      "75 0E 83 C0 02 83 C1 02 84 D2 75 E4 33 C0 EB 05 1B C0 83 D8 FF "
      "85 C0 75 44",
      {0x00038260, 0x000365E0, 0x00036560, 0x000366D0},
      false,
  };
  return config;
}

Runtime::Runtime() : Runtime(DefaultRuntimeConfig()) {}
Runtime::Runtime(RuntimeConfig config) : config_(std::move(config)) {}
Runtime::~Runtime() { Stop(); }

InitResult Runtime::Init(bool licenseAccepted) {
  Stop();
  {
    std::lock_guard lock(queueMutex_);
    thsCommands_ = {};
    tdxCommands_ = {};
    recentRequestOrder_.clear();
    recentRequests_.clear();
    commandOrder_.clear();
    commandHistory_.clear();
    pendingConfirmations_.clear();
  }
  ResetSessions();
  const auto initializedAt = SteadyNow();
  thsSession_.nextReadAt = initializedAt;
  tdxSession_.nextReadAt = initializedAt;
  activeUntil_ = initializedAt;
  {
    std::lock_guard lock(mutex_);
    state_ = RuntimeState{};
    state_.licenseState = licenseAccepted ? "accepted" : "unaccepted";
    state_.initialized = licenseAccepted;
    state_.active = false;
    state_.lastActivityAt = 0;
    state_.runtimeHealth = licenseAccepted ? "initializing" : "unavailable";
    state_.activityState = licenseAccepted ? "warm" : "cold";
    state_.stale = true;
    state_.message = licenseAccepted
                         ? "onclaw-tdx-ths runtime initialized"
                         : "accept the noncommercial license before initialization";
    state_.ths.health = licenseAccepted ? "initializing" : "unavailable";
    state_.tdx.health = licenseAccepted ? "initializing" : "unavailable";
  }
  if (licenseAccepted) {
    Start();
  }
  return {licenseAccepted,
          licenseAccepted ? "accepted" : "unaccepted",
          licenseAccepted ? "onclaw-tdx-ths runtime initialized"
                          : "accept the noncommercial license before initialization",
          licenseAccepted ? "initializing" : "unavailable"};
}

RuntimeState Runtime::State() {
  std::uint64_t generation = 0;
  bool needsRefresh = false;
  {
    std::lock_guard lock(mutex_);
    generation = state_.stateGeneration;
    needsRefresh = state_.stale;
  }
  if (needsRefresh) {
    std::unique_lock lock(mutex_);
    stateCondition_.wait_for(
        lock, Ms(config_.stateFreshnessMs == 0 ? 500 : config_.stateFreshnessMs),
        [&] { return state_.stateGeneration > generation || !running_; });
    if (state_.stateGeneration <= generation) state_.stale = true;
  }
  return Snapshot();
}

RuntimeState Runtime::Snapshot() {
  std::lock_guard lock(mutex_);
  return state_;
}

CommandResult Runtime::Queue(const std::string& target,
                             const std::string& code,
                             const std::string& clientId,
                             const std::string& requestId) {
  RuntimeState state;
  {
    std::lock_guard lock(mutex_);
    state = state_;
  }
  if (!state.initialized) {
    return {false, false, "unavailable", target, code, clientId, requestId,
            state.message};
  }
  if (!SixDigits(code)) {
    return {false, false, "invalid_code", target, code, clientId, requestId,
            "stock code must be six digits"};
  }
  if (target != "ths" && target != "tdx") {
    return {false, false, "unsupported_target", target, code, clientId,
            requestId,
            "unsupported target"};
  }
  const auto effectiveRequest =
      requestId.empty() ? std::string{} : CommandKey(clientId, requestId);
  std::string status;
  {
    std::lock_guard lock(queueMutex_);
    if (!effectiveRequest.empty() &&
        recentRequests_.find(effectiveRequest) != recentRequests_.end()) {
      return {true, true, "duplicate", target, code, clientId, requestId,
              "duplicate command ignored"};
    }
    if (!effectiveRequest.empty()) {
      recentRequests_.insert(effectiveRequest);
      recentRequestOrder_.push_back(effectiveRequest);
    }
    const auto capacity =
        config_.dedupeCapacity == 0 ? 256 : config_.dedupeCapacity;
    while (recentRequestOrder_.size() > capacity) {
      recentRequests_.erase(recentRequestOrder_.front());
      recentRequestOrder_.pop_front();
    }

    const auto now = SteadyNow();
    auto& lane = Lane(target);
    PromoteDueLocked(&lane, now);
    const auto commandGeneration = ++lane.generation;
    Command command{target, code, clientId, requestId, commandGeneration};
    CommandStatus commandStatus{target, code, clientId, requestId, "queued"};
    commandStatus.queuedAt = TickNow();
    StoreCommandStatus(commandStatus);
    if (!lane.windowActive) {
      lane.trailing = command;
      lane.executionState = "pending";
      lane.deadline =
          now + Ms(config_.burstWindowMs == 0 ? 300 : config_.burstWindowMs);
      lane.windowActive = true;
      status = "accepted";
    } else {
      if (lane.trailing) {
        const auto oldKey = CommandKey(lane.trailing->clientId,
                                       lane.trailing->requestId);
        auto old = commandHistory_.find(oldKey);
        if (old != commandHistory_.end()) {
          old->second.state = "superseded";
          old->second.completedAt = TickNow();
          old->second.message = "command superseded by a newer coalesced value";
          StoreCommandStatus(old->second);
        }
      }
      lane.trailing = command;
      lane.executionState = "pending";
      status = "coalesced";
    }
  }
  condition_.notify_all();
  return {true, true, status, target, code, clientId, requestId,
          status == "accepted" ? "command queued" : "latest command retained"};
}

void Runtime::ActivateLink(TimePoint now) {
  activeUntil_ =
      now + Ms(config_.hotLeaseMs == 0 ? 600000 : config_.hotLeaseMs);
  thsSession_.nextReadAt = (std::min)(thsSession_.nextReadAt, now);
  tdxSession_.nextReadAt = (std::min)(tdxSession_.nextReadAt, now);
  {
    std::lock_guard lock(mutex_);
    state_.lastActivityAt = TickNow();
  }
  condition_.notify_all();
}

Runtime::CommandLane& Runtime::Lane(const std::string& target) {
  return target == "ths" ? thsCommands_ : tdxCommands_;
}

void Runtime::PromoteDueLocked(CommandLane* lane, TimePoint now) {
  if (!lane->windowActive || now < lane->deadline) return;
  if (lane->ready) return;
  if (lane->trailing) {
    lane->ready = std::move(lane->trailing);
    lane->trailing.reset();
    lane->executionState = "pending";
  }
  lane->windowActive = false;
  if (!lane->ready && lane->executingGeneration == 0) {
    lane->executionState = "empty";
  }
}

void Runtime::Start() {
  bool expected = false;
  if (running_.compare_exchange_strong(expected, true)) {
    worker_ = std::thread([this] { Loop(); });
  }
}

Runtime::TimePoint Runtime::SteadyNow() const {
  return config_.steadyNow ? config_.steadyNow() : Clock::now();
}

std::uint64_t Runtime::TickNow() const {
  return config_.tickNow ? config_.tickNow() : GetTickCount64();
}

std::uint64_t Runtime::ProcessIdentity(const std::string& target,
                                       void* rawProcess) const {
  const auto actual = ProcessCreationTime(static_cast<HANDLE>(rawProcess));
  return config_.processIdentity ? config_.processIdentity(target, actual)
                                 : actual;
}

void Runtime::Stop() {
  bool expected = true;
  if (running_.compare_exchange_strong(expected, false)) {
    condition_.notify_all();
    stateCondition_.notify_all();
    if (worker_.joinable()) worker_.join();
  }
  ResetSessions();
}

void Runtime::Loop() {
  while (running_) {
    RuntimeConfig config;
    {
      std::lock_guard lock(mutex_);
      config = config_;
    }
    const auto now = SteadyNow();
    ProcessCommands(config);
    CleanupDeferredAllocations(now);
    bool refreshed = false;
    if (now >= thsSession_.nextReadAt) {
      Poll(config, config.ths);
      refreshed = true;
    }
    if (now >= tdxSession_.nextReadAt) {
      Poll(config, config.tdx);
      refreshed = true;
    }
    CompleteConfirmations(SteadyNow(), config);
    RecomputeHealth();
    UpdateActivity(SteadyNow());
    if (refreshed) {
      std::lock_guard lock(mutex_);
      state_.stale = false;
      state_.refreshedAt = TickNow();
      ++state_.stateGeneration;
      stateCondition_.notify_all();
    }

    auto deadline = SteadyNow() +
                    Ms(config.idlePollMs == 0 ? 10000 : config.idlePollMs);
    deadline = (std::min)(deadline, thsSession_.nextReadAt);
    deadline = (std::min)(deadline, tdxSession_.nextReadAt);
    for (const auto& allocation : deferredAllocations_)
      deadline = (std::min)(deadline, allocation.releaseAt);
    std::unique_lock lock(queueMutex_);
    const auto waitNow = SteadyNow();
    PromoteDueLocked(&thsCommands_, waitNow);
    PromoteDueLocked(&tdxCommands_, waitNow);
    for (const auto* lane : {&thsCommands_, &tdxCommands_}) {
      if (lane->ready) deadline = waitNow;
      if (lane->windowActive) deadline = (std::min)(deadline, lane->deadline);
    }
    if (!pendingConfirmations_.empty())
      deadline = (std::min)(deadline, waitNow + Ms(config.pollMs == 0
                                                       ? 300
                                                       : config.pollMs));
    condition_.wait_until(lock, deadline);
  }
}

void Runtime::ProcessCommands(const RuntimeConfig& config) {
  std::deque<Command> pending;
  {
    std::lock_guard lock(queueMutex_);
    const auto now = SteadyNow();
    PromoteDueLocked(&thsCommands_, now);
    PromoteDueLocked(&tdxCommands_, now);
    if (thsCommands_.ready) {
      pending.push_back(std::move(*thsCommands_.ready));
      thsCommands_.ready.reset();
      thsCommands_.executingGeneration = pending.back().generation;
      thsCommands_.executionState = "executing";
    }
    if (tdxCommands_.ready) {
      pending.push_back(std::move(*tdxCommands_.ready));
      tdxCommands_.ready.reset();
      tdxCommands_.executingGeneration = pending.back().generation;
      tdxCommands_.executionState = "executing";
    }
  }
  for (const auto& command : pending) {
    ActivateLink(SteadyNow());
    CommandStatus status{command.target, command.code, command.clientId,
                         command.requestId, "dispatching"};
    status.queuedAt = TickNow();
    {
      std::lock_guard lock(queueMutex_);
      const auto found = commandHistory_.find(CommandKey(command.clientId, command.requestId));
      if (found != commandHistory_.end()) status.queuedAt = found->second.queuedAt;
    }
    std::string error;
    std::uint32_t win32Error = 0;
    bool dispatched = true;
    if (config.commandExecutor) {
      dispatched = config.commandExecutor(command.target, command.code, &error);
    } else if (config.commandObserver) {
      config.commandObserver(command.target, command.code);
    } else if (command.target == "ths") {
      dispatched = ExecuteThs(config.commandTimeoutMs, command.code, &error,
                              &win32Error);
    } else {
      dispatched = ExecuteTdx(command.code, &error, &win32Error);
    }
    status.dispatchedAt = TickNow();
    if (dispatched) {
      status.state = "dispatched";
      status.message = "command dispatched; awaiting readback";
      std::lock_guard lock(queueMutex_);
      StoreCommandStatus(status);
      pendingConfirmations_.push_back(status);
    } else {
      status.state = "failed";
      status.errorStage = "dispatch";
      status.message = error;
      status.win32Error = win32Error;
      status.completedAt = TickNow();
      std::lock_guard lock(queueMutex_);
      StoreCommandStatus(status);
    }
    {
      std::lock_guard lock(queueMutex_);
      auto& lane = Lane(command.target);
      if (lane.executingGeneration == command.generation)
        lane.executingGeneration = 0;
      lane.executionState =
          lane.generation == command.generation && !lane.ready && !lane.trailing
              ? "empty"
              : "pending";
    }
  }
}

Runtime::EndpointSession& Runtime::Session(const std::string& target) {
  return target == "ths" ? thsSession_ : tdxSession_;
}

void Runtime::ResetSession(EndpointSession* session, bool preserveSchedule,
                           bool preserveResolveBackoff) {
  const auto nextReadAt = session->nextReadAt;
  const auto resolveDelayMs = session->resolveDelayMs;
  CloseSessionHandle(session);
  *session = {};
  if (preserveSchedule) {
    session->nextReadAt = nextReadAt;
  }
  if (preserveResolveBackoff) {
    session->resolveDelayMs = resolveDelayMs;
  }
}

void Runtime::CloseSessionHandle(EndpointSession* session) {
  if (session->process) CloseHandle(static_cast<HANDLE>(session->process));
  session->process = nullptr;
}

bool Runtime::RefreshReadHandle(EndpointSession* session,
                                const EndpointConfig& endpoint) {
  if (!session->pid || !session->creationTime) return false;
  const auto current = static_cast<HANDLE>(session->process);
  if (current && WaitForSingleObject(current, 0) == WAIT_TIMEOUT) {
    const auto identity = ProcessIdentity(endpoint.name, current);
    if (identity != 0 && identity != session->creationTime) return false;
  }
  const auto refreshed = OpenProcess(
      PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE,
      session->pid);
  if (!refreshed ||
      ProcessIdentity(endpoint.name, refreshed) != session->creationTime) {
    if (refreshed) CloseHandle(refreshed);
    return false;
  }
  CloseSessionHandle(session);
  session->process = refreshed;
  return true;
}

void Runtime::ResetWriteSession() {
  if (thsWriteSession_.process) {
    CloseHandle(static_cast<HANDLE>(thsWriteSession_.process));
    if (config_.writeSessionObserver)
      config_.writeSessionObserver("close");
  }
  thsWriteSession_ = {};
}

void Runtime::ResetScan(EndpointSession* session) {
  session->scanInProgress = false;
  session->scanPattern.clear();
  session->scanSections.clear();
  session->scanSectionIndex = 0;
  session->scanOffset = 0;
  session->scanMemoryReadable = false;
}

void Runtime::ResetSessions() {
  ResetSession(&thsSession_, false);
  ResetSession(&tdxSession_, false);
  ResetWriteSession();
  activeUntil_ = {};
  while (!deferredAllocations_.empty()) {
    const auto allocation = deferredAllocations_.front();
    deferredAllocations_.pop_front();
    if (allocation.process && allocation.address) {
      VirtualFreeEx(static_cast<HANDLE>(allocation.process), allocation.address,
                    0, MEM_RELEASE);
      if (config_.remoteAllocationObserver)
        config_.remoteAllocationObserver(
            "release",
            reinterpret_cast<std::uintptr_t>(allocation.address));
    }
    if (allocation.process) CloseHandle(static_cast<HANDLE>(allocation.process));
  }
}

void Runtime::Poll(const RuntimeConfig& runtime,
                   const EndpointConfig& endpointConfig) {
  auto& session = Session(endpointConfig.name);
  const auto steadyNow = SteadyNow();
  const auto scanRetry = runtime.scanRetryMs == 0 ? 4000 : runtime.scanRetryMs;
  if (runtime.pollObserver) runtime.pollObserver(endpointConfig.name);
  const auto scheduleNext = [&] {
    const auto now = SteadyNow();
    if (session.scanInProgress) {
      session.nextReadAt = now + Ms(1);
      return;
    }
    const auto interval = now < activeUntil_
                              ? (runtime.pollMs == 0 ? 300u : runtime.pollMs)
                              : (runtime.idlePollMs == 0 ? 10000u
                                                         : runtime.idlePollMs);
    session.nextReadAt = now + Ms(interval);
    if (session.nextDiscoveryAt != TimePoint{})
      session.nextReadAt = (std::min)(session.nextReadAt,
                                     session.nextDiscoveryAt);
    if (session.nextResolveAt != TimePoint{})
      session.nextReadAt = (std::min)(session.nextReadAt,
                                     session.nextResolveAt);
  };

  if (session.process &&
      WaitForSingleObject(static_cast<HANDLE>(session.process), 0) !=
          WAIT_TIMEOUT) {
    ResetSession(&session);
    if (endpointConfig.name == "ths") ResetWriteSession();
    SetUnavailable(endpointConfig.name, "target process exited");
  }

  if (!session.process) {
    if (steadyNow < session.nextDiscoveryAt) {
      scheduleNext();
      return;
    }
    auto pid = session.pid;
    HANDLE process = nullptr;
    if (pid) {
      process = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION |
                                SYNCHRONIZE,
                            FALSE, pid);
      if (!process ||
          (session.creationTime != 0 &&
           ProcessIdentity(endpointConfig.name, process) !=
               session.creationTime)) {
        if (process) CloseHandle(process);
        process = nullptr;
        pid = 0;
        ResetSession(&session);
      }
    }
    if (!pid) {
      if (runtime.discoveryObserver)
        runtime.discoveryObserver(endpointConfig.name, "process");
      pid = FindProcess(endpointConfig.processes);
    }
    if (!pid) {
      session.discoveryDelayMs = session.discoveryDelayMs == 0
          ? (runtime.discoveryRetryMinMs == 0 ? 250 : runtime.discoveryRetryMinMs)
          : (std::min)(session.discoveryDelayMs * 2,
                       runtime.discoveryRetryMaxMs == 0 ? 2000u
                                                        : runtime.discoveryRetryMaxMs);
      session.nextDiscoveryAt = steadyNow + Ms(session.discoveryDelayMs);
      SetUnavailable(endpointConfig.name, "target process not found");
      scheduleNext();
      return;
    }
    DWORD size = 0;
    if (runtime.discoveryObserver)
      runtime.discoveryObserver(endpointConfig.name, "module");
    const auto base = FindModule(pid, endpointConfig.moduleName, &size);
    if (!base || !size) {
      session.nextDiscoveryAt = steadyNow + Ms(runtime.discoveryRetryMinMs == 0
                                                   ? 250
                                                   : runtime.discoveryRetryMinMs);
      SetUnavailable(endpointConfig.name, "target module not found");
      if (process) CloseHandle(process);
      scheduleNext();
      return;
    }
    if (!process)
      process = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION |
                                SYNCHRONIZE,
                            FALSE, pid);
    if (!process) {
      session.nextDiscoveryAt = steadyNow + Ms(runtime.discoveryRetryMinMs == 0
                                                   ? 250
                                                   : runtime.discoveryRetryMinMs);
      SetUnavailable(endpointConfig.name, "failed to open target process");
      scheduleNext();
      return;
    }
    const bool reused = session.pid == pid && session.creationTime != 0 &&
                         session.creationTime ==
                             ProcessIdentity(endpointConfig.name, process);
    session.process = process;
    session.pid = pid;
    session.base = base;
    session.size = size;
    session.creationTime = ProcessIdentity(endpointConfig.name, process);
    session.discoveryDelayMs = 0;
    session.nextDiscoveryAt = {};
    session.nextResolveAt = {};

    auto fresh = CopyEndpoint(endpointConfig.name);
    fresh.pid = pid;
    if (!reused) {
      fresh.lastOffset = 0;
      fresh.lastScanAt = 0;
      ResetScan(&session);
    }
    fresh.available = false;
    fresh.usingFallback = false;
    fresh.directRead = endpointConfig.directRead;
    fresh.health = "initializing";
    fresh.lastError.clear();
    StoreEndpoint(fresh);
  }

  auto endpoint = CopyEndpoint(endpointConfig.name);
  const auto now = TickNow();
  if (endpoint.lastOffset && session.signatureAddress != 0 &&
      steadyNow >= session.nextSignatureAt) {
    const auto readSignature = [&] {
      std::vector<std::uint8_t> bytes(session.signatureBytes.size());
      std::size_t signatureRead = 0;
      const bool read = ReadMemory(endpointConfig.name, session.process,
                                   session.signatureAddress, bytes.data(),
                                   bytes.size(), &signatureRead) &&
                        signatureRead == bytes.size();
      return std::make_pair(read, std::move(bytes));
    };
    auto signature = readSignature();
    if (!signature.first) signature = readSignature();
    if (!signature.first) {
      if (RefreshReadHandle(&session, endpointConfig)) {
        signature = readSignature();
        if (!signature.first) signature = readSignature();
      }
    }
    bool valid = signature.first;
    const auto& current = signature.second;
    for (std::size_t i = 0; valid && i < current.size(); ++i) {
      if (session.signatureMask[i] && current[i] != session.signatureBytes[i])
        valid = false;
    }
    session.nextSignatureAt = steadyNow + Ms(30000);
    if (!valid) {
      session.signatureAddress = 0;
      session.signatureBytes.clear();
      session.signatureMask.clear();
    }
  }
  bool attemptedResolve = false;
  if (!endpoint.lastOffset && steadyNow >= session.nextResolveAt) {
    attemptedResolve = ResolveOffset(session.process, session.pid, session.base,
                                     session.size, runtime, endpointConfig,
                                     &endpoint);
    if (!attemptedResolve) {
      endpoint.health = "initializing";
      endpoint.available = false;
      endpoint.lastError = "target address resolution in progress";
      StoreEndpoint(endpoint);
      scheduleNext();
      return;
    }
    if (!endpoint.lastOffset &&
        endpoint.lastError == "target module memory unreadable") {
      ResetSession(&session);
      if (endpointConfig.name == "ths") ResetWriteSession();
      session.nextDiscoveryAt =
          SteadyNow() + Ms(runtime.discoveryRetryMinMs == 0
                               ? 250
                               : runtime.discoveryRetryMinMs);
      SetUnavailable(endpointConfig.name,
                     "target module memory unreadable; session reset");
      scheduleNext();
      return;
    }
    if (!endpoint.lastOffset &&
        endpoint.lastError == "dynamic scan and fallback validation failed") {
      const auto nextDelay = session.resolveDelayMs == 0
                                 ? scanRetry
                                 : (std::min)(session.resolveDelayMs * 2,
                                              runtime.scanRetryMaxMs == 0
                                                  ? 60000u
                                                  : runtime.scanRetryMaxMs);
      ResetSession(&session, true, true);
      session.resolveDelayMs = nextDelay;
      session.nextDiscoveryAt = SteadyNow() + Ms(nextDelay);
      endpoint.available = false;
      endpoint.health = "unavailable";
      endpoint.lastError = "address resolution failed; session reset";
      endpoint.pid = 0;
      StoreEndpoint(endpoint);
      scheduleNext();
      return;
    }
  }
  std::string code;
  if (endpoint.lastOffset) {
    code = ReadCode(session.process, session.base, endpointConfig, endpoint);
    if (code.empty())
      code = ReadCode(session.process, session.base, endpointConfig, endpoint);
  }
  endpoint.pid = session.pid;
  endpoint.available = !code.empty();
  if (!code.empty()) {
    const auto previous = CopyEndpoint(endpointConfig.name);
    const bool changed = !previous.available || previous.code != code;
    endpoint.code = code;
    endpoint.health = endpoint.usingFallback ? "degraded" : "ready";
    endpoint.lastError.clear();
    endpoint.updatedAt = now;
    session.nextResolveAt = {};
    session.resolveDelayMs = 0;
    if (changed) ActivateLink(steadyNow);
  } else {
    const bool cachedReadFailed = endpoint.lastOffset != 0;
    if (cachedReadFailed) {
      if (!RefreshReadHandle(&session, endpointConfig)) {
        ResetSession(&session);
        if (endpointConfig.name == "ths") ResetWriteSession();
        SetUnavailable(endpointConfig.name, "target process identity changed");
        scheduleNext();
        return;
      }
      endpoint.lastOffset = 0;
      endpoint.usingFallback = false;
      session.signatureAddress = 0;
      session.signatureBytes.clear();
      session.signatureMask.clear();
      ResetScan(&session);
      session.nextResolveAt = steadyNow;
    }
    endpoint.health = "unavailable";
    if (endpoint.lastError.empty())
      endpoint.lastError = "failed to read current stock code";
    if (attemptedResolve) {
      session.resolveDelayMs = session.resolveDelayMs == 0
          ? scanRetry
          : (std::min)(session.resolveDelayMs * 2,
                       runtime.scanRetryMaxMs == 0 ? 60000u
                                                   : runtime.scanRetryMaxMs);
      session.nextResolveAt = steadyNow + Ms(session.resolveDelayMs);
    }
  }
  StoreEndpoint(endpoint);
  scheduleNext();
}

bool Runtime::ResolveOffset(void* rawProcess, std::uint32_t pid,
                            std::uintptr_t base, std::uint32_t size,
                            const RuntimeConfig& runtime,
                            const EndpointConfig& config,
                            EndpointState* endpoint) {
  auto& session = Session(config.name);
  endpoint->pid = pid;
  endpoint->directRead = config.directRead;
  if (!session.scanInProgress) {
    ResetScan(&session);
    session.scanInProgress = true;
    endpoint->lastScanAt = TickNow();
    for (const auto& token : Split(config.pattern, ' ')) {
      if (token == "?" || token == "??") {
        session.scanPattern.push_back(-1);
      } else {
        char* end = nullptr;
        const auto value = std::strtoul(token.c_str(), &end, 16);
        if (!end || *end) {
          session.scanPattern.clear();
          break;
        }
        session.scanPattern.push_back(static_cast<int>(value));
      }
    }
    std::vector<std::uint8_t> headers(16384);
    std::size_t headerRead = 0;
    if (!session.scanPattern.empty() &&
        ReadMemory(config.name, rawProcess, base, headers.data(),
                   headers.size(), &headerRead)) {
      session.scanMemoryReadable = true;
      headers.resize(headerRead);
      if (headers.size() >= sizeof(IMAGE_DOS_HEADER)) {
        const auto* dos =
            reinterpret_cast<const IMAGE_DOS_HEADER*>(headers.data());
        const auto ntAt = static_cast<std::size_t>(dos->e_lfanew);
        if (dos->e_magic == IMAGE_DOS_SIGNATURE &&
            ntAt + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) <= headers.size()) {
          const auto signature =
              *reinterpret_cast<const DWORD*>(headers.data() + ntAt);
          const auto* file = reinterpret_cast<const IMAGE_FILE_HEADER*>(
              headers.data() + ntAt + sizeof(DWORD));
          const auto sectionAt = ntAt + sizeof(DWORD) +
                                 sizeof(IMAGE_FILE_HEADER) +
                                 file->SizeOfOptionalHeader;
          if (signature == IMAGE_NT_SIGNATURE &&
              sectionAt + file->NumberOfSections *
                              sizeof(IMAGE_SECTION_HEADER) <=
                  headers.size()) {
            const auto* sections =
                reinterpret_cast<const IMAGE_SECTION_HEADER*>(headers.data() +
                                                               sectionAt);
            for (WORD i = 0; i < file->NumberOfSections; ++i) {
              if ((sections[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
                continue;
              const auto rva = sections[i].VirtualAddress;
              const auto available =
                  static_cast<std::uint32_t>(size > rva ? size - rva : 0u);
              session.scanSections.push_back(
                  {rva, (std::min)(static_cast<std::uint32_t>(
                                       sections[i].Misc.VirtualSize),
                                   available)});
            }
          }
        }
      }
    }
  }
  const auto& pattern = session.scanPattern;
  const auto budgetDeadline =
      Clock::now() + Ms(runtime.scanWorkBudgetMs == 0
                            ? 25
                            : runtime.scanWorkBudgetMs);
  const auto scanBlock = [&](std::uintptr_t blockBase,
                             const std::vector<std::uint8_t>& data) {
    for (std::size_t at = 0; !pattern.empty() &&
                             at + pattern.size() <= data.size(); ++at) {
      bool match = true;
      for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] >= 0 && data[at + i] != pattern[i]) {
          match = false;
          break;
        }
      }
      if (!match) continue;
      const auto immediate = at + (config.name == "ths" ? 2 : 1);
      if (immediate + 4 <= data.size()) {
        std::uint32_t address = 0;
        std::memcpy(&address, data.data() + immediate, 4);
        if (address < static_cast<std::uint32_t>(base) ||
            address - static_cast<std::uint32_t>(base) >= size)
          continue;
        EndpointState candidate = *endpoint;
        candidate.lastOffset = address - static_cast<std::uint32_t>(base);
        candidate.directRead = config.name == "tdx";
        candidate.usingFallback = false;
        if (!ReadCode(rawProcess, base, config, candidate).empty()) {
          *endpoint = candidate;
          endpoint->lastError.clear();
          session.signatureAddress = blockBase + at;
          session.signatureBytes.assign(data.begin() + at,
                                        data.begin() + at + pattern.size());
          session.signatureMask.clear();
          for (const auto value : pattern)
            session.signatureMask.push_back(value >= 0);
          session.nextSignatureAt = SteadyNow() + Ms(30000);
          return true;
        }
      }
    }
    return false;
  };

  constexpr std::size_t kChunk = 1024 * 1024;
  while (session.scanSectionIndex < session.scanSections.size() &&
         Clock::now() < budgetDeadline) {
    const auto& section = session.scanSections[session.scanSectionIndex];
    if (session.scanOffset >= section.size) {
      ++session.scanSectionIndex;
      session.scanOffset = 0;
      continue;
    }
    const auto wanted = (std::min)(
        kChunk + pattern.size(), section.size - session.scanOffset);
    std::vector<std::uint8_t> data(wanted);
    std::size_t read = 0;
    if (ReadMemory(config.name, rawProcess,
                   base + section.rva + session.scanOffset, data.data(),
                   data.size(), &read)) {
      session.scanMemoryReadable = true;
      data.resize(read);
      if (scanBlock(base + section.rva + session.scanOffset, data)) {
        ResetScan(&session);
        return true;
      }
    }
    session.scanOffset +=
        (std::min)(kChunk, static_cast<std::size_t>(section.size) -
                               session.scanOffset);
  }
  if (session.scanSectionIndex < session.scanSections.size()) return false;
  for (const auto fallback : config.fallbacks) {
    EndpointState candidate = *endpoint;
    candidate.lastOffset = fallback;
    candidate.directRead = config.directRead;
    candidate.usingFallback = true;
    if (!ReadCode(rawProcess, base, config, candidate).empty()) {
      *endpoint = candidate;
      endpoint->lastError = "dynamic scan failed, using validated fallback offset";
      session.signatureAddress = 0;
      session.signatureBytes.clear();
      session.signatureMask.clear();
      ResetScan(&session);
      return true;
    }
  }
  endpoint->lastOffset = 0;
  const bool memoryReadable = session.scanMemoryReadable;
  endpoint->lastError = memoryReadable
                            ? "dynamic scan and fallback validation failed"
                            : "target module memory unreadable";
  session.signatureAddress = 0;
  session.signatureBytes.clear();
  session.signatureMask.clear();
  ResetScan(&session);
  return true;
}

std::string Runtime::ReadCode(void* rawProcess, std::uintptr_t base,
                              const EndpointConfig& config,
                              const EndpointState& endpoint) {
  if (config_.readObserver) config_.readObserver(config.name);
  char buffer[16]{};
  std::size_t read = 0;
  if (endpoint.directRead) {
    return ReadMemory(config.name, rawProcess, base + endpoint.lastOffset,
                      buffer, sizeof(buffer), &read)
               ? Digits(buffer, read, true)
               : "";
  }
  std::uint32_t pointer = 0;
  if (!ReadMemory(config.name, rawProcess, base + endpoint.lastOffset,
                  &pointer, sizeof(pointer), &read) ||
      !pointer) {
    return "";
  }
  if (!ReadMemory(config.name, rawProcess,
                  static_cast<std::uintptr_t>(pointer), buffer,
                  sizeof(buffer), &read)) {
    return "";
  }
  return Digits(buffer, read, config.name == "tdx", config.name == "ths");
}

bool Runtime::ReadMemory(const std::string& target, void* rawProcess,
                         std::uintptr_t address, void* buffer,
                         std::size_t size, std::size_t* read) {
  bool ok = false;
  if (config_.memoryReader) {
    ok = config_.memoryReader(target, address, buffer, size, read);
  } else {
    SIZE_T actual = 0;
    ok = ReadProcessMemory(static_cast<HANDLE>(rawProcess),
                           reinterpret_cast<const void*>(address), buffer,
                           size, &actual) != FALSE;
    *read = static_cast<std::size_t>(actual);
  }
  auto& session = Session(target);
  if (ok && session.scanInProgress) session.scanMemoryReadable = true;
  return ok;
}

void* Runtime::FindMainWindow(std::uint32_t pid) {
  WindowSearch search{pid, {}};
  EnumWindows(FindWindowCallback, reinterpret_cast<LPARAM>(&search));
  return search.windows.size() == 1 ? search.windows.front() : nullptr;
}

bool Runtime::ExecuteThs(std::uint32_t timeoutMs, const std::string& code,
                         std::string* error, std::uint32_t* win32Error) {
  std::string lastError;
  std::uint32_t lastWin32Error = 0;
  for (int attempt = 0; attempt < 2; ++attempt) {
    const bool completed = config_.thsAttemptExecutor
                               ? config_.thsAttemptExecutor(
                                     code, &lastError, &lastWin32Error)
                               : ExecuteThsAttempt(timeoutMs, code, &lastError,
                                                   &lastWin32Error);
    if (completed)
      return true;
    ResetWriteSession();
  }
  *error = lastError;
  *win32Error = lastWin32Error;
  return false;
}

bool Runtime::AcquireThsWriteSession(std::string* error,
                                     std::uint32_t* win32Error) {
  if (thsWriteSession_.process) {
    const auto process = static_cast<HANDLE>(thsWriteSession_.process);
    if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT &&
        ProcessIdentity("ths", process) == thsWriteSession_.creationTime) {
      const auto window = FindMainWindow(thsWriteSession_.pid);
      if (window) {
        thsWriteSession_.window = window;
        if (config_.writeSessionObserver)
          config_.writeSessionObserver("reuse");
        return true;
      }
    }
    ResetWriteSession();
  }
  const auto pid = FindProcess(config_.ths.processes);
  if (!pid) {
    *error = "ths process not found for command dispatch";
    return false;
  }
  const auto process = OpenProcess(
      PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
          PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
      FALSE, pid);
  if (!process) {
    *win32Error = GetLastError();
    *error = "failed to open ths process for command dispatch";
    return false;
  }
  const auto creationTime = ProcessIdentity("ths", process);
  const auto window = FindMainWindow(pid);
  if (!creationTime || !window) {
    CloseHandle(process);
    *error = !creationTime
                 ? "failed to identify ths process for command dispatch"
                 : "ths compatible top-level window is missing or ambiguous";
    return false;
  }
  thsWriteSession_.process = process;
  thsWriteSession_.window = window;
  thsWriteSession_.pid = pid;
  thsWriteSession_.creationTime = creationTime;
  if (config_.writeSessionObserver)
    config_.writeSessionObserver("open");
  return true;
}

bool Runtime::ExecuteThsAttempt(std::uint32_t timeoutMs,
                                const std::string& code,
                                std::string* error,
                                std::uint32_t* win32Error) {
  if (deferredAllocations_.size() >= 32) {
    *error = "ths deferred command cleanup queue is full";
    return false;
  }
  if (!AcquireThsWriteSession(error, win32Error)) return false;
  const auto process = static_cast<HANDLE>(thsWriteSession_.process);
  const auto window = static_cast<HWND>(thsWriteSession_.window);
  const unsigned char prefix =
      code[0] == '6' ? 0x11
                     : ((code[0] == '8' || code[0] == '4' || code[0] == '9')
                            ? 0x97
                            : 0x21);
  std::vector<unsigned char> payload{prefix};
  payload.insert(payload.end(), code.begin(), code.end());
  payload.push_back(0);
  const auto remote = VirtualAllocEx(process, nullptr, payload.size(),
                                     MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (remote && config_.remoteAllocationObserver)
    config_.remoteAllocationObserver(
        "allocate", reinterpret_cast<std::uintptr_t>(remote));
  SIZE_T written = 0;
  if (!remote ||
      !WriteProcessMemory(process, remote, payload.data(), payload.size(),
                          &written)) {
    *win32Error = GetLastError();
    *error = "failed to allocate or write ths command";
    if (remote) {
      VirtualFreeEx(process, remote, 0, MEM_RELEASE);
      if (config_.remoteAllocationObserver)
        config_.remoteAllocationObserver(
            "release", reinterpret_cast<std::uintptr_t>(remote));
    }
    return false;
  }
  DWORD windowPid = 0;
  GetWindowThreadProcessId(window, &windowPid);
  if (!IsWindow(window) || windowPid != thsWriteSession_.pid) {
    *error = "ths compatible top-level window changed before dispatch";
    VirtualFreeEx(process, remote, 0, MEM_RELEASE);
    if (config_.remoteAllocationObserver)
      config_.remoteAllocationObserver(
          "release", reinterpret_cast<std::uintptr_t>(remote));
    return false;
  }
  DWORD_PTR ignored = 0;
  if (!SendMessageTimeoutA(window, 1168, 0, reinterpret_cast<LPARAM>(remote),
                           SMTO_ABORTIFHUNG, timeoutMs, &ignored)) {
    *win32Error = GetLastError();
    *error = "ths command message timed out; cleanup deferred";
    deferredAllocations_.push_back(
        {process, remote, SteadyNow() + Ms(30000)});
    if (config_.writeSessionObserver)
      config_.writeSessionObserver("deferred");
    thsWriteSession_ = {};
    return false;
  }
  HANDLE cleanupProcess = nullptr;
  if (DuplicateHandle(GetCurrentProcess(), process, GetCurrentProcess(),
                      &cleanupProcess, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
    deferredAllocations_.push_back(
        {cleanupProcess, remote, SteadyNow() + Ms(5000)});
  } else {
    deferredAllocations_.push_back(
        {process, remote, SteadyNow() + Ms(5000)});
    thsWriteSession_ = {};
  }
  if (config_.writeSessionObserver)
    config_.writeSessionObserver("delayed");
  return true;
}

bool Runtime::ExecuteTdx(const std::string& code, std::string* error,
                         std::uint32_t* win32Error) {
  const std::string value =
      (code[0] == '6' ? "7" : ((code[0] == '0' || code[0] == '3') ? "6" : "4")) +
      code;
  const auto message = RegisterWindowMessageA("stock");
  try {
    if (!message ||
        !PostMessageA(HWND_BROADCAST, message,
                      static_cast<WPARAM>(std::stoul(value)), 0)) {
      *win32Error = GetLastError();
      *error = "failed to dispatch tdx command";
      return false;
    }
  } catch (...) {
    *error = "invalid tdx command code";
    return false;
  }
  return true;
}

EndpointState Runtime::CopyEndpoint(const std::string& name) {
  std::lock_guard lock(mutex_);
  return name == "ths" ? state_.ths : state_.tdx;
}

void Runtime::StoreEndpoint(const EndpointState& endpoint) {
  std::lock_guard lock(mutex_);
  (endpoint.name == "ths" ? state_.ths : state_.tdx) = endpoint;
}

void Runtime::SetUnavailable(const std::string& name,
                             const std::string& error) {
  auto value = CopyEndpoint(name);
  value.available = false;
  value.health = "unavailable";
  value.lastError = error;
  value.pid = 0;
  StoreEndpoint(value);
}

void Runtime::RecomputeHealth() {
  std::lock_guard lock(mutex_);
  const bool thsReady = state_.ths.health == "ready";
  const bool tdxReady = state_.tdx.health == "ready";
  const bool degraded = state_.ths.health == "degraded" ||
                        state_.tdx.health == "degraded" ||
                        state_.ths.available || state_.tdx.available;
  const bool fallback = state_.ths.usingFallback || state_.tdx.usingFallback;
  state_.runtimeHealth = thsReady && tdxReady && !fallback
                             ? "ready"
                             : (degraded ? "degraded" : "unavailable");
}

std::string Runtime::CommandKey(const std::string& clientId,
                                const std::string& requestId) const {
  return std::to_string(clientId.size()) + ":" + clientId + requestId;
}

void Runtime::StoreCommandStatus(const CommandStatus& status) {
  const auto key = CommandKey(status.clientId, status.requestId);
  if (commandHistory_.find(key) == commandHistory_.end()) commandOrder_.push_back(key);
  commandHistory_[key] = status;
  const auto capacity = config_.dedupeCapacity == 0 ? 256 : config_.dedupeCapacity;
  while (commandOrder_.size() > capacity) {
    commandHistory_.erase(commandOrder_.front());
    commandOrder_.pop_front();
  }
  {
    std::lock_guard lock(mutex_);
    state_.lastCommand = status;
  }
}

std::optional<CommandStatus> Runtime::CommandState(
    const std::string& clientId, const std::string& requestId) {
  std::lock_guard lock(queueMutex_);
  const auto found = commandHistory_.find(CommandKey(clientId, requestId));
  return found == commandHistory_.end()
             ? std::optional<CommandStatus>{}
             : std::optional<CommandStatus>{found->second};
}

void Runtime::CompleteConfirmations(TimePoint now,
                                    const RuntimeConfig& config) {
  std::lock_guard lock(queueMutex_);
  for (auto at = pendingConfirmations_.begin();
       at != pendingConfirmations_.end();) {
    const auto endpoint = CopyEndpoint(at->target);
    if (endpoint.available && endpoint.code == at->code) {
      at->state = "confirmed";
      at->completedAt = TickNow();
      at->message = "target code confirmed by readback";
      StoreCommandStatus(*at);
      at = pendingConfirmations_.erase(at);
      continue;
    }
    const auto timeout = config.commandConfirmMs == 0 ? 10000
                                                       : config.commandConfirmMs;
    if (at->dispatchedAt != 0 && TickNow() - at->dispatchedAt >= timeout) {
      at->state = "timed_out";
      at->errorStage = "confirmation";
      at->completedAt = TickNow();
      at->message = "target code confirmation timed out";
      StoreCommandStatus(*at);
      at = pendingConfirmations_.erase(at);
      continue;
    }
    ++at;
  }
}

void Runtime::CleanupDeferredAllocations(TimePoint now) {
  for (auto at = deferredAllocations_.begin(); at != deferredAllocations_.end();) {
    const auto process = static_cast<HANDLE>(at->process);
    if (now < at->releaseAt &&
        WaitForSingleObject(process, 0) == WAIT_TIMEOUT) {
      ++at;
      continue;
    }
    VirtualFreeEx(process, at->address, 0, MEM_RELEASE);
    if (config_.remoteAllocationObserver)
      config_.remoteAllocationObserver(
          "release", reinterpret_cast<std::uintptr_t>(at->address));
    CloseHandle(process);
    at = deferredAllocations_.erase(at);
  }
}

void Runtime::UpdateActivity(TimePoint now) {
  const bool active = now < activeUntil_;
  std::lock_guard lock(mutex_);
  if (!state_.initialized) return;
  state_.active = active;
  state_.activityState = active ? "hot" : "warm";
}

}  // namespace onclaw_tdx_ths
