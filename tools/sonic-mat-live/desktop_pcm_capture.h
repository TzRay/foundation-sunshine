#pragma once
#include "../../src/spatial_audio/mat_desktop_endpoint.h"
#include "bed_source.h"
#include "desktop_mat_input.h"
#include <optional>

namespace sonic_live {
  // Only this WASAPI reader changes devices. The encoder and its output clock
  // stay with the running publisher throughout a session.
  template<class Source>
  class DesktopPcmReader {
    spatial_audio::MatDesktopEndpoint *selection_;
    std::unique_ptr<Source> source_;
    std::unique_ptr<DesktopMatInput> input_;
    ULONG generation_ = 0;
    ULONGLONG next_check_ = 0;
    bool confirmed_ = false;
    int64_t requested_at_ = 0, first_input_ = 0;
    BedBlock block_;

    void open(const std::wstring &endpoint) {
      auto next = std::make_unique<Source>(endpoint);
      if (input_) input_->select_desktop(next->mask(), next->endpoint());
      else input_ = std::make_unique<DesktopMatInput>(next->mask(), next->endpoint());
      source_ = std::move(next);
    }
  public:
    DesktopPcmReader(const std::wstring &endpoint, spatial_audio::MatDesktopEndpoint *selection):
        selection_(selection) {
      if (!selection_) open(endpoint);
    }
    bool has_source() const { return bool(source_); }
    DesktopMatInput *input() const { return source_ ? input_.get() : nullptr; }
    const receiver::Slot &finish() { return input_->finish(); }
    int64_t captured_until_qpc() const { return source_ ? source_->captured_until_qpc() : 0; }
    void confirm_output(uint64_t cycle_qpc) {
      if (selection_ && !confirmed_ && source_ && first_input_ > 0 && cycle_qpc >= uint64_t(first_input_)) {
        selection_->complete(generation_, source_->endpoint());
        confirmed_ = true;
      }
    }
    const receiver::Slot *next() {
      const auto now = GetTickCount64();
      std::optional<spatial_audio::MatDesktopEndpoint::Request> request;
      if (selection_ && now >= next_check_) {
        next_check_ = now + 20;
        // A retired mapping cannot serve another generation. Propagate its
        // error instead of treating it as a recoverable WASAPI device loss.
        request = selection_->request();
      }
      try {
        if (request && request->generation != generation_) {
          generation_ = request->generation;
          confirmed_ = false;
          first_input_ = 0;
          // An old endpoint may already have submitted audio ahead of wall QPC.
          requested_at_ = (std::max)({requested_at_, receiver::qpc(), captured_until_qpc()});
          if (!source_ || _wcsicmp(source_->endpoint().c_str(), request->endpoint.c_str())) open(request->endpoint);
          // A driver's packet clock can lead the local QPC. Exclude every sample
          // already fetched by this reader, including the two-block lookahead.
          requested_at_ = (std::max)(requested_at_, captured_until_qpc());
        }
        while (source_ && source_->next(block_, 0)) {
          if (auto *packet = input_->desktop(block_.pcm, block_.firstQpc, block_.lastQpc)) {
            if (selection_ && !first_input_ && packet->header.firstQpc >= requested_at_)
              first_input_ = packet->header.firstQpc;
            return packet;
          }
        }
      } catch (const std::exception &e) {
        if (!selection_ || !generation_) throw;
        requested_at_ = (std::max)(requested_at_, captured_until_qpc());
        source_.reset();
        selection_->complete(generation_, {}, e.what());
      }
      return nullptr;
    }
  };
  using DesktopPcmCapture = DesktopPcmReader<BedSource>;
}
