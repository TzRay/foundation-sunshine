#pragma once
#include "../../third-party/moonlight-common-c/src/MatAudioRecovery.h"
#include "../../third-party/moonlight-common-c/src/MatBackground.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <deque>
#include <optional>

namespace spatial_transport {
  // The audio thread owns teardown/restart. The control thread only validates
  // messages and moves one reliable response into its existing send loop.
  class MatAudioRecoveryV1 {
    std::atomic<bool> &requested_;
    std::mutex mutex_;
    std::condition_variable changed_;
    uint64_t current_epoch_ = 0;
    bool used_ = false, ready_ = false, failed_ = false;
    MAT_AUDIO_RECOVERY active_ {};
    std::optional<MAT_AUDIO_RECOVERY> outbound_;

  public:
    explicit MatAudioRecoveryV1(std::atomic<bool> &requested): requested_(requested) {}

    void initialize(uint64_t epoch) { current_epoch_ = epoch; }
    bool receive(const MAT_AUDIO_RECOVERY &m);
    bool begin(const MAT_AUDIO_RECOVERY &profile);
    template<class Cancel>
    bool wait_ready(std::chrono::steady_clock::time_point deadline, Cancel cancelled) {
      using namespace std::chrono_literals;
      std::unique_lock lock(mutex_);
      while (!ready_ && !failed_ && !cancelled() && std::chrono::steady_clock::now() < deadline)
        changed_.wait_for(lock, 10ms);
      return ready_ && !failed_ && !cancelled();
    }
    bool start();
    bool resumed();
    void fail(uint32_t reason);
    std::optional<MAT_AUDIO_RECOVERY> take_outbound();
  };

  // v1 remains wire/behavior compatible. v2 is owned by the same audio thread;
  // control callbacks only validate a message and wake that owner.
  class MatAudioRecovery {
  public:
    std::atomic<bool> requested { false };
    std::atomic<bool> suspended { false };

  private:
    MatAudioRecoveryV1 legacy_ { requested };
    enum class Phase { running, preparing, starting, confirming, playing, failed, blocked, pausing, paused, restarting };
    unsigned version_ = 1, attempts_ = 0;
    std::mutex mutex_;
    std::condition_variable changed_;
    Phase phase_ = Phase::running;
    uint64_t installed_epoch_ = 0, issued_epoch_ = 0;
    uint32_t issued_ssrc_ = 0, installed_generation_ = 0;
    uint64_t session_epoch_ = 0;
    MAT_BACKGROUND background_ {};
    bool background_reply_ = false, resume_pending_ = false;
    std::atomic<uint32_t> background_serial_ {0};
    MAT_AUDIO_RECOVERY active_ {};
    std::deque<MAT_AUDIO_RECOVERY> outbound_;
    using Clock = std::chrono::steady_clock;
    void enqueue(const MAT_AUDIO_RECOVERY &message);
    bool expired(Clock::time_point now);
    std::chrono::steady_clock::time_point deadline_ {}, background_drain_deadline_ {};

    void fail_locked(uint32_t reason);

  public:
    void initialize(uint64_t epoch, unsigned version = 1, uint32_t ssrc = 0);
    uint32_t background_serial() const { return background_serial_.load(); }
    bool background_transition();
    bool receive_background(const MAT_BACKGROUND &m);
    std::optional<MAT_BACKGROUND> take_background_reply();
    // Only the producer can confirm that every submitted copy has been retired.
    template<class Release, class Drain, class Cancel>
    bool wait_background(Release release, Drain drain, Cancel stopping) {
      std::unique_lock lock(mutex_);
      if (phase_ == Phase::pausing || phase_ == Phase::restarting) {
        // RESUME may overtake a queued SUSPEND before this worker runs.
        lock.unlock();
        release();
        lock.lock();
      }
      if (phase_ == Phase::pausing) {
        auto serial = background_.serial;
        lock.unlock();
        bool drained = drain();
        lock.lock();
        if (serial == background_.serial && phase_ == Phase::pausing && drained) {
          phase_ = Phase::paused;
          background_reply_ = true;
        } else if (serial == background_.serial && phase_ == Phase::pausing &&
                   !stopping() && Clock::now() >= background_drain_deadline_) {
          phase_ = Phase::blocked;
          background_.verb = MAT_BG_BLOCKED;
          background_reply_ = true;
        }
      }
      while (!stopping() && phase_ == Phase::paused)
        changed_.wait_for(lock, std::chrono::milliseconds(20));
      return !stopping() && phase_ != Phase::pausing && phase_ != Phase::blocked;
    }
    bool receive(const MAT_AUDIO_RECOVERY &m, Clock::time_point now = Clock::now());
    bool begin(MAT_AUDIO_RECOVERY &profile, Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(MAT_RECOVERY_TIMEOUT_MS));
    template<class Cancel>
    bool wait_ready(std::chrono::steady_clock::time_point deadline, Cancel cancelled) {
      if (version_ != 2) return legacy_.wait_ready(deadline, cancelled);
      std::unique_lock lock(mutex_);
      while (phase_ == Phase::preparing && !active_.clientPort && !cancelled() && std::chrono::steady_clock::now() < deadline)
        changed_.wait_for(lock, std::chrono::milliseconds(10));
      return !expired(Clock::now()) && phase_ == Phase::preparing && active_.clientPort && !cancelled();
    }
    bool start(Clock::time_point now = Clock::now());
    bool resumed(Clock::time_point now = Clock::now());
    void poll(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    void fail(uint32_t reason);
    void fail_if_current(uint32_t reason, uint32_t serial);
    bool blocked();
    template<class Cancel>
    bool wait_retry(Cancel cancelled) {
      std::unique_lock lock(mutex_);
      auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(MatRecoveryCooldownMs(attempts_));
      while (!cancelled() && phase_ != Phase::pausing && phase_ != Phase::paused && phase_ != Phase::restarting &&
             (phase_ == Phase::blocked || std::chrono::steady_clock::now() < until))
        changed_.wait_for(lock, std::chrono::milliseconds(10));
      return !cancelled() && phase_ != Phase::blocked;
    }
    std::optional<MAT_AUDIO_RECOVERY> take_outbound();
    template<class Send>
    bool send_pending_controls(bool background_negotiated, Send send) {
      if (background_negotiated) {
        if (auto reply = take_background_reply()) {
          uint8_t wire[MAT_BACKGROUND_BYTES];
          MatBackgroundEncode(wire, &*reply);
          if (!send(MAT_BACKGROUND_PTYPE, wire, sizeof(wire), "MAT background state")) return false;
        }
      }
      while (auto message = take_outbound()) {
        uint8_t wire[MAT_RECOVERY_V2_BYTES];
        MatRecoveryEncode(wire, &*message);
        if (!send(MAT_RECOVERY_PACKET_TYPE, wire, MatRecoverySize(&*message), "MAT audio recovery")) return false;
      }
      return true;
    }
  };
}
