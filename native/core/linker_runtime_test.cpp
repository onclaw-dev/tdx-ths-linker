#include "linker_runtime.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <functional>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#undef assert
#define assert(condition)                                                     \
  do {                                                                        \
    if (!(condition)) {                                                       \
      std::cerr << "Assertion failed: " #condition " at " << __FILE__ << ':' \
                << __LINE__ << '\n';                                          \
      std::abort();                                                           \
    }                                                                         \
  } while (false)

namespace {
using namespace std::chrono_literals;

alignas(64) char pollingCode[32] = "600123";
alignas(64) char secondPollingCode[32] = "000001";

class TestThsWindow {
 public:
  TestThsWindow() : thread_([this] { Run(); }) {
    std::unique_lock lock(mutex_);
    condition_.wait(lock, [&] { return ready_; });
    assert(window_ != nullptr);
  }

  ~TestThsWindow() {
    if (window_) PostMessageW(window_, WM_CLOSE, 0, 0);
    if (thread_.joinable()) thread_.join();
  }

  void SetDelay(std::chrono::milliseconds delay) {
    delayMs_ = static_cast<DWORD>(delay.count());
  }

  int MessageCount() const { return messageCount_.load(); }

 private:
  static LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam,
                                     LPARAM lparam) {
    if (message == WM_NCCREATE) {
      const auto create = reinterpret_cast<CREATESTRUCTW*>(lparam);
      SetWindowLongPtrW(window, GWLP_USERDATA,
                        reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    const auto self = reinterpret_cast<TestThsWindow*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (self && message == 1168) {
      ++self->messageCount_;
      const auto delay = self->delayMs_.load();
      if (delay) Sleep(delay);
      if (lparam) {
        const auto payload = reinterpret_cast<const unsigned char*>(lparam);
        std::memcpy(secondPollingCode, payload + 1, 6);
      }
      return 1;
    }
    if (message == WM_CLOSE) {
      DestroyWindow(window);
      return 0;
    }
    if (message == WM_DESTROY) {
      PostQuitMessage(0);
      return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
  }

  void Run() {
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = WindowProc;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = L"OnclawRuntimeTestWindow";
    RegisterClassW(&windowClass);
    const auto window = CreateWindowExW(
        0, windowClass.lpszClassName, L"Onclaw THS Runtime Test",
        WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 320, 200, nullptr,
        nullptr, instance, this);
    if (window) {
      ShowWindow(window, SW_SHOWNOACTIVATE);
      UpdateWindow(window);
    }
    {
      std::lock_guard lock(mutex_);
      window_ = window;
      ready_ = true;
    }
    condition_.notify_all();
    MSG message{};
    while (window && GetMessageW(&message, nullptr, 0, 0) > 0) {
      TranslateMessage(&message);
      DispatchMessageW(&message);
    }
    window_ = nullptr;
    UnregisterClassW(windowClass.lpszClassName, instance);
  }

  std::mutex mutex_;
  std::condition_variable condition_;
  bool ready_ = false;
  HWND window_ = nullptr;
  std::atomic<DWORD> delayMs_{0};
  std::atomic<int> messageCount_{0};
  std::thread thread_;
};

std::string ExecutableName() {
  char path[MAX_PATH]{};
  const auto length = GetModuleFileNameA(nullptr, path, MAX_PATH);
  assert(length > 0 && length < MAX_PATH);
  const auto* slash = std::strrchr(path, '\\');
  return slash ? slash + 1 : path;
}

bool WaitUntil(const std::function<bool()>& predicate,
               std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) return true;
    std::this_thread::sleep_for(5ms);
  }
  return predicate();
}

void TestCommandScheduling() {
  std::mutex observedMutex;
  std::vector<std::pair<std::string, std::string>> observed;

  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 5;
  config.scanRetryMs = 1000;
  config.burstWindowMs = 40;
  config.hotLeaseMs = 80;
  config.commandConfirmMs = 40;
  config.ths.processes = {"__onclaw_missing_ths__.exe"};
  config.tdx.processes = {"__onclaw_missing_tdx__.exe"};
  config.commandObserver = [&](const std::string& target,
                               const std::string& code) {
    std::lock_guard lock(observedMutex);
    observed.emplace_back(target, code);
  };

  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  assert(WaitUntil(
      [&] { return runtime.Snapshot().activityState == "warm"; }, 100ms));
  assert(!runtime.Snapshot().active);

  const auto leading = runtime.Queue("tdx", "600000", "client-a", "request-1");
  assert(leading.status == "accepted");
  assert(runtime.Queue("tdx", "600001", "client-a", "request-2").status ==
         "coalesced");
  assert(runtime.Queue("tdx", "600002", "client-a", "request-3").status ==
         "coalesced");
  assert(runtime.Queue("tdx", "600003", "client-a", "request-4").status ==
         "coalesced");
  assert(runtime.Queue("tdx", "600004", "client-a", "request-5").status ==
         "coalesced");
  assert(runtime.Queue("tdx", "600004", "client-a", "request-5").status ==
         "duplicate");
  assert(runtime.Queue("ths", "000001", "client-b", "request-5").status ==
         "accepted");

  std::this_thread::sleep_for(70ms);
  {
    std::lock_guard lock(observedMutex);
    const auto count = [&](const std::string& target, const std::string& code) {
      return std::count(observed.begin(), observed.end(),
                        std::make_pair(target, code));
    };
    assert(count("tdx", "600000") == 0);
    assert(count("tdx", "600004") == 1);
    assert(count("tdx", "600001") == 0);
    assert(count("tdx", "600002") == 0);
    assert(count("tdx", "600003") == 0);
    assert(count("ths", "000001") == 1);
  }
  for (const auto* request : {"request-1", "request-2", "request-3",
                              "request-4"}) {
    const auto superseded = runtime.CommandState("client-a", request);
    assert(superseded && superseded->state == "superseded");
  }

  std::this_thread::sleep_for(80ms);
  const auto command = runtime.CommandState("client-b", "request-5");
  assert(command && command->state == "timed_out");
  assert(!runtime.Snapshot().active);
  assert(runtime.Snapshot().activityState == "warm");
  assert(!runtime.Snapshot().stale);
  assert(!runtime.State().active);
  assert(runtime.Queue("tdx", "600005", "client-a", "request-6").accepted);
  runtime.Stop();
}

void TestPollingCacheAndRetry() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 5;
  config.scanRetryMs = 80;
  config.hotLeaseMs = 1000;
  config.ths.processes = {"__onclaw_missing_ths__.exe"};

  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto address = reinterpret_cast<std::uintptr_t>(pollingCode);
  assert(address >= base && address - base <= UINT32_MAX);
  config.tdx = {"tdx",
                {executable},
                executable,
                "invalid-pattern",
                {static_cast<std::uint32_t>(address - base + 8),
                 static_cast<std::uint32_t>(address - base)},
                true};

