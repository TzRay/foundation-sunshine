#pragma once
#include "../file_handler.h"
#include "../audio_devices.h"
#include "../platform/run_command.h"
#include "../platform/windows/misc.h"
#include "../uuid.h"
#include "mat_installation.h"
#include <chrono>
#include <functional>
#include <thread>

namespace spatial_audio {
  // Closing the server end releases the route from any thread, including when
  // an abandoned DESCRIBE or the host process exits before audio starts.
  class MatDesktopRoute {
    HANDLE lease_ = INVALID_HANDLE_VALUE;
    static auto image() {
      return std::filesystem::path(native_mat_guard::image(GetCurrentProcess())).parent_path() /
        "tools/mat-capture/sunshine-audio-route.exe";
    }
    static boost::process::v1::child launch(const std::string &arguments) {
      const auto executable = image();
      const auto cmd = "\"" + file_handler::path_to_utf8(executable) + "\" " + arguments;
      boost::filesystem::path cwd(executable.parent_path().wstring());
      boost::process::v1::environment env = boost::this_process::environment();
      std::error_code ec;
      auto helper = platf::run_command(false, false, cmd, cwd, env, nullptr, ec, nullptr);
      if (ec) throw std::system_error(ec, "Start desktop audio route");
      return helper;
    }
  public:
    MatDesktopRoute() = default;
    MatDesktopRoute(const MatDesktopRoute &) = delete;
    ~MatDesktopRoute() {
      if (lease_ != INVALID_HANDLE_VALUE) CloseHandle(lease_);
    }
    static void recover_abandoned() {
      if (std::filesystem::exists(image())) launch("--restore").detach();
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
                 const std::function<bool()> &cancelled) {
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
      auto helper = launch("--desktop-audio-route " + endpoint + " " + name);
      // The launched helper restores the previous defaults on EOF. Detaching
      // avoids terminating it in the middle of a role change on error.
      struct Detach {
        boost::process::v1::child &process;
        ~Detach() { process.detach(); }
      } detach {helper};
      if (!helper.valid()) throw std::runtime_error("Desktop audio route helper could not start");
      while ((!cancelled || !cancelled()) && std::chrono::steady_clock::now() < deadline) {
        char ready = 0;
        DWORD bytes = 0;
        if (ReadFile(lease_, &ready, 1, &bytes, nullptr) && bytes == 1 && ready == 1) {
          ULONG pid = 0;
          if (!GetNamedPipeClientProcessId(lease_, &pid) || pid != helper.id())
            throw std::runtime_error("Unexpected desktop audio route acknowledgement");
          return;
        }
        if (WaitForSingleObject(helper.native_handle(), 20) == WAIT_OBJECT_0)
          throw std::runtime_error("Windows could not select the requested desktop audio endpoint");
      }
      throw std::runtime_error("Desktop audio route timed out or was cancelled");
    }
  };
}
