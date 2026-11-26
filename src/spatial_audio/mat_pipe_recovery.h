#pragma once
#include "mat_manager_control.h"
#include "native_mat_pipe_source.h"

#ifdef _WIN32
namespace spatial_audio {
  // A null replacement means the current authenticated pipe and its route
  // survived the restart barrier and reuse validation.
  template<class Pipe, class Wake, class Reuse>
  std::unique_ptr<Pipe> recover_mat_pipe(Pipe *old, std::chrono::steady_clock::time_point deadline,
    const std::function<bool()> &cancelled, Wake wake, Reuse reuse) {
    require(!cancelled() && std::chrono::steady_clock::now() < deadline, "MAT source recovery deadline or cancellation");
    // SUSPEND has already released the old reader. Both paths authenticate
    // the new subscription against the same remaining recovery budget.
    if (old) {
      old->cancel_when(cancelled);
      if (old->restart(deadline)) {
        try {
          reuse();
          if (old->owners_alive()) return {};
        } catch (...) {
          if (cancelled() || old->owners_alive()) throw;
        }
      } else if (cancelled()) throw std::runtime_error("MAT source replacement cancelled");
      else if (!old->can_reprepare()) throw MatSourceBlocked("MAT source failure is not safe to reprepare");
      old->stop();
    }
    require(!cancelled() && std::chrono::steady_clock::now() < deadline, "MAT source replacement deadline or cancellation");
    try { wake(deadline, cancelled); }
    catch (const MatEncoderUnavailable &e) { throw MatSourceBlocked(e.what()); }
    require(!cancelled(), "MAT source replacement cancelled");
    const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
    require(remaining.count() > 0, "MAT source replacement deadline");
    auto next = std::make_unique<Pipe>();
    next->cancel_when(cancelled);
    try {
      next->prepare(mat_auto_pipe, {}, true, static_cast<DWORD>(remaining.count()), deadline);
    } catch (const std::exception &e) {
      if (!next->can_reprepare() && !cancelled()) throw MatSourceBlocked(e.what());
      throw;
    }
    if (!next->supports_restart()) throw MatSourceBlocked("Replacement MAT source does not support recovery");
    return next;
  }
}
#endif