  std::memcpy(pollingCode, "600123\0", 7);
  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  const bool pollingReady = WaitUntil(
      [&] {
        const auto state = runtime.State();
        return state.tdx.available && state.tdx.code == "600123" &&
               state.tdx.usingFallback;
      },
      500ms);
  if (!pollingReady) {
    const auto state = runtime.Snapshot();
    std::cerr << "polling state: health=" << state.tdx.health
              << " code=" << state.tdx.code
              << " error=" << state.tdx.lastError
              << " offset=" << state.tdx.lastOffset << "\n";
    std::exit(2);
  }

  const auto initial = runtime.Snapshot();
  assert(initial.tdx.lastScanAt != 0);
  for (int i = 0; i < 4; ++i) {
    std::this_thread::sleep_for(50ms);
    runtime.State();
  }
  const auto stable = runtime.Snapshot();
  assert(stable.tdx.available);
  assert(stable.tdx.lastScanAt == initial.tdx.lastScanAt);

  std::memcpy(pollingCode, "12A3456\0", 8);
  assert(WaitUntil(
      [&] {
        runtime.State();
        return !runtime.Snapshot().tdx.available;
      },
      200ms));
  const auto failed = runtime.Snapshot();
  assert(failed.tdx.lastOffset == 0);
  std::this_thread::sleep_for(35ms);
  runtime.State();
  assert(runtime.Snapshot().tdx.lastScanAt == failed.tdx.lastScanAt);

  assert(WaitUntil(
      [&] {
        runtime.State();
        return runtime.Snapshot().tdx.lastScanAt > failed.tdx.lastScanAt;
      },
      300ms));

