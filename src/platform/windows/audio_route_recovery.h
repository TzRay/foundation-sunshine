#pragma once
#include "audio_route_journal.h"
#include <sddl.h>
#include <userenv.h>
#include <vector>
#include <memory>
#include <functional>
#include <chrono>

namespace audio_route {
  struct CloseHandleDeleter {
    void operator()(HANDLE h) const { CloseHandle(h); }
  };
  using Handle = std::unique_ptr<void, CloseHandleDeleter>;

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

  template<class Launch, class Inspect>
  DWORD restore_as_parent(const BedRouteState &record, bool system, Launch launch, Inspect inspect) {
    if (!record.owner.pid && !record.pending.pid) return 0;
    const auto first = launch(L"--restore");
    if (first != owner_denied_exit || !system || !record.owner.pid) return first;
    const auto status = inspect(record.owner);
    if (status == OwnerStatus::live) return 0;
    if (status != OwnerStatus::ended) return owner_denied_exit;
    // The first helper has already rolled back an incomplete handoff. A
    // subsequent pending transaction or new committed lease invalidates this proof.
    const auto owner = record.owner;
    return launch(L"--restore-ended " + std::to_wstring(owner.pid) + L" " +
      std::to_wstring(owner.created) + L" " + std::to_wstring(owner.lease));
  }

  inline void recover_user_route(const std::filesystem::path &image, HANDLE system_user_token,
      std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5),
      const std::function<bool()> &cancelled = {}) {
    if (!std::filesystem::is_regular_file(image)) return;
    const auto record = system_user_token ?
      user_lease(system_user_token) :
      BedRouteJournal::read(HKEY_CURRENT_USER, BedRouteJournal::key);
    const auto result = restore_as_parent(record, system_user_token != nullptr, [&](const std::wstring &args) {
      if (cancelled && cancelled()) return DWORD(ERROR_OPERATION_ABORTED);
      if (std::chrono::steady_clock::now() >= deadline) return DWORD(ERROR_TIMEOUT);
      auto helper = launch_helper(image, system_user_token, args);
      for (;;) {
        const auto wait = WaitForSingleObject(helper.get(), 20);
        if (wait == WAIT_OBJECT_0) break;
        if (wait == WAIT_FAILED) return GetLastError();
        if (cancelled && cancelled()) return DWORD(ERROR_OPERATION_ABORTED);
        if (std::chrono::steady_clock::now() >= deadline) return DWORD(ERROR_TIMEOUT);
      }
      DWORD code = 0;
      return GetExitCodeProcess(helper.get(), &code) ? code : GetLastError();
    }, BedRouteJournal::status);
    if (result == owner_denied_exit)
      throw std::runtime_error("Audio route owner identity could not be verified; saved route retained");
    if (result) throw std::system_error(result, std::system_category(), "Restore user audio route");
  }
}
