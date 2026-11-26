#pragma once
#include "audio_route_journal.h"
#include <sddl.h>
#include <userenv.h>
#include <vector>
#include <memory>
#include <optional>
#include <functional>
#include <chrono>

namespace audio_route {
  struct CloseHandleDeleter {
    void operator()(HANDLE h) const { CloseHandle(h); }
  };
  using Handle = std::unique_ptr<void, CloseHandleDeleter>;

  // Disengaged means use the existing process backend for the entire stream.
  // An engaged null handle runs the helper under the interactive host's token.
  template<class Query>
  std::optional<Handle> session_helper_user(bool installed, bool system, Query query) {
    if (!installed) return std::nullopt;
    if (!system) return Handle {};
    bool no_user = false;
    Handle token(query(no_user));
    if (!token) {
      if (no_user) return std::nullopt;
      throw std::runtime_error("Cannot query the signed-in user's audio route token");
    }
    return token;
  }

  // A null token runs the helper as the caller. SYSTEM always supplies the
  // exact session token used to inspect the user's hive.
  inline Handle launch_helper(const std::filesystem::path &image, HANDLE token, const std::wstring &args) {
    auto cmd = L"\"" + image.wstring() + L"\" " + args;
    STARTUPINFOW startup {sizeof(startup)};
    PROCESS_INFORMATION info {};
    BOOL started;
    if (token) {
      void *environment = nullptr;
      if (!CreateEnvironmentBlock(&environment, token, FALSE))
        throw std::system_error(GetLastError(), std::system_category(), "Audio route user environment");
      startup.lpDesktop = const_cast<wchar_t *>(L"winsta0\\default");
      started = CreateProcessAsUserW(token, image.c_str(), cmd.data(), nullptr, nullptr, FALSE,
        CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW, environment, image.parent_path().c_str(), &startup, &info);
      const auto error = GetLastError();
      DestroyEnvironmentBlock(environment);
      if (!started) throw std::system_error(error, std::system_category(), "Start user audio route helper");
    } else {
      started = CreateProcessW(image.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
        nullptr, image.parent_path().c_str(), &startup, &info);
      if (!started) throw std::system_error(GetLastError(), std::system_category(), "Start audio route helper");
    }
    CloseHandle(info.hThread);
    return Handle(info.hProcess);
  }

  inline BedRouteState user_lease(HANDLE token) {
    DWORD bytes = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &bytes);
    std::vector<BYTE> user(bytes);
    LPWSTR sid = nullptr;
    if (!GetTokenInformation(token, TokenUser, user.data(), bytes, &bytes) ||
        !ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(user.data())->User.Sid, &sid))
      throw std::system_error(GetLastError(), std::system_category(), "Identify audio route user");
    HKEY hive = nullptr;
    const auto opened = RegOpenKeyExW(HKEY_USERS, sid, 0, KEY_QUERY_VALUE, &hive);
    LocalFree(sid);
    if (opened != ERROR_SUCCESS)
      throw std::system_error(opened, std::system_category(), "Open signed-in audio route profile");
    struct Close { HKEY key; ~Close() { RegCloseKey(key); } } close {hive};
    return BedRouteJournal::read(hive, BedRouteJournal::key);
  }

  template<class Read, class Launch, class Inspect>
  DWORD restore_as_parent(Read read, bool system, Launch launch, Inspect inspect) {
    const auto record = read();
    if (!record.owner.pid && !record.pending.pid) return 0;
    const auto first = launch(L"--restore");
    if (first != owner_denied_exit || !system) return first;
    // The first helper took the user lock and may have rolled back a
    // handoff. Another helper can also have committed a different owner.
    const auto current = read();
    if (!current.owner.pid) return current.pending.pid ? owner_denied_exit : 0;
    const auto status = inspect(current.owner);
    if (status == OwnerStatus::live) return 0;
    if (status != OwnerStatus::ended) return owner_denied_exit;
    // The first helper has already rolled back an incomplete handoff. A
    // subsequent pending transaction or new committed lease invalidates this proof.
    const auto owner = current.owner;
    return launch(L"--restore-ended " + std::to_wstring(owner.pid) + L" " +
      std::to_wstring(owner.created) + L" " + std::to_wstring(owner.lease));
  }

  inline void check_restore_exit(DWORD result) {
    if (result == owner_denied_exit)
      throw std::runtime_error("Audio route owner identity could not be verified; saved route retained");
    if (result) throw std::runtime_error("Restore user audio route helper exited with code " + std::to_string(result));
  }

  inline void recover_user_route(const std::filesystem::path &image, HANDLE system_user_token,
      std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5),
      const std::function<bool()> &cancelled = {}) {
    if (!std::filesystem::is_regular_file(image)) return;
    const auto read = [&] {
      return system_user_token ? user_lease(system_user_token) :
        BedRouteJournal::read(HKEY_CURRENT_USER, BedRouteJournal::key);
    };
    const auto result = restore_as_parent(read, system_user_token != nullptr, [&](const std::wstring &args) {
      if (cancelled && cancelled()) throw std::system_error(ERROR_OPERATION_ABORTED, std::system_category(), "Restore user audio route");
      if (std::chrono::steady_clock::now() >= deadline) throw std::system_error(ERROR_TIMEOUT, std::system_category(), "Restore user audio route");
      auto helper = launch_helper(image, system_user_token, args);
      for (;;) {
        const auto wait = WaitForSingleObject(helper.get(), 20);
        if (wait == WAIT_OBJECT_0) break;
        if (wait == WAIT_FAILED) throw std::system_error(GetLastError(), std::system_category(), "Wait for audio route helper");
        if (cancelled && cancelled()) throw std::system_error(ERROR_OPERATION_ABORTED, std::system_category(), "Restore user audio route");
        if (std::chrono::steady_clock::now() >= deadline) throw std::system_error(ERROR_TIMEOUT, std::system_category(), "Restore user audio route");
      }
      DWORD code = 0;
      if (!GetExitCodeProcess(helper.get(), &code)) throw std::system_error(GetLastError(), std::system_category(), "Read audio route helper exit");
      return code;
    }, BedRouteJournal::status);
    check_restore_exit(result);
  }
}