  std::memcpy(pollingCode, "600124\0", 7);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.State();
        return state.tdx.available && state.tdx.code == "600124";
      },
      400ms));
  runtime.Stop();
}

void TestAdaptiveContinuousPolling() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 10;
  config.idlePollMs = 60;
  config.hotLeaseMs = 100;
  config.ths.processes = {"__onclaw_missing_ths__.exe"};
  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto address = reinterpret_cast<std::uintptr_t>(pollingCode);
  config.tdx = {"tdx", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(address - base)}, true};
  std::atomic<int> polls{0};
  config.pollObserver = [&](const std::string& target) {
    if (target == "tdx") ++polls;
  };

  std::memcpy(pollingCode, "600200\0", 7);
  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  assert(WaitUntil([&] { return runtime.Snapshot().tdx.code == "600200"; },
                   300ms));
  assert(WaitUntil([&] { return runtime.Snapshot().activityState == "warm"; },
                   250ms));
  assert(!runtime.Snapshot().active);
  const auto idlePolls = polls.load();
  std::this_thread::sleep_for(150ms);
  assert(polls.load() >= idlePolls + 2);

  std::memcpy(pollingCode, "600201\0", 7);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return state.tdx.code == "600201" && state.active &&
               state.activityState == "hot";
      },
      200ms));
  const auto activePolls = polls.load();
  assert(WaitUntil([&] { return polls.load() >= activePolls + 2; }, 80ms));
  assert(WaitUntil([&] { return runtime.Snapshot().activityState == "warm"; },
                   200ms));
  runtime.Stop();
}

void TestSharedLeaseAndReadRecovery() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 8;
  config.idlePollMs = 70;
  config.hotLeaseMs = 80;
  config.scanRetryMs = 80;
  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto tdxAddress = reinterpret_cast<std::uintptr_t>(pollingCode);
  const auto thsAddress = reinterpret_cast<std::uintptr_t>(secondPollingCode);
  config.tdx = {"tdx", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(tdxAddress - base)}, true};
  config.ths = {"ths", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(thsAddress - base)}, true};
  std::atomic<int> tdxPolls{0};
  std::atomic<int> thsPolls{0};
  std::atomic<int> reads{0};
  config.pollObserver = [&](const std::string& target) {
    target == "tdx" ? ++tdxPolls : ++thsPolls;
  };
  config.readObserver = [&](const std::string& target) {
    if (target == "tdx") ++reads;
  };

  std::memcpy(pollingCode, "600200\0", 7);
  std::memcpy(secondPollingCode, "000001\0", 7);
  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return state.tdx.available && state.ths.available;
      },
      300ms));
  assert(WaitUntil([&] { return runtime.Snapshot().activityState == "warm"; },
                   250ms));
  std::memcpy(pollingCode, "600201\0", 7);
  assert(WaitUntil([&] { return runtime.Snapshot().tdx.code == "600201"; },
                   200ms));
  const auto activeTdx = tdxPolls.load();
  const auto activeThs = thsPolls.load();
  assert(WaitUntil([&] { return tdxPolls.load() >= activeTdx + 3; }, 100ms));
  assert(WaitUntil([&] { return thsPolls.load() >= activeThs + 3; }, 100ms));

  const auto readsBeforeFailure = reads.load();
  std::memcpy(pollingCode, "12A3456\0", 8);
  assert(WaitUntil([&] { return !runtime.Snapshot().tdx.available; }, 150ms));
  assert(reads.load() >= readsBeforeFailure + 2);
  assert(WaitUntil([&] { return runtime.Snapshot().activityState == "warm"; },
                   200ms));
  runtime.Stop();
}

