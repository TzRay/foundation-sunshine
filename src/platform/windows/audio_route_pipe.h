#pragma once
#include "audio_route_recovery.h"
#include <windows.h>
#include <chrono>
#include <functional>
#include <system_error>

namespace audio_route {
  struct RoutePipeLease {
    HANDLE pipe = INVALID_HANDLE_VALUE;
    Handle helper;
    RoutePipeLease() = default;
    RoutePipeLease(const RoutePipeLease &) = delete;
    void close() {
      if (pipe != INVALID_HANDLE_VALUE) {
        CloseHandle(pipe); // EOF lets the helper release its own transaction.
        pipe = INVALID_HANDLE_VALUE;
      }
      if (helper) {
        WaitForSingleObject(helper.get(), 2000);
        helper.reset();
      }
    }
    ~RoutePipeLease() { close(); }
    template<class Recover>
    void recover_failed_ack(Recover recover) {
      close();
      // Client cancellation ends selection. The user's existing transaction
      // still needs a bounded restoration attempt after this helper sees EOF.
      recover(std::chrono::steady_clock::now() + std::chrono::seconds(2));
    }
  };

  inline void wait_for_ack(HANDLE pipe, HANDLE helper, std::chrono::steady_clock::time_point deadline,
                           const std::function<bool()> &cancelled, char expected = 1) {
    while ((!cancelled || !cancelled()) && std::chrono::steady_clock::now() < deadline) {
      char ready = 0;
      DWORD bytes = 0;
      const bool read = ReadFile(pipe, &ready, 1, &bytes, nullptr);
      if (read && bytes == 1) {
        ULONG pid = 0;
        if (ready != expected || !GetNamedPipeClientProcessId(pipe, &pid) || pid != GetProcessId(helper))
          throw std::runtime_error("Unexpected desktop audio route acknowledgement");
        if (WaitForSingleObject(helper, 0) == WAIT_OBJECT_0)
          throw std::system_error(ERROR_BROKEN_PIPE, std::system_category(), "Desktop audio route helper exited");
        return;
      } else if (!read) {
        const auto code = GetLastError();
        if (code != ERROR_PIPE_LISTENING && code != ERROR_NO_DATA)
          throw std::system_error(code, std::system_category(), "Read desktop audio route acknowledgement");
      }
      if (WaitForSingleObject(helper, 20) == WAIT_OBJECT_0) {
        // Re-read once after exit to preserve a broken pipe returned after an
        // earlier LISTENING / NO_DATA.
        DWORD available = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
          const auto code = GetLastError();
          if (code != ERROR_PIPE_LISTENING)
            throw std::system_error(code, std::system_category(), "Desktop audio route helper disconnected");
        }
        throw std::runtime_error("Desktop audio route helper exited before acknowledging the endpoint");
      }
    }
    throw std::runtime_error("Desktop audio route timed out or was cancelled");
  }
}
