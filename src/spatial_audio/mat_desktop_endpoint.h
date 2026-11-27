#pragma once
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace spatial_audio {
  // The host selects a WASAPI endpoint. The desktop reader acknowledges it
  // after publishing a full cycle from that exact device. A request never changes an encoder.
  class MatDesktopEndpoint {
    struct Record {
      ULONG generation, ready, failed;
      wchar_t requested[128];
      char error[384];
    };
    HANDLE mutex_ = nullptr, mapping_ = nullptr;
    Record *record_ = nullptr;
    // Host-side diagnostic survives retirement of the mapped record.
    std::atomic<ULONG> last_requested_ {0};
    // A process failure can precede the first endpoint request (generation 0).
    static constexpr ULONG stopped = (std::numeric_limits<ULONG>::max)();
    template <class Char, size_t N>
    static std::basic_string_view<Char> field(const Char (&value)[N]) {
      const auto end = std::find(value, value + N, Char {});
      if (end == value + N) throw std::runtime_error("Incomplete WASAPI endpoint selection record");
      return {value, size_t(end - value)};
    }
    void check_running() const {
      if (record_->failed == stopped) throw std::runtime_error(std::string(field(record_->error)));
    }
    std::string active_locked() const {
      if (!record_->generation || record_->generation != record_->ready || record_->failed) return {};
      std::string endpoint;
      for (const auto c : field(record_->requested)) endpoint.push_back(static_cast<char>(c));
      return endpoint;
    }
    void set_error(const char *message) {
      const auto length = (std::min)(strlen(message), std::size(record_->error) - 1);
      memcpy(record_->error, message, length);
      record_->error[length] = 0;
    }
    ULONG new_generation() {
      record_->ready = record_->failed = 0;
      record_->generation = record_->generation >= stopped - 1 ? 1 : record_->generation + 1;
      last_requested_.store(record_->generation);
      return record_->generation;
    }
    class Lock {
      HANDLE mutex_;
    public:
      Lock(HANDLE mutex, Record &record): mutex_(mutex) {
        const auto result = WaitForSingleObject(mutex_, 250);
        if (result != WAIT_OBJECT_0 && result != WAIT_ABANDONED)
          throw std::runtime_error("WASAPI endpoint selection lock unavailable");
        if (result == WAIT_ABANDONED) {
          // The previous owner may have died between writing a string and
          // publishing its generation. Retire this mapping before any read.
          record.ready = record.generation = 0;
          record.requested[0] = 0;
          constexpr char message[] = "WASAPI endpoint selection was interrupted";
          memcpy(record.error, message, sizeof(message));
          record.failed = stopped;
        }
      }
      ~Lock() { ReleaseMutex(mutex_); }
    };
    void close() {
      if (record_) UnmapViewOfFile(record_);
      if (mapping_) CloseHandle(mapping_);
      if (mutex_) CloseHandle(mutex_);
    }
  public:
    struct Request { ULONG generation; std::wstring endpoint; };

    MatDesktopEndpoint(const std::wstring &name, bool create, SECURITY_ATTRIBUTES *acl = nullptr) {
      const auto mutex_name = name + L"-endpoint-lock", mapping_name = name + L"-endpoint";
      try {
        mutex_ = create ? CreateMutexW(acl, FALSE, mutex_name.c_str()) :
          OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE, mutex_name.c_str());
        if (!mutex_ || (create && GetLastError() == ERROR_ALREADY_EXISTS))
          throw std::system_error(GetLastError(), std::system_category(), "Open WASAPI endpoint lock");
        mapping_ = create ? CreateFileMappingW(INVALID_HANDLE_VALUE, acl, PAGE_READWRITE, 0, sizeof(Record), mapping_name.c_str()) :
          OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, mapping_name.c_str());
        if (!mapping_ || (create && GetLastError() == ERROR_ALREADY_EXISTS))
          throw std::system_error(GetLastError(), std::system_category(), "Open WASAPI endpoint selection");
        record_ = static_cast<Record *>(MapViewOfFile(mapping_, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(Record)));
        if (!record_) throw std::system_error(GetLastError(), std::system_category(), "Map WASAPI endpoint selection");
      } catch (...) { close(); throw; }
    }
    MatDesktopEndpoint(const MatDesktopEndpoint &) = delete;
    ~MatDesktopEndpoint() { close(); }

    ULONG select(const std::wstring &endpoint) {
      if (endpoint.empty() || endpoint.size() >= std::size(record_->requested))
        throw std::invalid_argument("Invalid WASAPI render endpoint");
      Lock lock(mutex_, *record_);
      check_running();
      std::copy(endpoint.begin(), endpoint.end(), record_->requested);
      record_->requested[endpoint.size()] = 0;
      return new_generation();
    }
    // The publisher is still alive. Reopen its WASAPI reader on the same
    // endpoint only if that reader reported a failure for our selection.
    ULONG retry_reader(ULONG generation) {
      Lock lock(mutex_, *record_);
      check_running();
      if (!generation || record_->generation != generation) throw std::runtime_error("WASAPI endpoint selection was superseded");
      return record_->failed == generation ? new_generation() : generation;
    }
    void capture_stopped(const char *message) {
      Lock lock(mutex_, *record_);
      if (!record_->failed) set_error(message);
      record_->failed = stopped;
    }
    ULONG last_requested() const { return last_requested_.load(); }
    Request request() const {
      Lock lock(mutex_, *record_);
      check_running();
      return {record_->generation, std::wstring(field(record_->requested))};
    }
    void complete(ULONG generation, const std::wstring &opened, const char *error = nullptr) {
      Lock lock(mutex_, *record_);
      if (record_->generation != generation || record_->failed == generation || record_->failed == stopped) return;
      const auto requested = field(record_->requested);
      if (!error && (opened.size() != requested.size() || _wcsnicmp(opened.c_str(), requested.data(), requested.size())))
        error = "WASAPI opened a different render endpoint";
      if (error) {
        set_error(error);
        record_->failed = generation;
      } else record_->ready = generation;
    }
    bool ready(ULONG generation) const {
      Lock lock(mutex_, *record_);
      check_running();
      if (record_->generation != generation) throw std::runtime_error("WASAPI endpoint selection was superseded");
      if (record_->failed == generation) throw std::runtime_error(std::string(field(record_->error)));
      return record_->ready == generation;
    }
    std::string reported_error() const {
      Lock lock(mutex_, *record_);
      return record_->failed ? std::string(field(record_->error)) : std::string {};
    }
    std::string active(ULONG *generation = nullptr) const {
      Lock lock(mutex_, *record_);
      if (generation) *generation = record_->generation;
      return active_locked();
    }

    struct Observation {
      std::string endpoint;
      ULONG generation = 0;
      std::string error;
    };
    Observation observe() const {
      try {
        Lock lock(mutex_, *record_);
        if (record_->failed) return {{}, record_->generation, std::string(field(record_->error))};
        return {active_locked(), record_->generation, {}};
      } catch (const std::runtime_error &e) {
        return {{}, 0, e.what()};
      }
    }
  };
}
