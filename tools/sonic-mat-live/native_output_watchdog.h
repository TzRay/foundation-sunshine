#pragma once
#include <cstdint>
#include <optional>

namespace sonic_live {
  // Endpoint drivers can timestamp a packet slightly ahead of the local QPC.
  inline bool current_endpoint_cycle(uint64_t captured, uint64_t now, uint64_t frequency) {
    const auto distance = captured > now ? captured - now : now - captured;
    return distance < frequency / 10;
  }

  // One source round is 480 samples. The carrier delivers a cycle after two
  // rounds. Warm-up cycles advance the worker but do not consume source rounds.
  class NativeOutputWatchdog {
    uint64_t submitted_ = 0, completed_ = 0;
    bool waiting_for_pcm_ = false, draining_ = false;
    std::optional<uint64_t> pending_since_;

  public:
    void submit(bool eof) {
      waiting_for_pcm_ = false;
      if (eof) draining_ = true;
      else ++submitted_;
    }
    void wait_for_pcm() {
      waiting_for_pcm_ = true;
      pending_since_.reset();
    }
    void output(unsigned phase) {
      if (phase == 2) ++completed_;
      pending_since_.reset();
    }
    bool expired(uint64_t now) {
      if (waiting_for_pcm_ || (!draining_ && submitted_ / 2 <= completed_)) return false;
      if (!pending_since_) pending_since_ = now;
      return now - *pending_since_ >= 2000;
    }
  };
}
