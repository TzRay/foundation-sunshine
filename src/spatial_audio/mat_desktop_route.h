#pragma once
#include "../platform/windows/audio_route_recovery.h"
#include "../platform/windows/audio_route_pipe.h"
#include "../audio_devices.h"
#include "../platform/windows/misc.h"
#include "../uuid.h"
#include "mat_installation.h"
#include <chrono>
#include <functional>
#include <cstdio>

namespace spatial_audio {
  // Closing the server end releases the route from any thread, including when
  // an abandoned DESCRIBE or the host process exits before audio starts.
  class MatDesktopRoute {
    HANDLE lease_ = INVALID_HANDLE_VALUE;
    audio_route::Handle helper_;
    bool keep_ = false;
    static auto image() {
      return std::filesystem::path(native_mat_guard::image(GetCurrentProcess())).parent_path() /
        "tools/mat-capture/sunshine-audio-route.exe";
    }
    static audio_route::Handle user_token() {
      if (!platf::is_running_as_system()) return {};
      audio_route::Handle token(platf::retrieve_users_token(false));
      if (!token) throw std::runtime_error("No signed-in user for desktop audio routing");
      return token;
    }
  public:
    MatDesktopRoute() = default;
    MatDesktopRoute(const MatDesktopRoute &) = delete;
    ~MatDesktopRoute() {
      if (lease_ != INVALID_HANDLE_VALUE) CloseHandle(lease_);
      if (helper_) WaitForSingleObject(helper_.get(), 2000); // Allow restoration after EOF.
    }
    static bool available() { return std::filesystem::is_regular_file(image()); }
    static void recover_abandoned() {
      if (!available()) return;
      const auto token = user_token();
      audio_route::recover_user_route(image(), token.get());
    }
    static audio_devices::session_render_route_t resolve(const std::string &speaker, const std::string &virtual_speaker, bool play_on_host) {
      std::vector<audio_devices::endpoint_t> devices;
      auto enumerate = [&] { audio_devices::enumerate_endpoints(devices); };
      if (platf::is_running_as_system()) {
        HANDLE token = platf::retrieve_users_token(false);
        if (!token) throw std::runtime_error("No signed-in user for desktop audio selection");
        struct Close { HANDLE token; ~Close() { CloseHandle(token); } } close {token};
        std::exception_ptr failure;
        const auto ec = platf::impersonate_current_user(token, [&] {
          try { enumerate(); } catch (...) { failure = std::current_exception(); }
        });
        if (ec) throw std::system_error(ec, "Read signed-in user's desktop audio devices");
        if (failure) std::rethrow_exception(failure);
      } else enumerate();
      auto target = audio_devices::session_render_route(devices, speaker, virtual_speaker, play_on_host);
      if (!audio_devices::looks_like_endpoint_id(target.endpoint))
        throw std::runtime_error("Selected desktop audio endpoint is unavailable");
      return target;
    }
    void acquire(const std::string &endpoint, std::chrono::steady_clock::time_point deadline,
                 const std::function<bool()> &cancelled, bool keep_default = false) {
      const auto token = user_token();
      acquire_as(token, endpoint, deadline, cancelled, keep_default);
    }
    void acquire_as(const audio_route::Handle &token, const std::string &endpoint,
                    std::chrono::steady_clock::time_point deadline, const std::function<bool()> &cancelled, bool keep_default) {
      audio_route::recover_user_route(image(), token.get(), deadline, cancelled);
      if ((cancelled && cancelled()) || std::chrono::steady_clock::now() >= deadline)
        throw std::runtime_error("Desktop audio route cancelled or expired before selection");
      const auto name = R"(\\.\pipe\SunshineMatDesktop-)" + uuid_util::uuid_t::generate().string();
      PSECURITY_DESCRIPTOR acl = nullptr;
      if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
            L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;0x12019B;;;IU)", SDDL_REVISION_1, &acl, nullptr))
        throw std::system_error(GetLastError(), std::system_category(), "Create desktop audio lease permissions");
      SECURITY_ATTRIBUTES attributes {sizeof(attributes), acl, FALSE};
      lease_ = CreateNamedPipeA(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_NOWAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 4, 4, 0, &attributes);
      auto error = GetLastError();
      LocalFree(acl);
      if (lease_ == INVALID_HANDLE_VALUE)
        throw std::system_error(error, std::system_category(), "Create desktop audio lease");
      keep_ = keep_default;
      helper_ = audio_route::launch_helper(image(), token.get(), L"--desktop-audio-route " +
        std::wstring(endpoint.begin(), endpoint.end()) + L" " + std::wstring(name.begin(), name.end()) +
        (keep_default ? L" --keep-default" : L""));
      try {
        audio_route::wait_for_ack(lease_, helper_.get(), deadline, cancelled);
      } catch (...) {
        // End this helper's lease first, then let the same parent resolve a
        // previous elevated owner if it exited during a failed handoff.
        CloseHandle(lease_);
        lease_ = INVALID_HANDLE_VALUE;
        WaitForSingleObject(helper_.get(), 2000);
        try { audio_route::recover_user_route(image(), token.get(), deadline, cancelled); }
        catch (const std::exception &e) { fprintf(stderr, "Audio route recovery: %s\n", e.what()); }
        throw;
      }
    }
    void keep_default(bool enabled) {
      if (enabled == keep_) return;
      const char command = enabled ? 'K' : 'U';
      DWORD bytes = 0;
      if (!WriteFile(lease_, &command, 1, &bytes, nullptr) || bytes != 1)
        throw std::system_error(GetLastError(), std::system_category(), "Update audio route policy");
      audio_route::wait_for_ack(lease_, helper_.get(), std::chrono::steady_clock::now() + std::chrono::seconds(2), {}, command);
      keep_ = enabled;
    }
  };
}
