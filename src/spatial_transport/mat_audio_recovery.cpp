#include "mat_audio_recovery.h"

namespace spatial_transport {
  bool MatAudioRecoveryV1::receive(const MAT_AUDIO_RECOVERY &m) {
    std::lock_guard lock(mutex_);
    if (failed_) return false;
    if (m.verb == MAT_RECOVERY_REQUEST) {
      if (!used_ && m.previousEpoch == current_epoch_) {
        requested_.store(true);
      }
      else if (used_ && m.previousEpoch == active_.previousEpoch) {
        // Both ends may discover the same fault. Preserve the one profile.
        if (!ready_) outbound_ = active_;
      }
      else if (used_ && m.previousEpoch == current_epoch_) {
        failed_ = true;
        requested_.store(true);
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
      requested_.store(true);
    }
    else return false;
    changed_.notify_all();
    return true;
  }

  bool MatAudioRecoveryV1::begin(const MAT_AUDIO_RECOVERY &profile) {
    std::lock_guard lock(mutex_);
    if (used_ || failed_) return false;
    used_ = true;
    ready_ = false;
    active_ = profile;
    active_.verb = MAT_RECOVERY_PREPARE;
    outbound_ = active_;
    requested_.store(true);
    return true;
  }

  bool MatAudioRecoveryV1::start() {
    std::lock_guard lock(mutex_);
    if (!ready_ || failed_) return false;
    active_.verb = MAT_RECOVERY_START;
    outbound_ = active_;
    return true;
  }

  bool MatAudioRecoveryV1::resumed() {
    std::lock_guard lock(mutex_);
    if (failed_) return false;
    current_epoch_ = active_.newEpoch;
    requested_.store(false);
    return true;
  }

  void MatAudioRecoveryV1::fail(uint32_t reason) {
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

  std::optional<MAT_AUDIO_RECOVERY> MatAudioRecoveryV1::take_outbound() {
    std::lock_guard lock(mutex_);
    auto result = outbound_;
    outbound_.reset();
    return result;
  }

  void MatAudioRecovery::enqueue(const MAT_AUDIO_RECOVERY &message) {
    if (!outbound_.empty() && outbound_.back().generation == message.generation &&
        outbound_.back().verb == message.verb) {
      outbound_.back() = message;
    } else {
      outbound_.push_back(message);
    }
  }

  bool MatAudioRecovery::expired(Clock::time_point now) {
    if ((phase_ == Phase::preparing || phase_ == Phase::starting || phase_ == Phase::confirming) &&
        now >= deadline_) {
      fail_locked(MAT_RECOVERY_RETRYABLE);
      return true;
    }
    return false;
  }

  void MatAudioRecovery::fail_locked(uint32_t reason) {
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

  void MatAudioRecovery::initialize(uint64_t epoch, unsigned version, uint32_t ssrc) {
    version_ = version;
    if (version != 2) return legacy_.initialize(epoch);
    session_epoch_ = installed_epoch_ = issued_epoch_ = epoch;
    issued_ssrc_ = ssrc;
  }

  bool MatAudioRecovery::background_transition() {
    std::lock_guard lock(mutex_);
    return phase_ == Phase::pausing || phase_ == Phase::paused || phase_ == Phase::restarting;
  }

  bool MatAudioRecovery::receive_background(const MAT_BACKGROUND &m) {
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

  std::optional<MAT_BACKGROUND> MatAudioRecovery::take_background_reply() {
    std::lock_guard lock(mutex_);
    if (!background_reply_) return {};
    background_reply_ = false;
    return background_;
  }

  bool MatAudioRecovery::receive(const MAT_AUDIO_RECOVERY &m, Clock::time_point now) {
    if (MatRecoveryVersion(&m) != version_) return false;
    if (version_ != 2) return legacy_.receive(m);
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

  bool MatAudioRecovery::begin(MAT_AUDIO_RECOVERY &profile, Clock::time_point deadline) {
    if (version_ != 2) return legacy_.begin(profile);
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

  bool MatAudioRecovery::start(Clock::time_point now) {
    if (version_ != 2) return legacy_.start();
    std::lock_guard lock(mutex_);
    if (expired(now) || phase_ != Phase::preparing || !active_.clientPort) return false;
    phase_ = Phase::starting;
    auto m = active_; m.verb = MAT_RECOVERY_START; enqueue(m);
    return true;
  }

  bool MatAudioRecovery::resumed(Clock::time_point now) {
    if (version_ != 2) return legacy_.resumed();
    std::lock_guard lock(mutex_);
    if (expired(now) || phase_ != Phase::starting) return false;
    installed_epoch_ = active_.newEpoch;
    installed_generation_ = active_.generation;
    phase_ = Phase::confirming;
    suspended.store(false);
    requested.store(false);
    return true;
  }

  void MatAudioRecovery::poll(std::chrono::steady_clock::time_point now) {
    if (version_ != 2) return;
    std::lock_guard lock(mutex_);
    expired(now);
  }

  void MatAudioRecovery::fail(uint32_t reason) {
    if (version_ != 2) return legacy_.fail(reason);
    std::lock_guard lock(mutex_);
    fail_locked(reason);
  }

  void MatAudioRecovery::fail_if_current(uint32_t reason, uint32_t serial) {
    if (version_ != 2) return legacy_.fail(reason);
    std::lock_guard lock(mutex_);
    if (background_.serial == serial && phase_ != Phase::paused && phase_ != Phase::pausing) fail_locked(reason);
  }

  bool MatAudioRecovery::blocked() {
    std::lock_guard lock(mutex_);
    return version_ == 2 && phase_ == Phase::blocked;
  }

  std::optional<MAT_AUDIO_RECOVERY> MatAudioRecovery::take_outbound() {
    if (version_ != 2) return legacy_.take_outbound();
    std::lock_guard lock(mutex_);
    if (outbound_.empty()) return {};
    auto result = outbound_.front();
    outbound_.pop_front();
    return result;
  }
}  // namespace spatial_transport
