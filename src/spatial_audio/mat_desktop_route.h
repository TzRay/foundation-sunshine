#pragma once
#include "mat_capture_process.h"
#include "../file_handler.h"
#include "../logging.h"
#include "../platform/run_command.h"
#include "../uuid.h"

namespace spatial_audio {
  // Select and restore the three audio roles in the signed-in user's context,
  // even when the MAT publisher runs as the Sunshine service. An abandoned
  // mutex lets the user-side helper restore the route if Sunshine exits.
  class MatDesktopRoute {
    HANDLE lease_ = nullptr;
    boost::process::v1::child helper_;
  public:
    MatDesktopRoute() {
      const auto endpoint = mat_capture_process.desktop_endpoint();
      if (endpoint.empty()) return;
      const auto name = "Local\\SunshineMatDesktop-" + uuid_util::uuid_t::generate().string();
      PSECURITY_DESCRIPTOR acl = nullptr;
      if (ConvertStringSecurityDescriptorToSecurityDescriptorW(mat_capture_stop_sddl, SDDL_REVISION_1, &acl, nullptr)) {
        SECURITY_ATTRIBUTES attr {sizeof(attr), acl, FALSE};
        lease_ = CreateMutexA(&attr, TRUE, name.c_str());
        LocalFree(acl);
      }
      if (!lease_) {
        BOOST_LOG(error) << "MAT could not acquire the desktop audio route";
        return;
      }
      const auto dir = std::filesystem::path(native_mat_guard::image(GetCurrentProcess())).parent_path() / "tools/mat-capture";
      const auto image = dir / "sunshine-plugin-mat-capture.exe";
      boost::filesystem::path cwd(dir.wstring());
      boost::process::v1::environment env = boost::this_process::environment();
      std::error_code ec;
      const auto cmd = "\"" + file_handler::path_to_utf8(image) + "\" --desktop-audio-route " + endpoint + " " + name;
      helper_ = platf::run_command(false, false, cmd, cwd, env, nullptr, ec, nullptr);
      if (ec) BOOST_LOG(error) << "MAT desktop audio route failed: " << ec.message();
    }
    ~MatDesktopRoute() {
      if (!lease_) return;
      ReleaseMutex(lease_);
      if (helper_.valid()) {
        if (WaitForSingleObject(helper_.native_handle(), 2000) != WAIT_OBJECT_0) {
          BOOST_LOG(warning) << "MAT desktop audio route is still restoring";
        } else {
          std::error_code ec;
          helper_.wait(ec);
          if (ec || helper_.exit_code() != 0) BOOST_LOG(warning) << "MAT desktop audio endpoint selection or restoration failed";
        }
        helper_.detach();
      }
      CloseHandle(lease_);
    }
    MatDesktopRoute(const MatDesktopRoute &) = delete;
    MatDesktopRoute &operator=(const MatDesktopRoute &) = delete;
  };
}
