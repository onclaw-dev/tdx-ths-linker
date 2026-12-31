#pragma once
#include <string_view>

#include "linker_runtime.h"
namespace onclaw_tdx_ths {
using TimePoint = std::chrono::steady_clock::time_point;

// Only the reader owns the live session. The recovery worker gets a separate
// cursor and a shared lease on the original process handle.
class Linker {
 public:
  Linker(const RuntimeConfig& cfg, const EndpointConfig& endpoint,
         unsigned operand, bool direct)
      : config_(cfg),
        endpoint_(endpoint),
        operand_(operand),
        direct_(direct),
        state_{endpoint.name} {}
  virtual ~Linker() = default;
  const std::string& Name() const { return endpoint_.name; }
  std::uint64_t Identity() const { return identity_; }
  EndpointState Poll();
  bool ScanSlice();
  bool NeedsScan() const {
    auto job = std::atomic_load(&job_);
    return job && !job->done;
  }
  virtual bool Dispatch(const std::string&, std::string*, std::uint32_t*,
                        std::uint64_t&) = 0;
  virtual TimePoint NextCleanup() const { return TimePoint::max(); }
  virtual void Cleanup() {}
  void CheckEvidence() { checkEvidence_ = true; }

 protected:
  const RuntimeConfig& config_;
  static std::uint32_t FindProcess(const std::vector<std::string>& names);
  std::uint64_t ProcessIdentity(const std::string&, void*) const;
  TimePoint SteadyNow() const;
  static std::string Digits(const char*, std::size_t, bool, bool);
  virtual std::string Decode(const char*, std::size_t) const = 0;

 private:
  struct Address {
    std::uint32_t offset = 0;
    bool fallback = false;
    std::uintptr_t signatureRva = 0;
    std::vector<std::uint8_t> signature;
  };
  struct Scan {
    std::shared_ptr<void> process;
    std::uintptr_t base = 0;
    std::uint32_t size = 0;
    std::atomic<bool> done{false};
    Address result;
    bool started = false;
    std::atomic<std::uint64_t> startedAt{0};
    std::vector<int> scanPattern;
    struct ScanSection {
      std::uint32_t rva = 0;
      std::uint32_t size = 0;
    };
    std::vector<ScanSection> scanSections;
    std::size_t scanSectionIndex = 0;
    std::size_t scanOffset = 0;
  };

  enum class ReadStatus {
    Ok,
    InvalidContent,
    NullPointer,
    BufferUnreadable,
    AddressUnreadable
  };
  ReadStatus ReadCode(void*, std::uintptr_t, const Address&, std::string&);
  bool ReadMemory(void*, std::uintptr_t, void*, std::size_t);
  bool Resolve(Scan&);
  bool Discover(TimePoint);
  void Reset(const char*, bool);
  bool EvidenceValid();
  void Backoff(TimePoint);
  std::uint64_t TickNow() const;
  const EndpointConfig& endpoint_;
  const unsigned operand_;
  const bool direct_;
  EndpointState state_;
  std::shared_ptr<void> process_;
  std::shared_ptr<void> retiring_;
  std::uint64_t identity_ = 0;
  std::uintptr_t base_ = 0;
  std::uint32_t size_ = 0;
  Address address_, history_;
  std::shared_ptr<Scan> job_;
  std::atomic<bool> checkEvidence_{false};
  TimePoint discoverAt_{}, scanAt_{}, verifyAt_{};
  std::uint32_t discoveryDelay_ = 0, scanDelay_ = 0;
  unsigned failures_ = 0, stable_ = 0;
  unsigned evidenceFailures_ = 0;
};

class TdxLinker final : public Linker {
 public:
  static std::optional<std::uint32_t> StockMessage(std::string_view code);
  explicit TdxLinker(const RuntimeConfig& c) : Linker(c, c.tdx, 1, true) {}
  bool Dispatch(const std::string&, std::string*, std::uint32_t*,
                std::uint64_t&) override;

 private:
  std::string Decode(const char* data, std::size_t size) const override {
    return Digits(data, size, true, false);
  }
};
class ThsLinker final : public Linker {
 public:
  explicit ThsLinker(const RuntimeConfig& c) : Linker(c, c.ths, 2, false) {}
  ~ThsLinker() override;
  static bool IsShanghaiIndex(std::string_view code);
  bool Dispatch(const std::string&, std::string*, std::uint32_t*,
                std::uint64_t&) override;
  TimePoint NextCleanup() const override;
  void Cleanup() override;

 private:
  std::string Decode(const char* data, std::size_t size) const override {
    if (size >= 8 && data[0] == 0x10 && data[7] == '\0' &&
        IsShanghaiIndex(std::string_view(data + 1, 6)))
      return std::string(data + 1, 6);
    return Digits(data, size, false, true);
  }
  struct WriteSession {
    void* process = nullptr;
    void* window = nullptr;
    std::uint32_t pid = 0;
    std::uint64_t creationTime = 0;
  };
  struct DeferredAllocation {
    void* process = nullptr;
    void* address = nullptr;
    TimePoint releaseAt{};
  };

  void ResetWriteSession();
  void* FindMainWindow(std::uint32_t);
  bool AcquireThsWriteSession(std::string*, std::uint32_t*);
  bool ExecuteThsAttempt(std::uint32_t, const std::string&, std::string*,
                         std::uint32_t*);
  void CleanupDeferredAllocations(TimePoint);
  WriteSession thsWriteSession_;
  std::deque<DeferredAllocation> deferredAllocations_;
  bool attemptedSend_ = false;
  std::uint64_t dispatchIdentity_ = 0;
};
}  // namespace onclaw_tdx_ths