void TestGenerationSafeWriteWakeup() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 10;
  config.idlePollMs = 1000;
  config.hotLeaseMs = 25;
  config.burstWindowMs = 35;
  config.commandConfirmMs = 80;
  config.ths.processes = {"__onclaw_missing_ths__.exe"};
  config.tdx.processes = {"__onclaw_missing_tdx__.exe"};

  onclaw_tdx_ths::Runtime* runtimePtr = nullptr;
  std::mutex observedMutex;
  std::vector<std::string> observed;
  config.commandExecutor = [&](const std::string& target,
                               const std::string& code,
                               std::string*) {
    {
      std::lock_guard lock(observedMutex);
      observed.push_back(code);
    }
    if (code == "600500")
      runtimePtr->Queue(target, "600501", "race-client", "race-2");
    return true;
  };

  onclaw_tdx_ths::Runtime runtime(config);
  runtimePtr = &runtime;
  assert(runtime.Init(true).ok);
  assert(WaitUntil([&] { return runtime.Snapshot().activityState == "warm"; },
                   200ms));
  const auto started = std::chrono::steady_clock::now();
  assert(runtime.Queue("tdx", "600500", "race-client", "race-1").accepted);
  assert(WaitUntil(
      [&] {
        std::lock_guard lock(observedMutex);
        return observed.size() == 2;
      },
      250ms));
  assert(std::chrono::steady_clock::now() - started < 200ms);
  {
    std::lock_guard lock(observedMutex);
    assert(observed[0] == "600500");
    assert(observed[1] == "600501");
  }
  runtime.Stop();
}

void TestLatestGenerationOnly() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 5;
  config.idlePollMs = 50;
  config.hotLeaseMs = 100;
  config.burstWindowMs = 80;
  config.commandConfirmMs = 200;
  config.ths.processes = {"__onclaw_missing_ths__.exe"};
  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto address = reinterpret_cast<std::uintptr_t>(pollingCode);
  config.tdx = {"tdx", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(address - base)}, true};
  std::mutex observedMutex;
  std::vector<std::string> observed;
  config.commandObserver = [&](const std::string& target,
                               const std::string& code) {
    if (target != "tdx") return;
    {
      std::lock_guard lock(observedMutex);
      observed.push_back(code);
    }
    std::memcpy(pollingCode, code.c_str(), 6);
  };

  std::memcpy(pollingCode, "600099\0", 7);
  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  assert(WaitUntil([&] { return runtime.Snapshot().tdx.available; }, 250ms));
  assert(runtime.Queue("tdx", "600100", "latest-only", "request-1")
             .status == "accepted");
  assert(runtime.Queue("tdx", "600101", "latest-only", "request-2")
             .status == "coalesced");
  assert(runtime.Queue("tdx", "600102", "latest-only", "request-3")
             .status == "coalesced");
  std::this_thread::sleep_for(20ms);
  {
    std::lock_guard lock(observedMutex);
    assert(observed.empty());
  }
  assert(WaitUntil(
      [&] {
        const auto status =
            runtime.CommandState("latest-only", "request-3");
        return status && status->state == "confirmed";
      },
      400ms));
  {
    std::lock_guard lock(observedMutex);
    assert(observed.size() == 1);
    assert(observed.front() == "600102");
  }
  for (const auto* request : {"request-1", "request-2"}) {
    const auto status = runtime.CommandState("latest-only", request);
    assert(status && status->state == "superseded");
  }
  runtime.Stop();
}

void TestThsBoundedDispatchRecovery() {
  auto recoveredConfig = onclaw_tdx_ths::DefaultRuntimeConfig();
  recoveredConfig.pollMs = 5;
  recoveredConfig.idlePollMs = 50;
  recoveredConfig.burstWindowMs = 5;
  recoveredConfig.commandConfirmMs = 100;
  recoveredConfig.ths.processes = {"__onclaw_missing_ths__.exe"};
  recoveredConfig.tdx.processes = {"__onclaw_missing_tdx__.exe"};
  std::atomic<int> recoveredAttempts{0};
  recoveredConfig.thsAttemptExecutor =
      [&](const std::string&, std::string* error, std::uint32_t*) {
        const auto attempt = ++recoveredAttempts;
        if (attempt == 1) *error = "injected stale write handle";
        return attempt == 2;
      };
  onclaw_tdx_ths::Runtime recovered(recoveredConfig);
  assert(recovered.Init(true).ok);
  assert(recovered.Queue("ths", "600600", "recovery", "success").accepted);
  assert(WaitUntil(
      [&] {
        const auto status = recovered.CommandState("recovery", "success");
        return status && status->state == "dispatched";
      },
      150ms));
  assert(recoveredAttempts.load() == 2);
  recovered.Stop();

  auto failedConfig = recoveredConfig;
  std::atomic<int> failedAttempts{0};
  failedConfig.thsAttemptExecutor =
      [&](const std::string&, std::string* error, std::uint32_t*) {
        ++failedAttempts;
        *error = "injected terminal write failure";
        return false;
      };
  onclaw_tdx_ths::Runtime failed(failedConfig);
  assert(failed.Init(true).ok);
  assert(failed.Queue("ths", "600601", "recovery", "failure").accepted);
  assert(WaitUntil(
      [&] {
        const auto status = failed.CommandState("recovery", "failure");
        return status && status->state == "failed" &&
               status->errorStage == "dispatch";
      },
      150ms));
  assert(failedAttempts.load() == 2);
  failed.Stop();
}

