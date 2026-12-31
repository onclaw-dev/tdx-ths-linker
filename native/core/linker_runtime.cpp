#include <windows.h>

#include <algorithm>
#include <chrono>

#include "linker.h"

namespace onclaw_tdx_ths {
namespace {
using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;

bool SixDigits(const std::string& code) {
  return code.size() == 6 &&
         std::all_of(code.begin(), code.end(),
                     [](unsigned char ch) { return ch >= '0' && ch <= '9'; });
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
  std::lock_guard lifecycle(lifecycle_);
  StopWorkers();

  {
    std::lock_guard lock(mutex_);
    recentRequestOrder_.clear();
    recentRequests_.clear();
    running_ = licenseAccepted;
    state_ = RuntimeState{};
    state_.licenseState = licenseAccepted ? "accepted" : "unaccepted";
    state_.initialized = licenseAccepted;
    state_.active = licenseAccepted;
    state_.lastActivityAt = 0;
    state_.runtimeHealth = licenseAccepted ? "initializing" : "unavailable";
    state_.activityState = licenseAccepted ? "hot" : "cold";
    state_.stale = true;
    state_.message =
        licenseAccepted
            ? "onclaw-tdx-ths runtime initialized"
            : "accept the Apache 2.0 license before initialization";
    state_.ths.health = licenseAccepted ? "initializing" : "unavailable";
    state_.tdx.health = licenseAccepted ? "initializing" : "unavailable";
  }
  if (licenseAccepted) {
    try {
      thsCommands_.linker = std::make_unique<ThsLinker>(config_);
      tdxCommands_.linker = std::make_unique<TdxLinker>(config_);
      workers_.reserve(6);
      for (auto lane : {&thsCommands_, &tdxCommands_}) {
        workers_.emplace_back(&Runtime::ReadLoop, this, std::ref(*lane));
        workers_.emplace_back(&Runtime::WriteLoop, this, std::ref(*lane));
      }
      workers_.emplace_back(&Runtime::Recover, this);
      workers_.emplace_back(&Runtime::Schedule, this);
    } catch (...) {
      StopWorkers();
      return {false, "accepted", "worker startup failed", "unavailable"};
    }
  }
  return {licenseAccepted, licenseAccepted ? "accepted" : "unaccepted",
          licenseAccepted
              ? "onclaw-tdx-ths runtime initialized"
              : "accept the Apache 2.0 license before initialization",
          licenseAccepted ? "initializing" : "unavailable"};
}

void Runtime::Stop() {
  std::lock_guard lifecycle(lifecycle_);
  StopWorkers();
}

void Runtime::StopWorkers() {
  {
    std::lock_guard lock(mutex_);
    running_ = false;
    state_.initialized = state_.active = false;
    state_.activityState = "cold";
    state_.stale = true;
  }
  condition_.notify_all();
  for (auto& worker : workers_) worker.join();
  workers_.clear();
  // Dispose native resources without holding the snapshot lock.
  thsCommands_.linker.reset();
  tdxCommands_.linker.reset();
  std::lock_guard lock(mutex_);
  thsCommands_ = {};
  tdxCommands_ = {};
}

RuntimeState Runtime::State() { return Snapshot(); }
RuntimeState Runtime::Snapshot() {
  std::lock_guard lock(mutex_);
  auto snapshot = state_;
  const auto now = SteadyNow();
  for (auto lane : {&thsCommands_, &tdxCommands_})
    if (lane->lastPoll == TimePoint{} ||
        now - lane->lastPoll > Ms(config_.stateFreshnessMs))
      snapshot.stale = true;
  return snapshot;
}
CommandResult Runtime::Queue(const std::string& target, const std::string& code,
                             const std::string& clientId,
                             const std::string& requestId) {
  std::lock_guard lock(mutex_);
  if (!state_.initialized) {
    return {false, false,    "unavailable", target,
            code,  clientId, requestId,     state_.message};
  }
  const bool valid = target == "tdx"
                         ? TdxLinker::StockMessage(code).has_value()
                         : SixDigits(code) ||
                               (target == "ths" && ThsLinker::IsShanghaiIndex(code));
  if (!valid) {
    const auto message = target == "ths"
                             ? "expected six digits or 1A/1B plus four digits"
                             : "expected six digits, 1A0001 or 1B0688";
    return {false, false, "invalid_code", target, code, clientId, requestId,
            message};
  }
  if (target != "ths" && target != "tdx") {
    return {false,    false,     "unsupported_target", target, code,
            clientId, requestId, "unsupported target"};
  }
  const auto effectiveRequest =
      requestId.empty() ? std::string{} : CommandKey(clientId, requestId);
  std::string status;
  {
    if (!effectiveRequest.empty() &&
        recentRequests_.find(effectiveRequest) != recentRequests_.end()) {
      return {true, true,     "duplicate", target,
              code, clientId, requestId,   "duplicate command ignored"};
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
    if (!lane.trailing) {
      lane.deadline =
          now + Ms(config_.burstWindowMs == 0 ? 300 : config_.burstWindowMs);
      status = "accepted";
    } else {
      status = "coalesced";
    }
    lane.trailing = Command{target, code, lane.identity};
  }
  condition_.notify_all();
  return {true,
          true,
          status,
          target,
          code,
          clientId,
          requestId,
          status == "accepted" ? "command queued" : "latest command retained"};
}

Runtime::CommandLane& Runtime::Lane(const std::string& target) {
  return target == "ths" ? thsCommands_ : tdxCommands_;
}

void Runtime::PromoteDueLocked(CommandLane* lane, TimePoint now) {
  if (!lane->trailing || lane->ready || now < lane->deadline) return;
  lane->ready = std::move(lane->trailing);
  lane->trailing.reset();
}

Runtime::TimePoint Runtime::SteadyNow() const {
  return config_.steadyNow ? config_.steadyNow() : Clock::now();
}

std::uint64_t Runtime::TickNow() const {
  return config_.tickNow ? config_.tickNow() : GetTickCount64();
}

void Runtime::RecomputeHealth() {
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

void Runtime::Schedule() {
  auto next = SteadyNow();
  const Ms period(config_.pollMs ? config_.pollMs : 300);
  std::unique_lock lock(mutex_);
  while (running_) {
    const auto now = SteadyNow();
    if (now >= next) {
      thsCommands_.readDue = tdxCommands_.readDue = true;
      next += period * ((now - next) / period + 1);
      condition_.notify_all();
    }
    condition_.wait_until(lock, next, [&] { return !running_; });
  }
}

void Runtime::ReadLoop(CommandLane& lane) {
  auto& linker = *lane.linker;
  std::unique_lock lock(mutex_);
  while (running_) {
    condition_.wait(lock, [&] { return !running_ || lane.readDue; });
    if (!running_) break;
    lane.readDue = false;
    lock.unlock();
    EndpointState result{linker.Name()};
    try {
      result = linker.Poll();
    } catch (...) {
      result.health = "unavailable";
      result.lastError = "target read exception";
    }
    lock.lock();
    if (!running_) break;
    lane.identity = linker.Identity();
    lane.lastPoll = SteadyNow();
    auto& previous = (&lane == &thsCommands_) ? state_.ths : state_.tdx;
    if (result.available &&
        (!previous.available || previous.code != result.code))
      state_.lastActivityAt = TickNow();
    previous = std::move(result);
    if (linker.NeedsScan()) condition_.notify_all();
    RecomputeHealth();
    state_.refreshedAt = TickNow();
    state_.stale = false;
    ++state_.stateGeneration;
  }
}

void Runtime::WriteLoop(CommandLane& lane) {
  auto& linker = *lane.linker;
  std::unique_lock lock(mutex_);
  while (running_) {
    PromoteDueLocked(&lane, SteadyNow());
    if (!lane.ready) {
      const auto cleanup = linker.NextCleanup();
      if (cleanup <= SteadyNow()) {
        lock.unlock();
        linker.Cleanup();
        lock.lock();
        continue;
      }
      auto wake =
          lane.trailing ? (std::min)(lane.deadline, cleanup) : cleanup;
      if (wake == TimePoint::max())
        condition_.wait(lock);
      else
        condition_.wait_until(lock, wake);
      continue;
    }
    const auto cmd = std::move(*lane.ready);
    lane.ready.reset();
    auto identity = lane.identity;
    if (cmd.identity && identity != cmd.identity) continue;
    state_.lastActivityAt = TickNow();
    lock.unlock();
    try {
      linker.Cleanup();
      std::string error;
      std::uint32_t win32Error = 0;
      if (config_.commandExecutor)
        config_.commandExecutor(cmd.target, cmd.code, &error);
      else if (config_.commandObserver)
        config_.commandObserver(cmd.target, cmd.code);
      else
        linker.Dispatch(cmd.code, &error, &win32Error, identity);
    } catch (...) {
      // Keep this lane available for subsequent submissions.
    }
    lock.lock();
  }
}

void Runtime::Recover() {
  Linker* links[] = {thsCommands_.linker.get(), tdxCommands_.linker.get()};
  unsigned turn = 0;
  std::unique_lock lock(mutex_);
  while (running_) {
    condition_.wait(lock, [&] {
      return !running_ || links[0]->NeedsScan() || links[1]->NeedsScan();
    });
    if (!running_) break;
    lock.unlock();
    if (!links[turn]->ScanSlice()) links[1 - turn]->ScanSlice();
    turn = 1 - turn;
    lock.lock();
    condition_.wait_for(lock, Ms(20), [&] { return !running_; });
  }
}
}  // namespace onclaw_tdx_ths
