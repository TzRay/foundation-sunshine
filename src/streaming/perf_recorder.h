/**
 * @file src/streaming/perf_recorder.h
 * @brief Lightweight runtime performance snapshots for active streaming sessions.
 */
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "frame_rate_tracker.h"

namespace perf {

  struct session_metadata_t {
    std::uint32_t session_id;
    std::string client_name;
    int width;
    int height;
    int fps;
    int bitrate_kbps;
    std::string encoder;
    std::string capture;
    bool control_only;
  };

  struct pipeline_sample_t {
    std::optional<double> capture_to_convert_ms;
    std::optional<double> convert_ms;
    std::optional<double> encode_queue_ms;
    std::optional<double> encode_ms;
    std::optional<double> packet_to_broadcast_ms;
    std::optional<double> total_ms;
    bool pyrowave = false;
  };

  enum class pyrowave_failure_stage_e {
    encode,
    packetize,
    recovery,
  };

  struct transport_sample_t {
    std::uint64_t frame_index = 0;
    std::optional<double> frame_send_ms;
    double pacer_lateness_ms = 0;
    std::uint64_t packets_attempted = 0;
    std::uint64_t packets_accepted = 0;
    std::uint64_t fallback_batches = 0;
    std::uint64_t failed_batches = 0;
    std::uint64_t would_block_batches = 0;
    bool queue_overflow = false;
    bool recovery_discard = false;
    bool recovery_idr_requested = false;
    int last_batch_error = 0;
  };

  enum class pyrowave_queue_event_e { replaced_pending, dropped_full };
  enum class pyrowave_queue_event_e { replaced_pending, dropped_full, prefix_submitted };

  void begin_session(const session_metadata_t &metadata);
  void end_session(std::uint32_t session_id);
  void update_session_bitrate(std::uint32_t session_id, int bitrate_kbps);
  void update_session_display(std::uint32_t session_id, int width, int height, int fps);
  void record_host_latency(std::uint32_t session_id, double latency_ms, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  void record_capture_reinit(std::uint32_t session_id, std::chrono::steady_clock::time_point started_at);
  void record_pipeline_sample(std::uint32_t session_id, const pipeline_sample_t &sample, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
  void record_pyrowave_failure(std::uint32_t session_id, pyrowave_failure_stage_e stage);
  void record_transport_sample(std::uint32_t session_id, const transport_sample_t &sample);
  void record_audio_send_failure(std::uint32_t session_id, bool fec);
  void record_pyrowave_queue_event(std::uint32_t session_id, pyrowave_queue_event_e event);

  void record_capture_frame(std::uint32_t session_id, const std::shared_ptr<capture_source_counter_t> &source,
    std::chrono::steady_clock::time_point now = {});
  void record_encode_submission(std::uint32_t session_id, bool repeat);
  /// Returns the rebuild-to-output latency in milliseconds once, on the first fresh encoded frame.
  std::optional<double> record_encoded_frame(
    std::uint32_t session_id,
    const std::optional<std::chrono::steady_clock::time_point> &capture_ready = {},
    const std::optional<std::chrono::steady_clock::time_point> &packet_ready = {});

  /**
   * @brief Acquire/renew or release a consumer's frame-rate collection lease.
   * Collection stops after the last lease is released or expires. Re-enabling
   * resets active session windows; renewing an existing lease does not reset them.
   * @param consumer_id Caller-owned identifier, 1-128 ASCII identifier characters.
   * @param enabled Whether to acquire/renew (true) or release (false) the lease.
   * @param lease Lease lifetime, between 1000 and 30000 milliseconds.
   * @return Current collection state, subscriber count and granted lease lifetime.
   * @throws std::invalid_argument For invalid identifiers, lifetime or capacity.
   */
  nlohmann::json set_frame_rate_subscription(const std::string &consumer_id, bool enabled,
    std::chrono::milliseconds lease = std::chrono::seconds(30));

  nlohmann::json current_snapshot_json(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

}  // namespace perf