void TestProcessIdentityReplacementRecovery() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 5;
  config.idlePollMs = 40;
  config.hotLeaseMs = 100;
  config.scanRetryMs = 30;
  config.ths.processes = {"__onclaw_missing_ths__.exe"};
  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto address = reinterpret_cast<std::uintptr_t>(pollingCode);
  config.tdx = {"tdx", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(address - base)}, true};
  std::atomic<std::uint64_t> identity{1};
  config.processIdentity = [&](const std::string& target, std::uint64_t actual) {
    return target == "tdx" ? identity.load() : actual;
  };

  std::memcpy(pollingCode, "600900\0", 7);
  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return state.tdx.available && state.tdx.code == "600900";
      },
      250ms));
  const auto originalScan = runtime.Snapshot().tdx.lastScanAt;
  identity = 2;
  std::memcpy(pollingCode, "12A3456\0", 8);
  assert(WaitUntil([&] { return runtime.Snapshot().tdx.pid == 0; }, 150ms));
  std::memcpy(pollingCode, "600901\0", 7);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return state.tdx.available && state.tdx.code == "600901" &&
               state.tdx.lastScanAt >= originalScan;
      },
      300ms));
  runtime.Stop();
}

void TestThsWriteHandleReuseAndTimeoutCleanup() {
  TestThsWindow window;
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 5;
  config.idlePollMs = 50;
  config.burstWindowMs = 5;
  config.commandTimeoutMs = 10;
  config.commandConfirmMs = 200;
  config.tdx.processes = {"__onclaw_missing_tdx__.exe"};
  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto address = reinterpret_cast<std::uintptr_t>(secondPollingCode);
  config.ths = {"ths", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(address - base)}, true};
  std::mutex eventMutex;
  std::vector<std::string> events;
  std::vector<std::uintptr_t> allocations;
  std::vector<std::uintptr_t> releases;
  config.writeSessionObserver = [&](const std::string& event) {
    std::lock_guard lock(eventMutex);
    events.push_back(event);
  };
  config.remoteAllocationObserver =
      [&](const std::string& event, std::uintptr_t address) {
        std::lock_guard lock(eventMutex);
        (event == "allocate" ? allocations : releases).push_back(address);
      };

  std::memcpy(secondPollingCode, "000001\0", 7);
  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  assert(runtime.Queue("ths", "600801", "write-session", "request-1")
             .accepted);
  assert(WaitUntil(
      [&] {
        const auto status =
            runtime.CommandState("write-session", "request-1");
        return status && status->state == "confirmed";
      },
      300ms));
  std::this_thread::sleep_for(10ms);
  assert(runtime.Queue("ths", "600802", "write-session", "request-2")
             .accepted);
  assert(WaitUntil(
      [&] {
        const auto status =
            runtime.CommandState("write-session", "request-2");
        return status && status->state == "confirmed";
      },
      300ms));
  {
    std::lock_guard lock(eventMutex);
    assert(std::count(events.begin(), events.end(), "open") == 1);
    assert(std::count(events.begin(), events.end(), "reuse") >= 1);
    assert(std::count(events.begin(), events.end(), "delayed") == 2);
    assert(allocations.size() == 2);
    assert(allocations[0] != allocations[1]);
    assert(releases.empty());
  }

  window.SetDelay(60ms);
  assert(runtime.Queue("ths", "600803", "write-session", "request-3")
             .accepted);
  assert(WaitUntil(
      [&] {
        const auto status =
            runtime.CommandState("write-session", "request-3");
        return status && status->state == "failed";
      },
      400ms));
  assert(WaitUntil(
      [&] {
        std::lock_guard lock(eventMutex);
        return std::count(events.begin(), events.end(), "deferred") == 2;
      },
      100ms));
  std::this_thread::sleep_for(140ms);
  runtime.Stop();
  {
    std::lock_guard lock(eventMutex);
    assert(releases.size() == allocations.size());
  }
  assert(window.MessageCount() >= 4);
}

