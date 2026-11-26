#pragma once
#include <windows.h>
#include <wtsapi32.h>
#include <condition_variable>
#include <mutex>
#include <set>

namespace sunshinesvc {
  // SCM can announce the same session more than once. Leave an in-progress
  // session in the set until its worker returns, including across LOGON/UNLOCK.
  class AudioLoginRecovery {
    std::mutex mutex_;
    std::condition_variable changed_;
    std::set<DWORD> sessions_;
    bool stopped_ = false;
  public:
    void notify(DWORD event, DWORD session) {
      if (event != WTS_SESSION_LOGON && event != WTS_SESSION_UNLOCK) return;
      std::lock_guard lock(mutex_);
      if (sessions_.insert(session).second) changed_.notify_one();
    }
    template<class Restore>
    void run(Restore restore) {
      std::unique_lock lock(mutex_);
      for (;;) {
        changed_.wait(lock, [&] { return stopped_ || !sessions_.empty(); });
        if (stopped_) return;
        const auto session = *sessions_.begin();
        lock.unlock();
        restore(session);
        lock.lock();
        sessions_.erase(session);
      }
    }
    void stop() {
      std::lock_guard lock(mutex_);
      stopped_ = true;
      changed_.notify_one();
    }
  };
}
