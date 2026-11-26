#pragma once
#include "encoded_audio_source.h"
#include "mat_installation.h"
#include "mat_capture_identity.h"
#include "mat_desktop_endpoint.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <shellapi.h>
#include <stdexcept>
#include <thread>
#include <vector>
#include <wtsapi32.h>

namespace spatial_audio {
  inline constexpr wchar_t mat_capture_stop_sddl[] = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x100000;;;AU)";
  class MatCaptureProcess {
    struct State {
      std::mutex mutex;
      HANDLE stop = nullptr, process = nullptr;
      HANDLE objects_active = nullptr;
      std::shared_ptr<MatDesktopEndpoint> desktop;
      std::string error;
      MatEncoderFailure encoder_failure = MatEncoderFailure::none;
      ~State() {
        if (process) CloseHandle(process);
        if (stop) CloseHandle(stop);
        if (objects_active) CloseHandle(objects_active);
      }
    };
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
        if (user.empty()) throw std::runtime_error("MAT cannot identify the signed-in Windows user.");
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
            std::lock_guard lock(state->mutex);
            state->error = "MAT capture requires the Sunshine service or elevation of the same Windows account.";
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
          std::lock_guard lock(state->mutex);
          state->process = process;
          if (!process) state->error = error == ERROR_CANCELLED ? "MAT authorization was cancelled. Apply the MAT setting again to retry." :
                                                                  "MAT capture could not start (Windows error " + std::to_string(error) + ").";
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
    struct Failure {
      std::string message;
      MatEncoderFailure encoder = MatEncoderFailure::none;
    };
    Failure failure() const {
      const auto state = state_.load();
      if (!state) return {};
      std::lock_guard lock(state->mutex);
      if (!state->error.empty()) return {state->error, state->encoder_failure};
      if (state->process && WaitForSingleObject(state->process, 0) == WAIT_OBJECT_0) {
        DWORD code = 1;
        if (!GetExitCodeProcess(state->process, &code))
          state->error = "MAT capture exit status unavailable (Windows error " + std::to_string(GetLastError()) + ").";
        else if (code == 8) state->error = "MAT capture must run under the host Windows account and session.";
        else if (code == 4) state->error = "MAT cannot identify a single Windows audio engine on this setup.";
        else if (code == 3) state->error = "This Windows audio engine or Dolby Access version is not supported for MAT.";
        else {
          state->error = "MAT capture stopped (code " + std::to_string(code) + ").";
          if (state->desktop) {
            const auto detail = state->desktop->reported_error();
            if (!detail.empty()) state->error += " " + detail;
          }
        }
        CloseHandle(state->process);
        state->process = nullptr;
        state->desktop.reset();
        if (code == 3) state->encoder_failure = MatEncoderFailure::incompatible;
        return {state->error, state->encoder_failure};
      }
      return {};
    }
  };
  inline MatCaptureProcess mat_capture_process;
}  // namespace spatial_audio