void TestScanYieldsToPendingWrite() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 10;
  config.idlePollMs = 1000;
  config.hotLeaseMs = 100;
  config.scanWorkBudgetMs = 1;
  config.scanRetryMs = 1000;
  config.burstWindowMs = 5;
  config.ths.processes = {"__onclaw_missing_ths__.exe"};
  const auto executable = ExecutableName();
  config.tdx = {"tdx", {executable}, executable,
                "DE AD BE EF DE AD BE EF DE AD BE EF", {}, false};

  onclaw_tdx_ths::Runtime* runtimePtr = nullptr;
  std::atomic<bool> queued{false};
  std::atomic<bool> executed{false};
  std::chrono::steady_clock::time_point queuedAt{};
  std::chrono::steady_clock::time_point executedAt{};
  config.pollObserver = [&](const std::string& target) {
    if (target == "tdx" && !queued.exchange(true)) {
      queuedAt = std::chrono::steady_clock::now();
      runtimePtr->Queue("tdx", "600700", "scan-yield", "request-1");
    }
  };
  config.commandExecutor = [&](const std::string&, const std::string&,
                               std::string*) {
    executedAt = std::chrono::steady_clock::now();
    executed = true;
    return true;
  };

  onclaw_tdx_ths::Runtime runtime(config);
  runtimePtr = &runtime;
  assert(runtime.Init(true).ok);
  assert(WaitUntil([&] { return executed.load(); }, 250ms));
  assert(executedAt >= queuedAt);
  assert(executedAt - queuedAt < 150ms);
  runtime.Stop();
}

void TestUnreadableSessionIsolation() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 5;
  config.idlePollMs = 40;
  config.hotLeaseMs = 100;
  config.scanRetryMs = 30;
  config.discoveryRetryMinMs = 10;
  config.discoveryRetryMaxMs = 20;
  config.burstWindowMs = 5;
  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto tdxAddress = reinterpret_cast<std::uintptr_t>(pollingCode);
  const auto thsAddress = reinterpret_cast<std::uintptr_t>(secondPollingCode);
  config.tdx = {"tdx", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(tdxAddress - base)}, true};
  config.ths = {"ths", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(thsAddress - base)}, true};
  std::atomic<bool> failTdxReads{false};
  std::atomic<int> thsPolls{0};
  std::atomic<int> commands{0};
  config.memoryReader = [&](const std::string& target, std::uintptr_t address,
                            void* buffer, std::size_t size,
                            std::size_t* read) {
    if (target == "tdx" && failTdxReads.load()) {
      *read = 0;
      return false;
    }
    SIZE_T actual = 0;
    const auto ok = ReadProcessMemory(
        GetCurrentProcess(), reinterpret_cast<const void*>(address), buffer,
        size, &actual) != FALSE;
    *read = static_cast<std::size_t>(actual);
    return ok;
  };
  config.pollObserver = [&](const std::string& target) {
    if (target == "ths") ++thsPolls;
  };
  config.commandExecutor = [&](const std::string&, const std::string&,
                               std::string*) {
    ++commands;
    return true;
  };

  std::memcpy(pollingCode, "601000\0", 7);
  std::memcpy(secondPollingCode, "000001\0", 7);
  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return state.tdx.available && state.ths.available;
      },
      300ms));

  failTdxReads = true;
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return !state.tdx.available &&
               state.tdx.lastError.find("session reset") != std::string::npos;
      },
      300ms));
  const auto before = thsPolls.load();
  std::memcpy(secondPollingCode, "000002\0", 7);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return state.ths.available && state.ths.code == "000002";
      },
      200ms));
  assert(thsPolls.load() > before);
  assert(runtime.Queue("ths", "000003", "isolation", "request-1").accepted);
  assert(WaitUntil([&] { return commands.load() == 1; }, 100ms));
  runtime.Stop();
}

