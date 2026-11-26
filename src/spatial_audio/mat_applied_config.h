#pragma once
#include <windows.h>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <optional>
#include <sstream>
#include <system_error>

namespace spatial_audio {
  struct AppliedMatConfig {
    bool enabled;
    std::string mode, sink;
  };
  // The manager can start after the user has saved pending changes. Publish the
  // parsed settings for this host incarnation, independently of sunshine.conf.
  class MatConfigPublication {
    HANDLE file_ = INVALID_HANDLE_VALUE;
    static std::filesystem::path path(std::filesystem::path config, DWORD pid, uint64_t created) {
      config += L".mat-" + std::to_wstring(pid) + L"-" + std::to_wstring(created);
      return config;
    }
  public:
    MatConfigPublication() = default;
    MatConfigPublication(const MatConfigPublication &) = delete;
    ~MatConfigPublication() { if (file_ != INVALID_HANDLE_VALUE) CloseHandle(file_); }

    void publish(const std::filesystem::path &config, DWORD pid, uint64_t created, const AppliedMatConfig &active) {
      std::ostringstream out;
      out << active.enabled << ' ' << std::quoted(active.mode) << ' ' << std::quoted(active.sink) << '\n';
      auto data = out.str();
      file_ = CreateFileW(path(config, pid, created).c_str(), GENERIC_WRITE | DELETE,
        FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
      if (file_ == INVALID_HANDLE_VALUE) throw std::system_error(GetLastError(), std::system_category(), "Publish applied MAT settings");
      DWORD wrote = 0;
      if (!WriteFile(file_, data.data(), static_cast<DWORD>(data.size()), &wrote, nullptr) || wrote != data.size())
        throw std::runtime_error("Could not write applied MAT settings");
    }
    static std::optional<AppliedMatConfig> read(const std::filesystem::path &config, DWORD pid, uint64_t created) {
      if (!pid || !created) return {};
      auto file = CreateFileW(path(config, pid, created).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (file == INVALID_HANDLE_VALUE) {
        const auto error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) return {};
        throw std::system_error(error, std::system_category(), "Read applied MAT settings");
      }
      struct Close { HANDLE file; ~Close() { CloseHandle(file); } } close {file};
      // A Windows endpoint name fits in a 32K UTF-16 string.
      LARGE_INTEGER size {};
      if (!GetFileSizeEx(file, &size) || size.QuadPart < 0 || size.QuadPart > 4 * 32768 + 128)
        throw std::runtime_error("Invalid applied MAT settings size");
      std::string data(static_cast<size_t>(size.QuadPart), '\0');
      DWORD got = 0;
      if (!ReadFile(file, data.data(), static_cast<DWORD>(data.size()), &got, nullptr))
        throw std::system_error(GetLastError(), std::system_category(), "Read applied MAT settings");
      if (!got || got != data.size() || data.back() != '\n') return {};
      std::istringstream in(data);
      AppliedMatConfig active {};
      if (!(in >> active.enabled >> std::quoted(active.mode) >> std::quoted(active.sink)))
        throw std::runtime_error("Invalid applied MAT settings");
      return active;
    }
  };
}
