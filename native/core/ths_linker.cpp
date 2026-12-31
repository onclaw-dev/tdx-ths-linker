#include <windows.h>

#include <algorithm>
#include <chrono>

#include "linker.h"

namespace onclaw_tdx_ths {
namespace {
using Ms = std::chrono::milliseconds;
unsigned char MarketPrefix(std::string_view code) {
  const auto group = code.substr(0, 3);
  if (ThsLinker::IsShanghaiIndex(code)) return 0x10;
  if (group == "110" || group == "111" || group == "113" || group == "118")
    return 0x13;
  if (group == "123" || group == "127" || group == "128") return 0x23;
  if (group == "399") return 0x20;
  if (group == "881" || group == "885") return 0x30;
  if (group == "899") return 0x90;

  // Keep the original stock routing for other numeric codes, including 920.
  if (code[0] == '6') return 0x11;
  if (code[0] == '8' || code[0] == '4' || code[0] == '9') return 0x97;
  return 0x21;
}

struct WindowSearch {
  DWORD pid;
  std::vector<HWND> windows;
};

BOOL CALLBACK FindWindowCallback(HWND window, LPARAM value) {
  auto* search = reinterpret_cast<WindowSearch*>(value);
  DWORD pid = 0;
  GetWindowThreadProcessId(window, &pid);
  const auto exStyle =
      static_cast<LONG_PTR>(GetWindowLongPtrW(window, GWL_EXSTYLE));
  wchar_t className[256]{};
  wchar_t title[512]{};
  if (pid == search->pid && IsWindowVisible(window) &&
      GetWindow(window, GW_OWNER) == nullptr &&
      (exStyle & WS_EX_TOOLWINDOW) == 0 &&
      GetClassNameW(window, className, 256) > 0 &&
      GetWindowTextW(window, title, 512) > 0) {
    search->windows.push_back(window);
  }
  return TRUE;
}
}  // namespace

bool ThsLinker::IsShanghaiIndex(std::string_view code) {
  return code.size() == 6 && code[0] == '1' &&
         (code[1] == 'A' || code[1] == 'B') &&
         code.find_first_not_of("0123456789", 2) == std::string_view::npos;
}

ThsLinker::~ThsLinker() {
  // All workers have stopped. A timed-out receiver may still use its payload.
  // Deadlines are absolute, so shutdown waits at most one grace period in
  // total.
  for (const auto& item : deferredAllocations_) {
    const auto remaining = std::chrono::ceil<Ms>(item.releaseAt - SteadyNow());
    if (remaining.count() > 0)
      WaitForSingleObject(item.process, static_cast<DWORD>(remaining.count()));
  }
  CleanupDeferredAllocations(TimePoint::max());
  ResetWriteSession();
}
TimePoint ThsLinker::NextCleanup() const {
  auto next = TimePoint::max();
  for (const auto& item : deferredAllocations_)
    next = (std::min)(next, item.releaseAt);
  return next;
}
void ThsLinker::Cleanup() { CleanupDeferredAllocations(SteadyNow()); }
bool ThsLinker::Dispatch(const std::string& code, std::string* error,
                         std::uint32_t* win32Error, std::uint64_t& identity) {
  attemptedSend_ = false;
  dispatchIdentity_ = identity;
  for (unsigned i = 0; i < 2; ++i) {
    *win32Error = 0;
    const bool ok = config_.thsAttemptExecutor
                        ? config_.thsAttemptExecutor(code, error, win32Error)
                        : ExecuteThsAttempt(config_.commandTimeoutMs, code,
                                            error, win32Error);
    if (ok) {
      identity = dispatchIdentity_;
      return true;
    }
    ResetWriteSession();
    if (attemptedSend_ || *win32Error == ERROR_TIMEOUT) break;
  }
  return false;
}
void ThsLinker::ResetWriteSession() {
  if (thsWriteSession_.process) {
    CloseHandle(static_cast<HANDLE>(thsWriteSession_.process));
    if (config_.writeSessionObserver) config_.writeSessionObserver("close");
  }
  thsWriteSession_ = {};
}

void* ThsLinker::FindMainWindow(std::uint32_t pid) {
  WindowSearch search{pid, {}};
  EnumWindows(FindWindowCallback, reinterpret_cast<LPARAM>(&search));
  return search.windows.size() == 1 ? search.windows.front() : nullptr;
}

bool ThsLinker::AcquireThsWriteSession(std::string* error,
                                       std::uint32_t* win32Error) {
  if (thsWriteSession_.process) {
    const auto process = static_cast<HANDLE>(thsWriteSession_.process);
    if (WaitForSingleObject(process, 0) == WAIT_TIMEOUT &&
        ProcessIdentity("ths", process) == thsWriteSession_.creationTime) {
      const auto window = FindMainWindow(thsWriteSession_.pid);
      if (window) {
        thsWriteSession_.window = window;
        if (config_.writeSessionObserver) config_.writeSessionObserver("reuse");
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
  const auto process =
      OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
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
  if (config_.writeSessionObserver) config_.writeSessionObserver("open");
  return true;
}

bool ThsLinker::ExecuteThsAttempt(std::uint32_t timeoutMs,
                                  const std::string& code, std::string* error,
                                  std::uint32_t* win32Error) {
  if (deferredAllocations_.size() >= 32) {
    *error = "ths deferred command cleanup queue is full";
    return false;
  }
  if (!AcquireThsWriteSession(error, win32Error)) return false;
  const auto process = static_cast<HANDLE>(thsWriteSession_.process);
  if (dispatchIdentity_ && dispatchIdentity_ != thsWriteSession_.creationTime) {
    *error = "ths process changed before dispatch";
    return false;
  }
  dispatchIdentity_ = thsWriteSession_.creationTime;
  const auto window = static_cast<HWND>(thsWriteSession_.window);
  std::vector<unsigned char> payload{MarketPrefix(code)};
  payload.insert(payload.end(), code.begin(), code.end());
  payload.push_back(0);
  const auto remote = VirtualAllocEx(process, nullptr, payload.size(),
                                     MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (remote && config_.remoteAllocationObserver)
    config_.remoteAllocationObserver("allocate",
                                     reinterpret_cast<std::uintptr_t>(remote));
  SIZE_T written = 0;
  if (!remote ||
      !WriteProcessMemory(process, remote, payload.data(), payload.size(),
                          &written) ||
      written != payload.size()) {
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
  attemptedSend_ = true;
  SetLastError(ERROR_SUCCESS);
  if (!SendMessageTimeoutA(window, 1168, 0, reinterpret_cast<LPARAM>(remote),
                           SMTO_ABORTIFHUNG, timeoutMs, &ignored)) {
    *win32Error = GetLastError();
    *error = "ths command message timed out; cleanup deferred";
    deferredAllocations_.push_back(
        {process, remote, SteadyNow() + Ms(config_.timeoutGraceMs)});
    if (config_.writeSessionObserver) config_.writeSessionObserver("deferred");
    thsWriteSession_ = {};
    return false;
  }
  HANDLE cleanupProcess = nullptr;
  if (DuplicateHandle(GetCurrentProcess(), process, GetCurrentProcess(),
                      &cleanupProcess, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
    deferredAllocations_.push_back(
        {cleanupProcess, remote, SteadyNow() + Ms(config_.payloadGraceMs)});
  } else {
    deferredAllocations_.push_back(
        {process, remote, SteadyNow() + Ms(config_.payloadGraceMs)});
    thsWriteSession_ = {};
  }
  if (config_.writeSessionObserver) config_.writeSessionObserver("delayed");
  return true;
}

void ThsLinker::CleanupDeferredAllocations(TimePoint now) {
  for (auto at = deferredAllocations_.begin();
       at != deferredAllocations_.end();) {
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

}  // namespace onclaw_tdx_ths