void TestReadableResolutionFailureRediscovery() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 5;
  config.idlePollMs = 40;
  config.hotLeaseMs = 100;
  config.scanRetryMs = 30;
  config.scanRetryMaxMs = 120;
  config.scanWorkBudgetMs = 1000;
  config.discoveryRetryMinMs = 10;
  config.discoveryRetryMaxMs = 20;
  config.burstWindowMs = 5;
  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto tdxAddress = reinterpret_cast<std::uintptr_t>(pollingCode);
  const auto thsAddress = reinterpret_cast<std::uintptr_t>(secondPollingCode);
  config.tdx = {"tdx", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(tdxAddress - base)}, true};
  config.ths = {"ths", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(thsAddress - base)}, true};
  std::atomic<int> processDiscoveries{0};
  std::atomic<int> moduleDiscoveries{0};
  std::atomic<int> thsPolls{0};
  std::atomic<int> commands{0};
  config.discoveryObserver = [&](const std::string& target,
                                 const std::string& stage) {
    if (target != "tdx") return;
    if (stage == "process") ++processDiscoveries;
    if (stage == "module") ++moduleDiscoveries;
  };
  config.pollObserver = [&](const std::string& target) {
    if (target == "ths") ++thsPolls;
  };
  config.commandExecutor = [&](const std::string&, const std::string&,
                               std::string*) {
    ++commands;
    return true;
  };

  std::memcpy(pollingCode, "601100\0", 7);
  std::memcpy(secondPollingCode, "000101\0", 7);
  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return state.tdx.available && state.ths.available;
      },
      500ms));
  const auto initialProcessDiscoveries = processDiscoveries.load();
  const auto initialModuleDiscoveries = moduleDiscoveries.load();

  std::memcpy(pollingCode, "12A3456\0", 8);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return !state.tdx.available &&
               state.tdx.lastError ==
                   "address resolution failed; session reset";
      },
      1000ms));

  const auto peerPolls = thsPolls.load();
  std::memcpy(secondPollingCode, "000102\0", 7);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return state.ths.available && state.ths.code == "000102";
      },
      250ms));
  assert(thsPolls.load() > peerPolls);
  assert(runtime.Queue("ths", "000103", "rediscovery", "request-1").accepted);
  assert(WaitUntil([&] { return commands.load() == 1; }, 100ms));

  assert(WaitUntil(
      [&] {
        return processDiscoveries.load() > initialProcessDiscoveries &&
               moduleDiscoveries.load() > initialModuleDiscoveries;
      },
      500ms));
  std::memcpy(pollingCode, "601101\0", 7);
  assert(WaitUntil(
      [&] {
        const auto state = runtime.Snapshot();
        return state.tdx.available && state.tdx.code == "601101";
      },
      500ms));
  runtime.Stop();
}

void TestThsPrefixedCodeNormalization() {
  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto slot = reinterpret_cast<std::uintptr_t>(secondPollingCode);
  assert(slot >= base && slot - base <= UINT32_MAX);
  constexpr std::uint32_t kFakeCodePointer = 0x12345000;

  const auto run = [&](const std::string& observed, bool expectedAvailable,
                       const std::function<void(
                           const onclaw_tdx_ths::RuntimeState&)>& verify) {
    auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
    config.pollMs = 5;
    config.scanRetryMs = 20;
    config.scanRetryMaxMs = 40;
    config.ths = {"ths", {executable}, executable, "invalid-pattern",
                  {static_cast<std::uint32_t>(slot - base)}, false};
    config.tdx.processes = {"__onclaw_missing_tdx__.exe"};
    config.memoryReader = [&](const std::string& target,
                              std::uintptr_t address, void* buffer,
                              std::size_t size, std::size_t* read) {
      if (target == "ths" && address == slot && size == sizeof(std::uint32_t)) {
        std::memcpy(buffer, &kFakeCodePointer, sizeof(kFakeCodePointer));
        *read = sizeof(kFakeCodePointer);
        return true;
      }
      if (target == "ths" && address == kFakeCodePointer) {
        const auto copied = (std::min)(size, observed.size() + 1);
        std::memcpy(buffer, observed.c_str(), copied);
        *read = copied;
        return true;
      }
      SIZE_T actual = 0;
      const auto ok = ReadProcessMemory(
          GetCurrentProcess(), reinterpret_cast<const void*>(address), buffer,
          size, &actual) != FALSE;
      *read = static_cast<std::size_t>(actual);
      return ok;
    };

    onclaw_tdx_ths::Runtime runtime(config);
    assert(runtime.Init(true).ok);
    assert(WaitUntil(
        [&] {
          const auto state = runtime.Snapshot();
          return expectedAvailable
                     ? state.ths.available
                     : state.ths.lastError ==
                           "address resolution failed; session reset";
        },
        300ms));
    verify(runtime.Snapshot());
    runtime.Stop();
  };

  run("0881283", true, [](const onclaw_tdx_ths::RuntimeState& state) {
    assert(state.ths.available);
    assert(state.ths.code == "881283");
    assert(state.ths.usingFallback);
  });
  run("1881283", false, [](const onclaw_tdx_ths::RuntimeState& state) {
    assert(!state.ths.available);
    assert(state.ths.code.empty());
  });
}

