#include "linker.h"

#include <windows.h>

#include <tlhelp32.h>

#include <algorithm>
#include <chrono>
#include <filesystem>

namespace onclaw_tdx_ths {
namespace {
using Clock = std::chrono::steady_clock;
using Ms = std::chrono::milliseconds;

std::uint64_t ProcessCreationTime(HANDLE process) {
  FILETIME created{}, exited{}, kernel{}, user{};
  if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) return 0;
  ULARGE_INTEGER value{};
  value.LowPart = created.dwLowDateTime;
  value.HighPart = created.dwHighDateTime;
  return value.QuadPart;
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

std::shared_ptr<void> OpenReader(DWORD pid) {
  auto handle = OpenProcess(
      PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE,
      pid);
  if (!handle) return {};
  return {handle, CloseHandle};
}
}  // namespace
std::wstring Runtime::LinkedTdxHome() {
  DWORD pid;
  std::uint64_t identity;
  {
    std::lock_guard lock(mutex_);
    if (!state_.initialized || !state_.tdx.available) return {};
    pid = state_.tdx.pid;
    identity = tdxCommands_.identity;
  }
  // A recycled PID must never redirect file operations to a different client.
  DWORD here, there;
  if (!pid || !identity || !ProcessIdToSessionId(pid, &there) ||
      !ProcessIdToSessionId(GetCurrentProcessId(), &here) || here != there)
    return {};
  auto handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid);
  if (!handle) return {};
  std::shared_ptr<void> process(handle, CloseHandle);
  wchar_t image[32768];
  DWORD size = 32768;
  if (ProcessCreationTime(process.get()) != identity ||
      WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT ||
      !QueryFullProcessImageNameW(process.get(), 0, image, &size))
    return {};
  return std::filesystem::path(image).parent_path().wstring();
}

