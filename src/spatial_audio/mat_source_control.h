#pragma once
#ifdef _WIN32
#include "../config.h"
#include "mat_capture_process.h"
#include "mat_desktop_route.h"
#include "mat_manager_control.h"
#include "mat_session_source.h"
#include "native_mat_pipe_source.h"

namespace spatial_audio {
  class ManagedMatSource final: public MatSessionSource {
  public:
    void ensure_ready(Pipe pipe, Deadline deadline, const Cancelled &cancelled) override {
      if (pipe == Pipe::reuse) return;
      const auto directory = std::filesystem::path(native_mat_guard::image(GetCurrentProcess())).parent_path() / "tools/mat-capture";
      if (!std::filesystem::exists(directory / "sunshine-plugin-mat-capture.exe"))
        throw MatEncoderUnavailable(MatEncoderFailure::missing, "The installed Sunshine MAT capture component is missing.");
      request_mat_manager(deadline, cancelled);
    }
    void verify(const NativeMatPipeSource &pipe) const override {
      const auto &id = pipe.identity();
      require(!mat_capture_process.owns_publisher(id.publisher_pid, id.publisher_created),
        "The active MAT pipe belongs to the desktop object source");
    }
  };

  class DesktopMatSource final: public MatSessionSource {
    audio_devices::session_render_route_t target_;
    std::unique_ptr<MatDesktopRoute> route_;
    std::shared_ptr<MatDesktopEndpoint> selection_;
    ULONG generation_ = 0;

    static void check_process(const MatCaptureProcess::Failure &failure) {
      if (failure.encoder != MatEncoderFailure::none) throw MatEncoderUnavailable(failure.encoder, failure.message);
      if (!failure.message.empty()) throw MatSourceBlocked(failure.message);
    }
  public:
    DesktopMatSource(const std::string &speaker, const std::string &virtual_speaker, bool play_on_host) {
      check_process(mat_capture_process.failure());
      target_ = MatDesktopRoute::resolve(speaker, virtual_speaker, play_on_host);
    }
    void ensure_ready(Pipe pipe, Deadline deadline, const Cancelled &cancelled) override {
      check_process(mat_capture_process.await_launch(deadline, cancelled));
      require((!cancelled || !cancelled()) && std::chrono::steady_clock::now() < deadline,
        "Desktop MAT preparation expired or was cancelled before endpoint selection");
      auto desktop = mat_capture_process.desktop_selection();
      if (!desktop) {
        check_process(mat_capture_process.failure());
        throw MatSourceBlocked("Desktop MAT capture is unavailable. Restart Sunshine to retry.");
      }
      if (pipe == Pipe::acquire) {
        selection_ = desktop;
        generation_ = desktop->select(std::wstring(target_.endpoint.begin(), target_.endpoint.end()));
      }
      require(desktop == selection_ && generation_, "Desktop MAT source changed before transport recovery");
      if (pipe == Pipe::reuse) generation_ = desktop->retry_reader(generation_);
      while (!desktop->ready(generation_)) {
        check_process(mat_capture_process.failure());
        require(mat_capture_process.desktop_selection() == desktop, "Desktop MAT source changed during endpoint preparation");
        require(!cancelled || !cancelled(), "Desktop MAT endpoint selection cancelled");
        require(std::chrono::steady_clock::now() < deadline, "No PCM from the selected desktop audio endpoint");
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      if ((target_.switch_default || config::audio.keep_sink_default) && !route_) {
        auto selected = std::make_unique<MatDesktopRoute>();
        selected->acquire(target_.endpoint, deadline, cancelled, config::audio.keep_sink_default);
        route_ = std::move(selected);
      } else if (route_) {
        if (!target_.switch_default && !config::audio.keep_sink_default) route_.reset();
        else route_->keep_default(config::audio.keep_sink_default);
      }
    }
    void verify(const NativeMatPipeSource &pipe) const override {
      const auto &id = pipe.identity();
      require(selection_ && selection_ == mat_capture_process.desktop_selection() &&
        mat_capture_process.owns_publisher(id.publisher_pid, id.publisher_created),
        "The active MAT pipe belongs to a different source");
      mat_live_status.confirm_endpoint_generation(id.publisher_pid, id.publisher_created, generation_);
    }
  };

  inline std::shared_ptr<MatSessionSource>
  prepare_mat_source(const std::string &mode, const std::string &speaker, const std::string &virtual_speaker,
                     bool play_on_host, MatSessionSource::Deadline deadline, const MatSessionSource::Cancelled &cancelled) {
    require(!NativeMatPipeSource::busy(mat_auto_pipe), "MAT source already leased");
    std::shared_ptr<MatSessionSource> source;
    if (mode == "objects") source = std::make_shared<DesktopMatSource>(speaker, virtual_speaker, play_on_host);
    else source = std::make_shared<ManagedMatSource>();
    source->ensure_ready(MatSessionSource::Pipe::acquire, deadline, cancelled);
    return source;
  }
}
#endif
