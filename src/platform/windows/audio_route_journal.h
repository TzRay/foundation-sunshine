#pragma once
#include "audio_route_state.h"
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <atomic>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <system_error>

namespace audio_route {
  enum class OwnerStatus { live, ended, denied };
  inline constexpr DWORD owner_denied_exit = 23;

  class BedRouteJournal {
  public:
    static constexpr wchar_t key[] = L"Software\\Sunshine\\AudioRoute";
  private:
    HANDLE lock_ = INVALID_HANDLE_VALUE;

    static void check(LSTATUS error, const char *action) {
      if (error != ERROR_SUCCESS) throw std::system_error(error, std::system_category(), action);
    }
    static uint64_t creation(HANDLE process) {
      FILETIME created, exited, kernel, user;
      if (!GetProcessTimes(process, &created, &exited, &kernel, &user)) check(GetLastError(), "Audio route process time");
      return (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
    }
  public:
    static RouteOwner new_owner() {
      static std::atomic<uint64_t> sequence {0};
      return {GetCurrentProcessId(), creation(GetCurrentProcess()), ++sequence};
    }
    static OwnerStatus status(RouteOwner owner) {
      HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, owner.pid);
      if (!process) {
        const auto error = GetLastError();
        if (error == ERROR_INVALID_PARAMETER) return OwnerStatus::ended;
        if (error == ERROR_ACCESS_DENIED) return OwnerStatus::denied;
        check(error, "Query audio route owner");
      }
      FILETIME created {}, exited {}, kernel {}, user {};
      DWORD exit_code = 0;
      const auto ok = GetProcessTimes(process, &created, &exited, &kernel, &user) && GetExitCodeProcess(process, &exit_code);
      const auto error = GetLastError();
      CloseHandle(process);
      if (!ok && error == ERROR_ACCESS_DENIED) return OwnerStatus::denied;
      if (!ok) check(error, "Read audio route owner identity");
      const uint64_t stamp = (uint64_t(created.dwHighDateTime) << 32) | created.dwLowDateTime;
      return stamp != owner.created || exit_code != STILL_ACTIVE ? OwnerStatus::ended : OwnerStatus::live;
    }
    static bool exists() {
      DWORD size = 0;
      auto status = RegGetValueW(HKEY_CURRENT_USER, key, L"Lease", RRF_RT_REG_SZ, nullptr, nullptr, &size);
      if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return false;
      check(status, "Find user audio route lease");
      return true;
    }
    BedRouteJournal() {
      PWSTR path = nullptr;
      if (FAILED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path)))
        throw std::runtime_error("Audio route user directory unavailable");
      std::filesystem::path dir(path);
      CoTaskMemFree(path);
      dir /= L"Sunshine";
      std::filesystem::create_directories(dir);
      const auto file = CreateFileW((dir / L"audio-route.lock").c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (file == INVALID_HANDLE_VALUE) check(GetLastError(), "Open audio route lock");
      OVERLAPPED offset {};
      if (!LockFileEx(file, LOCKFILE_EXCLUSIVE_LOCK, 0, 1, 0, &offset)) {
        auto error = GetLastError(); CloseHandle(file); check(error, "Lock audio route");
      }
      lock_ = file;
    }
    BedRouteJournal(const BedRouteJournal &) = delete;
    ~BedRouteJournal() { CloseHandle(lock_); }

    static BedRouteState read(HKEY hive, const wchar_t *path) {
      // The parent reads a snapshot without holding the user's lock. A handoff
      // may grow or delete the value before the second registry call.
      DWORD bytes = 0;
      std::wstring data;
      for (;;) {
        const auto status = RegGetValueW(hive, path, L"Lease", RRF_RT_REG_SZ, nullptr,
          data.empty() ? nullptr : data.data(), &bytes);
        if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return {};
        if (status != ERROR_MORE_DATA) {
          check(status, "Read audio route lease");
          if (!data.empty()) return decode(data.c_str());
        }
        if (!bytes) throw std::runtime_error("Empty audio route lease");
        data.resize(bytes / sizeof(wchar_t));
      }
    }
    static BedRouteState decode(const std::wstring &data) {
      std::wistringstream input(data);
      const bool version2 = data.starts_with(L"v2 ");
      if (version2) input.ignore(3);
      BedRouteState record;
      input >> record.owner.pid >> record.owner.created >> record.owner.lease >> std::quoted(record.endpoint);
      for (auto &id : record.original) input >> std::quoted(id);
      for (auto &id : record.transitioning_from) input >> std::quoted(id);
      if (version2) {
        input >> record.pending.pid >> record.pending.created >> record.pending.lease >> std::quoted(record.target);
        for (auto &id : record.before) input >> std::quoted(id);
      }
      if (!input || (!record.owner.pid && !record.pending.pid) || (record.owner.pid && record.endpoint.empty()) ||
          (record.pending.pid && record.target.empty())) throw std::runtime_error("Invalid audio route lease");
      return record;
    }
    static std::wstring encode(const BedRouteState &record) {
      std::wostringstream out;
      out << L"v2 " << record.owner.pid << L' ' << record.owner.created << L' ' << record.owner.lease << L' ' << std::quoted(record.endpoint);
      for (const auto &id : record.original) out << L' ' << std::quoted(id);
      for (const auto &id : record.transitioning_from) out << L' ' << std::quoted(id);
      out << L' ' << record.pending.pid << L' ' << record.pending.created << L' ' << record.pending.lease << L' ' << std::quoted(record.target);
      for (const auto &id : record.before) out << L' ' << std::quoted(id);
      return out.str();
    }
    BedRouteState load() const { return read(HKEY_CURRENT_USER, key); }
    void save(const BedRouteState &record) const {
      if (!record.owner.pid && !record.pending.pid) {
        auto result = RegDeleteKeyValueW(HKEY_CURRENT_USER, key, L"Lease");
        if (result != ERROR_FILE_NOT_FOUND && result != ERROR_PATH_NOT_FOUND) check(result, "Release audio route lease");
        return;
      }
      const auto data = encode(record);
      check(RegSetKeyValueW(HKEY_CURRENT_USER, key, L"Lease", REG_SZ, data.c_str(),
        static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t))), "Save audio route lease");
    }
  };
}
