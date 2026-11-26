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
  class BedRouteJournal {
    static constexpr wchar_t key[] = L"Software\\Sunshine\\AudioRoute";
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
    static bool owner_ended(RouteOwner owner) {
      HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, owner.pid);
      if (!process) return GetLastError() == ERROR_INVALID_PARAMETER;
      bool ended = WaitForSingleObject(process, 0) == WAIT_OBJECT_0;
      try {
        if (!ended) ended = creation(process) != owner.created;
      } catch (...) { CloseHandle(process); throw; }
      CloseHandle(process);
      return ended;
    }
    static bool exists() {
      DWORD size = 0;
      return RegGetValueW(HKEY_CURRENT_USER, key, L"Lease", RRF_RT_REG_SZ, nullptr, nullptr, &size) == ERROR_SUCCESS;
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

    BedRouteState load() const {
      DWORD bytes = 0;
      auto status = RegGetValueW(HKEY_CURRENT_USER, key, L"Lease", RRF_RT_REG_SZ, nullptr, nullptr, &bytes);
      if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) return {};
      check(status, "Read audio route lease size");
      std::wstring data(bytes / sizeof(wchar_t), L'\0');
      check(RegGetValueW(HKEY_CURRENT_USER, key, L"Lease", RRF_RT_REG_SZ, nullptr, data.data(), &bytes), "Read audio route lease");
      std::wistringstream input(data);
      BedRouteState record;
      input >> record.owner.pid >> record.owner.created >> record.owner.lease >> std::quoted(record.endpoint);
      for (auto &id : record.original) input >> std::quoted(id);
      for (auto &id : record.transitioning_from) input >> std::quoted(id);
      if (!input || !record.owner.pid || record.endpoint.empty()) throw std::runtime_error("Invalid audio route lease");
      return record;
    }
    void save(const BedRouteState &record) const {
      if (!record.owner.pid) {
        auto result = RegDeleteKeyValueW(HKEY_CURRENT_USER, key, L"Lease");
        if (result != ERROR_FILE_NOT_FOUND) check(result, "Release audio route lease");
        return;
      }
      std::wostringstream out;
      out << record.owner.pid << L' ' << record.owner.created << L' ' << record.owner.lease << L' ' << std::quoted(record.endpoint);
      for (const auto &id : record.original) out << L' ' << std::quoted(id);
      for (const auto &id : record.transitioning_from) out << L' ' << std::quoted(id);
      auto data = out.str();
      check(RegSetKeyValueW(HKEY_CURRENT_USER, key, L"Lease", REG_SZ, data.c_str(),
        static_cast<DWORD>((data.size() + 1) * sizeof(wchar_t))), "Save audio route lease");
    }
  };
}
