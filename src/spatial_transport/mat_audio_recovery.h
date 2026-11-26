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
    std::mutex mutex_;
    std::condition_variable changed_;
    uint64_t current_epoch_ = 0;
    bool used_ = false, ready_ = false, failed_ = false;
    MAT_AUDIO_RECOVERY active_ {};
    std::optional<MAT_AUDIO_RECOVERY> outbound_;

  public:
    std::atomic<bool> requested { false };
    std::atomic<bool> suspended { false };

    void initialize(uint64_t epoch) { current_epoch_ = epoch; }
    bool receive(const MAT_AUDIO_RECOVERY &m) {
      std::lock_guard lock(mutex_);
      if (failed_) return false;
      if (m.verb == MAT_RECOVERY_REQUEST) {
        if (!used_ && m.previousEpoch == current_epoch_) {
          requested.store(true);
        }
        else if (used_ && m.previousEpoch == active_.previousEpoch) {
          // Both ends may discover the same fault. Preserve the one profile.
          if (!ready_) outbound_ = active_;
        }
        else if (used_ && m.previousEpoch == current_epoch_) {
          failed_ = true;
          requested.store(true);
        }
        else return false;
      }
      else if (m.verb == MAT_RECOVERY_READY && used_ && MatRecoveryMatchesProfile(&active_, &m)) {
        if (ready_ && active_.clientPort != m.clientPort) return false;
        active_.clientPort = m.clientPort;
        ready_ = true;
        if (active_.verb == MAT_RECOVERY_START) outbound_ = active_;
      }
      else if (m.verb == MAT_RECOVERY_FAIL &&
               (m.previousEpoch == current_epoch_ || (used_ && m.previousEpoch == active_.previousEpoch))) {
        failed_ = true;
        requested.store(true);
      }
      else return false;
      changed_.notify_all();
      return true;
    }
    bool begin(const MAT_AUDIO_RECOVERY &profile) {
      std::lock_guard lock(mutex_);
      if (used_ || failed_) return false;
      used_ = true;
      ready_ = false;
      active_ = profile;
      active_.verb = MAT_RECOVERY_PREPARE;
      outbound_ = active_;
      requested.store(true);
      return true;
    }
    template<class Cancel>
    bool wait_ready(std::chrono::steady_clock::time_point deadline, Cancel cancelled) {
      using namespace std::chrono_literals;
      std::unique_lock lock(mutex_);
      while (!ready_ && !failed_ && !cancelled() && std::chrono::steady_clock::now() < deadline)
        changed_.wait_for(lock, 10ms);
      return ready_ && !failed_ && !cancelled();
    }
    bool start() {
      std::lock_guard lock(mutex_);
      if (!ready_ || failed_) return false;
      active_.verb = MAT_RECOVERY_START;
      outbound_ = active_;
      return true;
    }
    bool resumed() {
      std::lock_guard lock(mutex_);
      if (failed_) return false;
      current_epoch_ = active_.newEpoch;
      requested.store(false);
      return true;
    }
    void fail(uint32_t reason) {
      std::lock_guard lock(mutex_);
      failed_ = true;
      MAT_AUDIO_RECOVERY m = active_;
      m.verb = MAT_RECOVERY_FAIL;
      m.generation = 1;
      if (!m.previousEpoch) m.previousEpoch = current_epoch_;
      m.reason = reason;
      outbound_ = m;
      changed_.notify_all();
    }
    std::optional<MAT_AUDIO_RECOVERY> take_outbound() {
      std::lock_guard lock(mutex_);
      auto result = outbound_;
      outbound_.reset();
      return result;
    }
  };

  // v1 remains wire/behavior compatible. v2 is owned by the same audio thread;
  // control callbacks only validate a message and wake that owner.
  class MatAudioRecovery: public MatAudioRecoveryV1 {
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
    void enqueue(const MAT_AUDIO_RECOVERY &message) {
      if (!outbound_.empty() && outbound_.back().generation == message.generation &&
          outbound_.back().verb == message.verb) {
        outbound_.back() = message;
      } else {
        outbound_.push_back(message);
      }
    }
    bool expired(Clock::time_point now) {
      if ((phase_ == Phase::preparing || phase_ == Phase::starting || phase_ == Phase::confirming) &&
          now >= deadline_) {
        fail_locked(MAT_RECOVERY_RETRYABLE);
        return true;
      }
      return false;
    }
    std::chrono::steady_clock::time_point deadline_ {}, background_drain_deadline_ {};

    void fail_locked(uint32_t reason) {
      if (phase_ == Phase::blocked) return;
      if (phase_ == Phase::failed && reason != MAT_RECOVERY_BLOCKED) return;
      phase_ = reason == MAT_RECOVERY_BLOCKED ? Phase::blocked : Phase::failed;
      if (phase_ == Phase::blocked && resume_pending_) {
        // A source can become permanently unavailable before PREPARE exists.
        // A v2 FAIL for the fenced generation cannot acknowledge that outcome.
        background_.verb = MAT_BG_BLOCKED;
        background_reply_ = true;
      }
      requested.store(true);
      suspended.store(true);
      if (active_.generation) {
        auto m = active_;
        m.verb = MAT_RECOVERY_FAIL;
        m.reason = reason;
        enqueue(m);
      }
      changed_.notify_all();
    }

  public:
    void initialize(uint64_t epoch, unsigned version = 1, uint32_t ssrc = 0) {
      version_ = version;
      if (version != 2) return MatAudioRecoveryV1::initialize(epoch);
      session_epoch_ = installed_epoch_ = issued_epoch_ = epoch;
      issued_ssrc_ = ssrc;
    }
    uint32_t background_serial() const { return background_serial_.load(); }
    bool background_transition() {
      std::lock_guard lock(mutex_);
      return phase_ == Phase::pausing || phase_ == Phase::paused || phase_ == Phase::restarting;
    }
    bool receive_background(const MAT_BACKGROUND &m) {
      std::lock_guard lock(mutex_);
      if (version_ != 2 || m.sessionEpoch != session_epoch_ || !m.serial ||
          (m.verb != MAT_BG_SUSPEND && m.verb != MAT_BG_RESUME) || m.generation > active_.generation) return false;
      if (m.serial == background_.serial) {
        bool pause = m.verb == MAT_BG_SUSPEND;
        if (background_.verb == MAT_BG_BLOCKED) { background_reply_ = true; return true; }
        if (pause != (background_.verb == MAT_BG_SUSPENDED)) return false;
        if (!pause || phase_ == Phase::paused) background_reply_ = true;
        if (!pause && phase_ == Phase::preparing) enqueue(active_);
        return true;
      }
      if (background_.serial && (int32_t)(m.serial - background_.serial) <= 0) return false;
      background_ = m;
      background_.generation = active_.generation; // immutable fence for this transition
      if (phase_ == Phase::blocked) {
        background_.verb = MAT_BG_BLOCKED;
        background_reply_ = true;
        background_serial_.store(m.serial);
        return true;
      }
      background_.verb = m.verb == MAT_BG_SUSPEND ? MAT_BG_SUSPENDED : MAT_BG_RESUMING;
      resume_pending_ = background_reply_ = m.verb == MAT_BG_RESUME;
      phase_ = m.verb == MAT_BG_SUSPEND ? Phase::pausing : Phase::restarting;
      if (phase_ == Phase::pausing) background_drain_deadline_ = Clock::now() + std::chrono::milliseconds(MAT_RECOVERY_TIMEOUT_MS);
      outbound_.clear();
      suspended.store(true);
      requested.store(true);
      background_serial_.store(m.serial);
      changed_.notify_all();
      return true;
    }
    std::optional<MAT_BACKGROUND> take_background_reply() {
      std::lock_guard lock(mutex_);
      if (!background_reply_) return {};
      background_reply_ = false;
      return background_;
    }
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
    bool receive(const MAT_AUDIO_RECOVERY &m, Clock::time_point now = Clock::now()) {
      if (MatRecoveryVersion(&m) != version_) return false;
      if (version_ != 2) return MatAudioRecoveryV1::receive(m);
      std::lock_guard lock(mutex_);
      if (background_.serial && m.generation <= background_.generation) return false;
      if (m.verb == MAT_RECOVERY_REQUEST) {
        // Reports identify installed media, not the last healthy media. A
        // report during preparation is merged into that existing attempt.
        if (m.generation != installed_generation_ || m.previousEpoch != installed_epoch_) return false;
        if (phase_ == Phase::blocked) return true;
        if (m.reason == MAT_RECOVERY_BLOCKED) fail_locked(m.reason);
        else if (phase_ == Phase::running || phase_ == Phase::playing || phase_ == Phase::confirming)
          fail_locked(MAT_RECOVERY_RETRYABLE);
        return true;
      }
      if (!active_.generation || !MatRecoveryMatchesProfile(&active_, &m)) return false;
      // Blocked can upgrade an already failed attempt; it cannot revive it.
      if (m.verb == MAT_RECOVERY_FAIL) {
        if (active_.clientPort && m.clientPort && active_.clientPort != m.clientPort) return false;
        fail_locked(m.reason);
        return true;
      }
      if (expired(now) || phase_ == Phase::failed || phase_ == Phase::blocked) return false;
      if (m.verb == MAT_RECOVERY_READY) {
        if (!m.clientPort || (active_.clientPort && active_.clientPort != m.clientPort)) return false;
        if (phase_ == Phase::preparing) active_.clientPort = m.clientPort;
        else if (phase_ == Phase::starting || phase_ == Phase::confirming || phase_ == Phase::playing) {
          auto reply = active_; reply.verb = MAT_RECOVERY_START; enqueue(reply);
        }
        else return false;
      }
      else if (m.clientPort == active_.clientPort && m.verb == MAT_RECOVERY_PLAYING &&
               (phase_ == Phase::confirming || phase_ == Phase::playing)) {
        phase_ = Phase::playing;
      }
      else if (m.clientPort == active_.clientPort && m.verb == MAT_RECOVERY_STABLE && phase_ == Phase::playing) {
        attempts_ = 0;
        resume_pending_ = false;
      }
      else return false;
      changed_.notify_all();
      return true;
    }
    bool begin(MAT_AUDIO_RECOVERY &profile, Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(MAT_RECOVERY_TIMEOUT_MS)) {
      if (version_ != 2) return MatAudioRecoveryV1::begin(profile);
      std::lock_guard lock(mutex_);
      if (phase_ == Phase::blocked || phase_ == Phase::pausing || phase_ == Phase::paused ||
          phase_ == Phase::preparing || phase_ == Phase::starting ||
          active_.generation == UINT32_MAX || issued_epoch_ == INT64_MAX || issued_ssrc_ == UINT32_MAX) return false;
      profile.version = 2;
      profile.generation = active_.generation + 1;
      // Issued identities are never reused, including attempts that fail before
      // READY. previousEpoch names the previous issued profile, not health.
      profile.previousEpoch = issued_epoch_;
      profile.newEpoch = ++issued_epoch_;
      profile.ssrc = ++issued_ssrc_;
      profile.reason = MAT_RECOVERY_RETRYABLE;
      active_ = profile;
      active_.verb = MAT_RECOVERY_PREPARE;
      enqueue(active_);
      if (phase_ != Phase::restarting && attempts_ < 5) ++attempts_;
      phase_ = Phase::preparing;
      deadline_ = deadline;
      requested.store(true);
      suspended.store(true);
      return true;
    }
    template<class Cancel>
    bool wait_ready(std::chrono::steady_clock::time_point deadline, Cancel cancelled) {
      if (version_ != 2) return MatAudioRecoveryV1::wait_ready(deadline, cancelled);
      std::unique_lock lock(mutex_);
      while (phase_ == Phase::preparing && !active_.clientPort && !cancelled() && std::chrono::steady_clock::now() < deadline)
        changed_.wait_for(lock, std::chrono::milliseconds(10));
      return !expired(Clock::now()) && phase_ == Phase::preparing && active_.clientPort && !cancelled();
    }
    bool start() {
      if (version_ != 2) return MatAudioRecoveryV1::start();
      std::lock_guard lock(mutex_);
      if (expired(Clock::now()) || phase_ != Phase::preparing || !active_.clientPort) return false;
      phase_ = Phase::starting;
      auto m = active_; m.verb = MAT_RECOVERY_START; enqueue(m);
      return true;
    }
    bool resumed() {
      if (version_ != 2) return MatAudioRecoveryV1::resumed();
      std::lock_guard lock(mutex_);
      if (expired(Clock::now()) || phase_ != Phase::starting) return false;
      installed_epoch_ = active_.newEpoch;
      installed_generation_ = active_.generation;
      phase_ = Phase::confirming;
      suspended.store(false);
      requested.store(false);
      return true;
    }
    void poll(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) {
      if (version_ != 2) return;
      std::lock_guard lock(mutex_);
      expired(now);
    }
    void fail(uint32_t reason) {
      if (version_ != 2) return MatAudioRecoveryV1::fail(reason);
      std::lock_guard lock(mutex_);
      fail_locked(reason);
    }
    void fail_if_current(uint32_t reason, uint32_t serial) {
      if (version_ != 2) return MatAudioRecoveryV1::fail(reason);
      std::lock_guard lock(mutex_);
      if (background_.serial == serial && phase_ != Phase::paused && phase_ != Phase::pausing) fail_locked(reason);
    }
    bool blocked() {
      std::lock_guard lock(mutex_);
      return version_ == 2 && phase_ == Phase::blocked;
    }
    template<class Cancel>
    bool wait_retry(Cancel cancelled) {
      std::unique_lock lock(mutex_);
      auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(MatRecoveryCooldownMs(attempts_));
      while (!cancelled() && phase_ != Phase::pausing && phase_ != Phase::paused && phase_ != Phase::restarting &&
             (phase_ == Phase::blocked || std::chrono::steady_clock::now() < until))
        changed_.wait_for(lock, std::chrono::milliseconds(10));
      return !cancelled() && phase_ != Phase::blocked;
    }
    std::optional<MAT_AUDIO_RECOVERY> take_outbound() {
      if (version_ != 2) return MatAudioRecoveryV1::take_outbound();
      std::lock_guard lock(mutex_);
      if (outbound_.empty()) return {};
      auto result = outbound_.front();
      outbound_.pop_front();
      return result;
    }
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
