#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>

#include "linker.h"

namespace onclaw_tdx_ths {
namespace {

std::vector<std::string> Split(const std::string& value, char delimiter) {
  std::vector<std::string> result;
  std::stringstream stream(value);
  std::string part;
  while (std::getline(stream, part, delimiter)) {
    if (!part.empty()) result.push_back(part);
  }
  return result;
}

}  // namespace

bool Linker::ScanSlice() {
  auto job = std::atomic_load(&job_);
  if (!job || job->done) return false;
  try {
    if (Resolve(*job)) job->done = true;
  } catch (...) {
    job->result = {};
    job->done = true;
  }
  return true;
}

bool Linker::Resolve(Scan& session) {
  const auto base = session.base;
  const auto size = session.size;
  auto rawProcess = session.process.get();
  const auto& config = endpoint_;
  if (!session.started) {
    session.started = true;
    session.startedAt = TickNow();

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

    if (!session.scanPattern.empty() &&
        ReadMemory(rawProcess, base, headers.data(), headers.size())) {
      if (headers.size() >= sizeof(IMAGE_DOS_HEADER)) {
        const auto* dos =
            reinterpret_cast<const IMAGE_DOS_HEADER*>(headers.data());
        const auto ntAt = static_cast<std::size_t>(dos->e_lfanew);
        if (dos->e_magic == IMAGE_DOS_SIGNATURE &&
            ntAt + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) <=
                headers.size()) {
          const auto signature =
              *reinterpret_cast<const DWORD*>(headers.data() + ntAt);
          const auto* file = reinterpret_cast<const IMAGE_FILE_HEADER*>(
              headers.data() + ntAt + sizeof(DWORD));
          const auto sectionAt = ntAt + sizeof(DWORD) +
                                 sizeof(IMAGE_FILE_HEADER) +
                                 file->SizeOfOptionalHeader;
          if (signature == IMAGE_NT_SIGNATURE &&
              sectionAt +
                      file->NumberOfSections * sizeof(IMAGE_SECTION_HEADER) <=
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

    if (!session.scanSections.empty()) return false;
  }
  const auto& pattern = session.scanPattern;
  const auto scanBlock = [&](std::uintptr_t blockBase,
                             const std::vector<std::uint8_t>& data) {
    for (std::size_t at = 0;
         !pattern.empty() && at + pattern.size() <= data.size(); ++at) {
      bool match = true;
      for (std::size_t i = 0; i < pattern.size(); ++i) {
        if (pattern[i] >= 0 && data[at + i] != pattern[i]) {
          match = false;
          break;
        }
      }
      if (!match) continue;
      const auto immediate = at + operand_;
      if (immediate + 4 <= data.size()) {
        std::uint32_t address = 0;
        std::memcpy(&address, data.data() + immediate, 4);
        if (address < static_cast<std::uint32_t>(base) ||
            address - static_cast<std::uint32_t>(base) >= size)
          continue;

        Address candidate;
        candidate.offset = address - static_cast<std::uint32_t>(base);
        std::string code;
        if (candidate.offset &&
            ReadCode(rawProcess, base, candidate, code) == ReadStatus::Ok) {
          candidate.signatureRva = blockBase + at - base;
          candidate.signature.assign(data.begin() + at,
                                     data.begin() + at + pattern.size());
          session.result = std::move(candidate);
          return true;
        }
      }
    }
    return false;
  };

  // The recovery loop paces all targets together. Overlap only the signature.
  constexpr std::size_t chunk = 64 * 1024;
  while (session.scanSectionIndex < session.scanSections.size()) {
    const auto& section = session.scanSections[session.scanSectionIndex];
    if (session.scanOffset >= section.size) {
      ++session.scanSectionIndex;
      session.scanOffset = 0;
      continue;
    }
    const auto block = base + section.rva + session.scanOffset;
    std::vector<std::uint8_t> bytes(
        (std::min)(chunk, section.size - session.scanOffset));
    if (ReadMemory(rawProcess, block, bytes.data(), bytes.size()) &&
        scanBlock(block, bytes))
      return true;
    session.scanOffset +=
        bytes.size() == chunk ? chunk - pattern.size() + 1 : bytes.size();
    return false;
  }
  for (auto offset : config.fallbacks) {
    Address candidate{offset, true};
    std::string code;
    if (offset && offset < size &&
        ReadCode(rawProcess, base, candidate, code) == ReadStatus::Ok) {
      session.result = candidate;
      break;
    }
  }
  return true;
}
}  // namespace onclaw_tdx_ths
