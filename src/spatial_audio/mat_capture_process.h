#pragma once
#include "encoded_audio_source.h"
#include "mat_installation.h"
#include "mat_capture_identity.h"
#include "mat_desktop_endpoint.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <shellapi.h>
#include <stdexcept>
#include <thread>
#include <vector>
#include <wtsapi32.h>

namespace spatial_audio {
  inline constexpr wchar_t mat_capture_stop_sddl[] = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x100000;;;AU)";
  // Observes one launch made by the host startup path. Waiters never launch a child.
  struct MatCaptureLaunch {
    std::mutex mutex;
    std::condition_variable changed;
    ULONG last_generation = 0;
    HANDLE stop = nullptr, process = nullptr;
    HANDLE objects_active = nullptr;
    std::shared_ptr<MatDesktopEndpoint> desktop;
    std::string error;
    MatEncoderFailure encoder_failure = MatEncoderFailure::none;
    ~MatCaptureLaunch() {
      if (process) CloseHandle(process);
      if (stop) CloseHandle(stop);
      if (objects_active) CloseHandle(objects_active);
    }
    struct Failure {
      std::string message;
      MatEncoderFailure encoder = MatEncoderFailure::none;
    };
    void finish_launch(HANDLE child, DWORD code) {
      std::lock_guard lock(mutex);
      process = child;
      if (!child) {
        if (code == ERROR_CANCELLED) {
          error = "MAT authorization was cancelled. Restart Sunshine and approve the capture request to retry.";
        } else if (code == ERROR_ELEVATION_REQUIRED) {
          error = "MAT capture requires the Sunshine service or elevation of the same Windows account.";
        } else {
          error = "MAT capture could not start (Windows error " + std::to_string(code) + "). Restart Sunshine to retry.";
        }
        desktop.reset();
      }
      changed.notify_all();
    }
    Failure failure_locked() {
      if (!error.empty()) return {error, encoder_failure};
      if (process && WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
        DWORD code = 1;
        if (!GetExitCodeProcess(process, &code))
          error = "MAT capture exit status unavailable (Windows error " + std::to_string(GetLastError()) + ").";
        else if (code == 8) error = "MAT capture must run under the host Windows account and session.";
        else if (code == 4) error = "MAT cannot identify a single Windows audio engine on this setup.";
        else if (code == 3) error = "This Windows audio engine or Dolby Access version is not supported for MAT.";
        else error = "MAT capture stopped (code " + std::to_string(code) + ").";
        if (desktop) {
          try {
            last_generation = desktop->last_requested();
            const auto detail = desktop->reported_error();
            if (!detail.empty()) error += " " + detail;
          } catch (const std::exception &e) { error += " " + std::string(e.what()); }
        }
        if (code != 3) error += " Restart Sunshine after signing in to start desktop MAT capture again.";
        CloseHandle(process);
        process = nullptr;
        desktop.reset();
        if (code == 3) encoder_failure = MatEncoderFailure::incompatible;
        return {error, encoder_failure};
      }
      return {};
    }
    Failure failure() {
      std::lock_guard lock(mutex);
      return failure_locked();
    }
    Failure await_launch(std::chrono::steady_clock::time_point deadline, const std::function<bool()> &cancelled) {
      std::unique_lock lock(mutex);
      for (;;) {
        if (cancelled && cancelled()) throw std::runtime_error("Desktop MAT preparation cancelled");
        if (process || !error.empty()) return failure_locked();
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) throw std::runtime_error("Desktop MAT capture is waiting for Windows startup authorization. Complete authorization and reconnect.");
        changed.wait_until(lock, (std::min)(deadline, now + std::chrono::milliseconds(20)));
      }
    }
  };
  class MatCaptureProcess {
    using State = MatCaptureLaunch;
    std::atomic<std::shared_ptr<State>> state_;
    std::mutex start_mutex_;

    static std::wstring
    session_user() {
      HANDLE token = nullptr;
      if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
      auto sid = [](HANDLE token) {
        DWORD size = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &size);
        std::vector<BYTE> buffer(size);
        LPWSTR text = nullptr;
        std::wstring result;
        if (size && GetTokenInformation(token, TokenUser, buffer.data(), size, &size) &&
            ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buffer.data())->User.Sid, &text)) {
          result = text;
          LocalFree(text);
        }
        return result;
      };
      auto user = sid(token);
      CloseHandle(token);
      if (user == L"S-1-5-18") {
        DWORD session = 0;
        if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || !WTSQueryUserToken(session, &token)) return {};
        user = sid(token);
        CloseHandle(token);
      }
      return user;
    }

  public:
    ~MatCaptureProcess() { stop(); }
    void
    start() {
      std::lock_guard start_lock(start_mutex_);
      if (const auto prior = state_.load()) {
        // Only an explicit start can replace a failed or cancelled launch.
        if (failure().message.empty()) return;
        if (prior->stop) SetEvent(prior->stop);
      }
      auto state = std::make_shared<State>();
      try {
        const auto host = std::filesystem::path(native_mat_guard::image(GetCurrentProcess()));
        const auto image = host.parent_path() / L"tools/mat-capture/sunshine-plugin-mat-capture.exe";
        if (!std::filesystem::exists(image)) {
          state->encoder_failure = MatEncoderFailure::missing;
          throw std::runtime_error("The installed Sunshine MAT capture component is missing.");
        }
        if (!mat_installed_image(image)) throw std::runtime_error("MAT capture is missing or outside a protected installation. Reinstall Sunshine.");
        const auto user = session_user();
        if (user.empty()) throw std::runtime_error("MAT cannot identify the signed-in Windows user. Sign in and restart Sunshine to start desktop MAT capture.");
        BYTE random[16];
        if (BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) throw std::runtime_error("MAT stop event creation failed.");
        std::wstring event = L"Local\\SunshineMatLiveOwner-";
        for (auto b : random) {
          event += L"0123456789abcdef"[b >> 4];
          event += L"0123456789abcdef"[b & 15];
        }
        PSECURITY_DESCRIPTOR acl = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(mat_capture_stop_sddl, SDDL_REVISION_1, &acl, nullptr))
          throw std::runtime_error("MAT stop event permissions failed.");
        SECURITY_ATTRIBUTES sa { sizeof(sa), acl, FALSE };
        state->stop = CreateEventW(&sa, TRUE, FALSE, event.c_str());
        const auto error = GetLastError();
        state->objects_active = CreateEventW(&sa, TRUE, FALSE, (event + L"-objects").c_str());
        LocalFree(acl);
        if (!state->stop || error == ERROR_ALREADY_EXISTS) throw std::runtime_error("MAT stop event creation failed.");
        if (!state->objects_active) throw std::runtime_error("MAT audio source status event failed.");
        const auto endpoint_acl = mat_endpoint_sddl(mat_capture_identity(GetCurrentProcess()));
        PSECURITY_DESCRIPTOR descriptor = nullptr;
        if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(endpoint_acl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
          throw std::system_error(GetLastError(), std::system_category(), "Set MAT endpoint permissions");
        struct Free { PSECURITY_DESCRIPTOR sd; ~Free() { LocalFree(sd); } } free_descriptor {descriptor};
        SECURITY_ATTRIBUTES endpoint_attributes {sizeof(endpoint_attributes), descriptor, FALSE};
        state->desktop = std::make_shared<MatDesktopEndpoint>(event, true, &endpoint_attributes);
        std::wstring args = L"--automatic " + std::to_wstring(GetCurrentProcessId()) + L" " +
                                  std::to_wstring(native_mat_guard::created(GetCurrentProcess())) + L" " + event + L" " + user;
        args += L" session-endpoint";
        // UAC must not block the web UI or streaming server. The child checks
        // both the exact owner process and this stop event before attaching.
        std::thread([state, image, args] {
          HANDLE token = nullptr;
          TOKEN_ELEVATION elevation {};
          DWORD size = 0;
          bool elevated = OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) &&
                          GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size) && elevation.TokenIsElevated;
          TOKEN_ELEVATION_TYPE type {};
          bool same_account_uac = token && GetTokenInformation(token, TokenElevationType, &type, sizeof(type), &size) &&
                                  type == TokenElevationTypeLimited;
          if (token) CloseHandle(token);
          if (!elevated && !same_account_uac) {
            state->finish_launch(nullptr, ERROR_ELEVATION_REQUIRED);
            return;
          }
          HANDLE process = nullptr;
          DWORD error = ERROR_SUCCESS;
          if (elevated) {
            auto command = L"\"" + image.wstring() + L"\" " + args;
            STARTUPINFOW startup { sizeof(startup) };
            PROCESS_INFORMATION info {};
            if (CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, image.parent_path().c_str(), &startup, &info)) {
              CloseHandle(info.hThread);
              process = info.hProcess;
            }
            else
              error = GetLastError();
          }
          else {
            const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            SHELLEXECUTEINFOW info { sizeof(info) };
            info.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            info.lpVerb = L"runas";
            info.lpFile = image.c_str();
            info.lpParameters = args.c_str();
            info.nShow = SW_HIDE;
            if (ShellExecuteExW(&info))
              process = info.hProcess;
            else
              error = GetLastError();
            if (SUCCEEDED(com)) CoUninitialize();
          }
          state->finish_launch(process, error);
        }).detach();
      }
      catch (const std::exception &e) {
        state->error = e.what();
      }
      state_.store(std::move(state));
    }
    void
    stop() {
      std::lock_guard start_lock(start_mutex_);
      if (const auto state = state_.load(); state && state->stop) SetEvent(state->stop);
    }
    std::string desktop_endpoint() const {
      const auto desktop = desktop_selection();
      return desktop ? desktop->active() : std::string{};
    }
    std::shared_ptr<MatDesktopEndpoint> desktop_selection() const {
      const auto state = state_.load();
      if (!state) return {};
      std::lock_guard lock(state->mutex);
      if (!state->failure_locked().message.empty()) return {};
      return state->desktop;
    }
    bool has_object_audio() const {
      const auto state = state_.load();
      return state && state->objects_active && WaitForSingleObject(state->objects_active, 0) == WAIT_OBJECT_0;
    }
    bool owns_publisher(uint32_t pid, uint64_t created) const {
      const auto state = state_.load();
      if (!state || !pid || !created) return false;
      std::lock_guard lock(state->mutex);
      return state->process && WaitForSingleObject(state->process, 0) == WAIT_TIMEOUT &&
             GetProcessId(state->process) == pid && native_mat_guard::created(state->process) == created;
    }
    using Failure = MatCaptureLaunch::Failure;
    Failure failure() const {
      const auto state = state_.load();
      return state ? state->failure() : Failure{"Desktop MAT capture was not started. Restart Sunshine with objects selected."};
    }
    Failure await_launch(std::chrono::steady_clock::time_point deadline, const std::function<bool()> &cancelled) const {
      const auto state = state_.load();
      return state ? state->await_launch(deadline, cancelled) : failure();
    }
    bool awaiting_launch() const {
      const auto state = state_.load();
      if (!state) return false;
      std::lock_guard lock(state->mutex);
      return !state->process && state->error.empty();
    }
    ULONG endpoint_generation() const {
      const auto state = state_.load();
      if (!state) return 0;
      std::lock_guard lock(state->mutex);
      return state->desktop ? state->desktop->last_requested() : state->last_generation;
    }
  };
  inline MatCaptureProcess mat_capture_process;
}  // namespace spatial_audio