std::uint32_t Linker::FindProcess(const std::vector<std::string>& names) {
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

std::string Linker::Digits(const char* data, std::size_t size, bool fromEnd,
                           bool allowThsLeadingZero) {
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

TimePoint Linker::SteadyNow() const {
  return config_.steadyNow ? config_.steadyNow() : Clock::now();
}

std::uint64_t Linker::TickNow() const {
  return config_.tickNow ? config_.tickNow() : GetTickCount64();
}

std::uint64_t Linker::ProcessIdentity(const std::string& target,
                                      void* rawProcess) const {
  const auto actual = ProcessCreationTime(static_cast<HANDLE>(rawProcess));
  return config_.processIdentity ? config_.processIdentity(target, actual)
                                 : actual;
}

bool Linker::ReadMemory(void* process, std::uintptr_t address, void* buffer,
                        std::size_t size) {
  std::size_t read = 0;
  if (config_.memoryReader)
    return config_.memoryReader(Name(), address, buffer, size, &read) &&
           read == size;
  return ReadProcessMemory(process, reinterpret_cast<const void*>(address),
                           buffer, size, &read) &&
         read == size;
}

Linker::ReadStatus Linker::ReadCode(void* process, std::uintptr_t base,
                                    const Address& address, std::string& code) {
  if (config_.readObserver) config_.readObserver(Name());
  auto source = base + address.offset;
  const bool direct = address.fallback ? endpoint_.directRead : direct_;
  if (!direct) {
    std::uint32_t pointer = 0;
    if (!ReadMemory(process, source, &pointer, sizeof pointer))
      return ReadStatus::AddressUnreadable;
    if (!pointer) return ReadStatus::NullPointer;
    source = pointer;
  }
  char buffer[16]{};
  if (!ReadMemory(process, source, buffer, sizeof buffer))
    return direct ? ReadStatus::AddressUnreadable
                  : ReadStatus::BufferUnreadable;
  code = Decode(buffer, sizeof buffer);
  return code.empty() ? ReadStatus::InvalidContent : ReadStatus::Ok;
}

void Linker::Reset(const char* error, bool changed) {
  std::atomic_store(&job_, std::shared_ptr<Scan>{});
  process_.reset();
  address_ = {};
  failures_ = stable_ = evidenceFailures_ = 0;
  const auto last = state_.lastScanAt;
  state_ = EndpointState{Name()};
  state_.health = "unavailable";
  state_.lastError = error;
  if (changed) {
    retiring_.reset();
    identity_ = 0;
    scanDelay_ = 0;
    scanAt_ = discoverAt_ = {};
  } else
    state_.lastScanAt = last;
}

bool Linker::Discover(TimePoint now) {
  // During backoff only wait on the old handle, never read through it.
  if (retiring_ && WaitForSingleObject(retiring_.get(), 0) == WAIT_OBJECT_0)
    Reset("target process exited", true);
  if (now < discoverAt_) return false;
  retiring_.reset();
  discoveryDelay_ = discoveryDelay_ ? (std::min)(discoveryDelay_ * 2,
                                                 config_.discoveryRetryMaxMs)
                                    : config_.discoveryRetryMinMs;
  discoverAt_ = now + Ms(discoveryDelay_);
  if (config_.discoveryObserver) config_.discoveryObserver(Name(), "process");
  const auto pid = FindProcess(endpoint_.processes);
  if (!pid) {
    Reset("target process not found", false);
    return false;
  }
  auto handle = OpenReader(pid);
  const auto id = handle ? ProcessIdentity(Name(), handle.get()) : 0;
  if (!id) {
    Reset("failed to open target process", false);
    return false;
  }
  if (config_.discoveryObserver) config_.discoveryObserver(Name(), "module");
  DWORD size = 0;
  const auto base = FindModule(pid, endpoint_.moduleName, &size);
  if (!base || !size || WaitForSingleObject(handle.get(), 0) != WAIT_TIMEOUT) {
    Reset("target module not found", false);
    return false;
  }
  if (identity_ && id != identity_) Reset("target process changed", true);
  identity_ = id;
  process_ = std::move(handle);
  state_.pid = pid;
  discoveryDelay_ = 0;
  discoverAt_ = {};
  base_ = base;
  size_ = size;
  // Reuse only a verified signature at the original relative address.
  if (history_.offset && history_.offset < size &&
      !history_.signature.empty()) {
    address_ = history_;
    if (!EvidenceValid()) address_ = {};
  }
  return true;
}

bool Linker::EvidenceValid() {
  if (address_.signature.empty()) return true;
  std::vector<std::uint8_t> current(address_.signature.size());
  return address_.signatureRva + current.size() <= size_ &&
         ReadMemory(process_.get(), base_ + address_.signatureRva,
                    current.data(), current.size()) &&
         current == address_.signature;
}

void Linker::Backoff(TimePoint now) {
  scanDelay_ = scanDelay_ ? (std::min)(scanDelay_ * 2, config_.scanRetryMaxMs)
                          : config_.scanRetryMs;
  scanAt_ = now + Ms(scanDelay_);
  discoverAt_ = scanAt_;
  history_ = {};
  retiring_ = std::move(process_);
  Reset("address resolution failed; session reset", false);
}

EndpointState Linker::Poll() {
  if (config_.pollObserver) config_.pollObserver(Name());
  const auto now = SteadyNow();
  if (process_ && (WaitForSingleObject(process_.get(), 0) != WAIT_TIMEOUT ||
                   (config_.processIdentity &&
                    ProcessIdentity(Name(), process_.get()) != identity_))) {
    Reset("target process exited", true);
    return state_;
  }
  if (!process_ && !Discover(now)) return state_;
  if (!address_.offset) {
    auto job = std::atomic_load(&job_);
    if (!job) {
      if (now < scanAt_) return state_;
      job = std::make_shared<Scan>();
      job->process = process_;
      job->base = base_;
      job->size = size_;
      std::atomic_store(&job_, job);
      state_.health = "initializing";
      state_.lastError = "target address resolution in progress";
      return state_;
    }
    if (auto stamp = job->startedAt.load()) state_.lastScanAt = stamp;
    if (!job->done) return state_;
    std::atomic_store(&job_, std::shared_ptr<Scan>{});
    if (!job->result.offset) {
      Backoff(now);
      return state_;
    }
    address_ = job->result;
    history_ = address_;
    verifyAt_ = now + Ms(30000);
    scanAt_ = now + Ms(config_.scanRetryMs);
  }
  state_.lastOffset = address_.offset;
  state_.usingFallback = address_.fallback;
  state_.directRead = address_.fallback ? endpoint_.directRead : direct_;
  std::string code;
  auto status = ReadCode(process_.get(), base_, address_, code);
  bool check = checkEvidence_.exchange(false) || now >= verifyAt_;
  if (status == ReadStatus::AddressUnreadable ||
      status == ReadStatus::BufferUnreadable) {
    if (failures_ < 4) ++failures_;
  } else {
    failures_ = 0;
  }
  if (failures_ == 3 ||
      (failures_ == 4 && status == ReadStatus::AddressUnreadable)) {
    check = true;
    auto refreshed = OpenReader(state_.pid);
    if (!refreshed) {
      Backoff(now);
      return state_;
    }
    if (ProcessIdentity(Name(), refreshed.get()) != identity_) {
      Reset("target process identity changed", true);
      return state_;
    }
    process_ = std::move(refreshed);
    status = ReadCode(process_.get(), base_, address_, code);
    if (status == ReadStatus::AddressUnreadable) {
      Backoff(now);
      return state_;
    }
  }
  if (check) {
    verifyAt_ = now + Ms(30000);
    if (!EvidenceValid()) {
      verifyAt_ = now;
      state_.available = false;
      state_.health = "unavailable";
      state_.lastError = "address signature verification failed";
      if (++evidenceFailures_ >= 3) Backoff(now);
      return state_;
    }
    evidenceFailures_ = 0;
  }
  state_.available = status == ReadStatus::Ok;
  if (state_.available) {
    failures_ = 0;
    if (stable_ < 10 && ++stable_ == 10) scanDelay_ = 0;
    state_.code = std::move(code);
    state_.health = address_.fallback ? "degraded" : "ready";
    state_.updatedAt = TickNow();
    state_.lastError.clear();
  } else {
    stable_ = 0;
    state_.health = "unavailable";
    switch (status) {
      case ReadStatus::InvalidContent:
        state_.lastError = "no valid stock code";
        break;
      case ReadStatus::NullPointer:
        state_.lastError = "empty target pointer";
        break;
      case ReadStatus::BufferUnreadable:
        state_.lastError = "target buffer unreadable";
        break;
      default:
        state_.lastError = "target address unreadable";
        break;
    }
  }
  return state_;
}
}  // namespace onclaw_tdx_ths