void TestCommandReadbackConfirmation() {
  auto config = onclaw_tdx_ths::DefaultRuntimeConfig();
  config.pollMs = 5;
  config.burstWindowMs = 10;
  config.commandConfirmMs = 200;
  config.ths.processes = {"__onclaw_missing_ths__.exe"};
  const auto executable = ExecutableName();
  const auto base = reinterpret_cast<std::uintptr_t>(GetModuleHandleW(nullptr));
  const auto address = reinterpret_cast<std::uintptr_t>(pollingCode);
  config.tdx = {"tdx", {executable}, executable, "invalid-pattern",
                {static_cast<std::uint32_t>(address - base)}, true};
  config.commandObserver = [](const std::string& target,
                              const std::string& code) {
    if (target == "tdx") std::memcpy(pollingCode, code.c_str(), 6);
  };

  std::memcpy(pollingCode, "600300\0", 7);
  onclaw_tdx_ths::Runtime runtime(config);
  assert(runtime.Init(true).ok);
  assert(WaitUntil([&] { return runtime.Snapshot().tdx.available; }, 300ms));
  assert(runtime.Queue("tdx", "600301", "client-confirm", "request-1")
             .accepted);
  assert(WaitUntil(
      [&] {
        const auto status =
            runtime.CommandState("client-confirm", "request-1");
        return status && status->state == "confirmed";
      },
      300ms));
  assert(runtime.Snapshot().lastCommand &&
         runtime.Snapshot().lastCommand->state == "confirmed");
  runtime.Stop();
}
}  // namespace

int main() {
  assert(onclaw_tdx_ths::DefaultRuntimeConfig().hotLeaseMs == 600000);
  std::cerr << "TestCommandScheduling\n";
  TestCommandScheduling();
  std::cerr << "TestPollingCacheAndRetry\n";
  TestPollingCacheAndRetry();
  std::cerr << "TestAdaptiveContinuousPolling\n";
  TestAdaptiveContinuousPolling();
  std::cerr << "TestSharedLeaseAndReadRecovery\n";
  TestSharedLeaseAndReadRecovery();
  std::cerr << "TestGenerationSafeWriteWakeup\n";
  TestGenerationSafeWriteWakeup();
  std::cerr << "TestLatestGenerationOnly\n";
  TestLatestGenerationOnly();
  std::cerr << "TestThsBoundedDispatchRecovery\n";
  TestThsBoundedDispatchRecovery();
  std::cerr << "TestProcessIdentityReplacementRecovery\n";
  TestProcessIdentityReplacementRecovery();
  std::cerr << "TestThsWriteHandleReuseAndTimeoutCleanup\n";
  TestThsWriteHandleReuseAndTimeoutCleanup();
  std::cerr << "TestScanYieldsToPendingWrite\n";
  TestScanYieldsToPendingWrite();
  std::cerr << "TestUnreadableSessionIsolation\n";
  TestUnreadableSessionIsolation();
  std::cerr << "TestReadableResolutionFailureRediscovery\n";
  TestReadableResolutionFailureRediscovery();
  std::cerr << "TestThsPrefixedCodeNormalization\n";
  TestThsPrefixedCodeNormalization();
  std::cerr << "TestCommandReadbackConfirmation\n";
  TestCommandReadbackConfirmation();
  std::cerr << "done\n";
  return 0;
}
