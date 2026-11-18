#pragma once

#include <array>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace spatial_audio {
  // Producers only copy bounded snapshots. A slow sink never owns the mailbox
  // mutex during formatting or I/O. Each kind has a slot so a timing update
  // cannot overwrite a pending fault. Destruction drains outstanding records.
  template<class Record, std::size_t Slots>
  class MatAsyncLog {
    std::array<std::optional<Record>, Slots> pending_;
    std::mutex mutex_;
    std::condition_variable changed_;
    bool ready_ = false;
    bool stopping_ = false;
    std::function<void(const Record &)> write_;
    std::thread writer_;

    void run() {
      for (;;) {
        decltype(pending_) batch;
        {
          std::unique_lock lock(mutex_);
          changed_.wait(lock, [&] { return ready_ || stopping_; });
          if (!ready_) return;
          batch.swap(pending_);
          ready_ = false;
        }
        for (const auto &record : batch) {
          if (record) write_(*record);
        }
      }
    }

  public:
    explicit MatAsyncLog(std::function<void(const Record &)> write):
        write_(std::move(write)), writer_([this] { run(); }) {}
    ~MatAsyncLog() {
      {
        std::lock_guard lock(mutex_);
        stopping_ = true;
      }
      changed_.notify_one();
      writer_.join();
    }

    void post(std::size_t slot, const Record &record, bool keep_first = false) {
      {
        std::lock_guard lock(mutex_);
        if (keep_first && pending_[slot]) return;
        pending_[slot] = record;
        ready_ = true;
      }
      changed_.notify_one();
    }
  };
}
