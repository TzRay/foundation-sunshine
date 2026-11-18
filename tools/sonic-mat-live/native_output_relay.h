#pragma once
#include "native_output_protocol.h"
#include "../mat-live/publisher.h"
#include "mat_retry.h"
#include <optional>

// The pinned Windows wrapper emits 480-frame/30720-byte halves. Assemble them
// without interpreting or changing the native PCM/metadata. Only an initial
// partial half may be omitted; never resynchronize a damaged live stream.
// Both spans remain valid until the reader acknowledges the second ring record.
struct NativeCycleView {
  uint64_t qpc;
  std::span<const BYTE> first, second;
};
class NativeOutputRelay {
  std::array<BYTE, spatial_audio::process_bytes> pending_first_;
  uint64_t wrapper_ = 0, implementation_ = 0, last_qpc_ = 0, next_ = 0;
  uint32_t endpoint_slot_ = 0;
  bool first_half_ = false, aligned_ = false;
  uint64_t skipped_ = 0;

public:
  std::optional<NativeCycleView> accept(const native_output::Record &record, std::span<const BYTE> bytes) {
    require(record.sequence == next_++ && record.qpc > last_qpc_ && record.qpc <= INT64_MAX,
      "Native output sequence/clock discontinuity");
    last_qpc_ = record.qpc;
    require(record.wrapper && record.implementation && record.endpoint_slot >= 1 && record.endpoint_slot <= native_output::endpoint_count &&
              record.frames == 480 && record.result >= 0 && record.produced == bytes.size() && record.capacity >= bytes.size(),
      "Native output endpoint/callback contract");
    if (!wrapper_) {
      wrapper_ = record.wrapper;
      implementation_ = record.implementation;
      endpoint_slot_ = record.endpoint_slot;
    }
    if (wrapper_ != record.wrapper || implementation_ != record.implementation || endpoint_slot_ != record.endpoint_slot)
      throw sonic_live::MatSourceInterrupted("Native renderer changed; a new source epoch is required");
    if (bytes.empty()) return {};
    require(bytes.size() == spatial_audio::process_bytes, "Unexpected native output quantum size");
    if (!first_half_) {
      const bool preamble = bytes[0] == 0x72 && bytes[1] == 0xf8 && bytes[2] == 0x1f && bytes[3] == 0x4e;
      if (!preamble) {
        require(!aligned_ && !skipped_, "Native output lost MAT cycle alignment");
        skipped_ = bytes.size();
        return {};
      }
      memcpy(pending_first_.data(), bytes.data(), bytes.size());
      first_half_ = aligned_ = true;
      return {};
    }
    spatial_audio::validate_carrier_header(pending_first_);
    first_half_ = false;
    return NativeCycleView { record.qpc, pending_first_, bytes };
  }
  uint64_t encoder() const { return implementation_; }
  uint64_t skipped_bytes() const { return skipped_; }
  uint64_t partial_bytes() const { return first_half_ ? spatial_audio::process_bytes : 0; }

  void publish(Shared &pipe, const NativeCycleView &cycle) const {
    std::unique_lock lock(pipe.mutex);
    require(!pipe.failed, pipe.error.c_str());
    if (!pipe.ready) {
      pipe.log.post(mat_capture_log::Ready { endpoint_slot_, wrapper_, skipped_ });
      pipe.changed.notify_all();
    }
    pipe.ready = true;
    pipe.encoder = implementation_;
    pipe.last_cycle = GetTickCount64();
    ++pipe.cycles;
    if (pipe.playing && !pipe.lease_failed && cycle.qpc >= pipe.play_qpc) {
      const auto now = Qpc();
      if (pipe.queue.size() >= Shared::max_lease_cycles) {
        pipe.fail_budget("queue_full", cycle.qpc, now);
        return;
      }
      if (pipe.too_old(cycle.qpc, now)) {
        pipe.fail_budget("incoming_age", cycle.qpc, now);
        return;
      }
      if (!pipe.queue.empty() && pipe.too_old(pipe.queue.front().qpc, now)) {
        pipe.fail_budget("queued_age", cycle.qpc, now);
        return;
      }
      pipe.queue.emplace_back(cycle.qpc, cycle.first, cycle.second);
      pipe.queue_peak = (std::max)(pipe.queue_peak, pipe.queue.size());
      pipe.changed.notify_all();
    }
  }
};
