#pragma once
#ifndef NOMINMAX
  #define NOMINMAX
#endif
#include "../../src/platform/windows/PolicyConfig.h"
#include "bed_source.h"
#include "../../src/platform/windows/audio_route_journal.h"
#include <functional>

namespace sonic_live {
  // The publisher runs as the interactive user. A SYSTEM Sunshine service's
  // default-output policy does not necessarily route that user's desktop audio.
  class BedRoute {
    struct Apartment {
      Apartment() { bed_hr(CoInitializeEx(nullptr, COINIT_MULTITHREADED), "BED_ROUTE_COM"); }
      ~Apartment() { CoUninitialize(); }
    } apartment_;
    Microsoft::WRL::ComPtr<IMMDeviceEnumerator> enumerator_;
    Microsoft::WRL::ComPtr<IPolicyConfig> policy_;
    std::wstring endpoint_;
    audio_route::RouteOwner owner_ {};

    std::wstring
    current(ERole role) {
      Microsoft::WRL::ComPtr<IMMDevice> device;
      const auto hr = enumerator_->GetDefaultAudioEndpoint(eRender, role, &device);
      if (hr == E_NOTFOUND) return {};
      bed_hr(hr, "BED_ROUTE_READ_DEFAULT");
      LPWSTR id = nullptr;
      bed_hr(device->GetId(&id), "BED_ROUTE_CURRENT_ID");
      std::wstring value(id);
      CoTaskMemFree(id);
      return value;
    }

  public:
    BedRoute() {
      bed_hr(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_)), "BED_ROUTE_ENUMERATOR");
      bed_hr(CoCreateInstance(__uuidof(CPolicyConfigClient), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&policy_)), "BED_ROUTE_POLICY");
    }
    explicit BedRoute(const std::wstring &requested): BedRoute() {
      Microsoft::WRL::ComPtr<IMMDevice> device;
      if (requested == L"default")
        bed_hr(enumerator_->GetDefaultAudioEndpoint(eRender, eMultimedia, &device), "BED_ROUTE_DEFAULT");
      else
        bed_hr(enumerator_->GetDevice(requested.c_str(), &device), "BED_ROUTE_ENDPOINT");
      LPWSTR id = nullptr;
      bed_hr(device->GetId(&id), "BED_ROUTE_ENDPOINT_ID");
      endpoint_ = id;
      CoTaskMemFree(id);
    }
    const std::wstring &
    endpoint() const { return endpoint_; }
    void
    start(const std::function<bool()> &requested = {}) {
      if (owner_.pid) return;
      audio_route::BedRouteJournal journal;
      if (requested && !requested()) return;
      auto state = journal.load();
      owner_ = journal.new_owner();
      try {
        state.take(owner_, endpoint_, [&](size_t role) { return current(ERole(role)); },
          [&](size_t role, const auto &id) { bed_hr(policy_->SetDefaultEndpoint(id.c_str(), ERole(role)), "BED_ROUTE_SELECT"); },
          [&](const auto &record) { journal.save(record); }, rollback_error);
      } catch (...) {
        // take() rolled the partial handoff back. An already-ended old owner
        // cannot perform the final release when the new selection fails.
        auto previous = journal.load();
        if (previous.owner.pid && journal.status(previous.owner) == audio_route::OwnerStatus::ended)
          release_locked(journal, previous, previous.owner);
        throw;
      }
      printf("BED_ROUTE_SELECTED endpoint=%ls interactiveUser=1\n", endpoint_.c_str());
    }
    void enforce() {
      // Defaults are normally stable. Re-read under the lock before a write so
      // a stale helper cannot fight a newer lease.
      for (int role = 0; role < 3; ++role) {
        try {
          if (current(ERole(role)) == endpoint_) continue;
        } catch (const std::exception &) {
          // Re-read under the owner lock; the other two roles still need enforcement.
        }
        audio_route::BedRouteJournal journal;
        journal.load().enforce(owner_, [&](size_t r) { return current(ERole(r)); },
          [&](size_t r, const auto &id) { bed_hr(policy_->SetDefaultEndpoint(id.c_str(), ERole(r)), "BED_ROUTE_KEEP"); });
        break;
      }
    }
    static void rollback_error(size_t role, const char *error) {
      fprintf(stderr, "BED_ROUTE_ROLLBACK_FAILED role=%zu %s\n", role, error);
    }
    bool release_locked(audio_route::BedRouteJournal &journal, audio_route::BedRouteState &state, audio_route::RouteOwner ending) {
      return state.release(ending, [&](size_t r) { return current(ERole(r)); },
        [&](size_t r, const auto &id) { bed_hr(policy_->SetDefaultEndpoint(id.c_str(), ERole(r)), "BED_ROUTE_RESTORE"); },
        [&](const auto &record) { journal.save(record); },
        [](size_t role, const char *error) { fprintf(stderr, "BED_ROUTE_RESTORE_FAILED role=%zu %s\n", role, error); });
    }
    bool
    restore() noexcept {
      if (!owner_.pid) return true;
      try {
        audio_route::BedRouteJournal journal;
        auto state = journal.load();
        const auto okay = release_locked(journal, state, owner_);
        if (okay) owner_ = {};
        puts(okay ? "BED_ROUTE_RELEASED" : "BED_ROUTE_RELEASE_INCOMPLETE");
        return okay;
      } catch (const std::exception &e) {
        fprintf(stderr, "BED_ROUTE_RESTORE_FAILED %s\n", e.what());
        return false;
      }
    }
    ~BedRoute() { restore(); }
    static int restore_abandoned(audio_route::RouteOwner verified = {}) {
      if (!audio_route::BedRouteJournal::exists()) return 0;
      BedRoute route;
      audio_route::BedRouteJournal journal;
      auto state = journal.load();
      if (verified.pid && (verified != state.owner || state.pending.pid))
        return state.owner.pid || state.pending.pid ? audio_route::owner_denied_exit : 0;
      const bool rolled_back = state.rollback([&](size_t r) { return route.current(ERole(r)); },
        [&](size_t r, const auto &id) { bed_hr(route.policy_->SetDefaultEndpoint(id.c_str(), ERole(r)), "BED_ROUTE_ROLLBACK"); },
        [&](const auto &record) { journal.save(record); }, rollback_error);
      if (!state.owner.pid) return rolled_back ? 0 : 1;
      const auto status = journal.status(state.owner);
      if (status == audio_route::OwnerStatus::live) return rolled_back ? 0 : 1;
      if (status == audio_route::OwnerStatus::denied && !verified.pid) return audio_route::owner_denied_exit;
      return route.release_locked(journal, state, state.owner) ? 0 : 1;
    }
  };

  template<class Route>
  void maintain_route_lease(Route &route, HANDLE pipe, bool keep_default) {
    bool reported = false;
    const auto enforce = [&] {
      try {
        route.enforce();
        reported = false;
      } catch (const std::exception &e) {
        if (!reported) fprintf(stderr, "BED_ROUTE_KEEP_RETRY %s\n", e.what());
        reported = true;
      }
    };
    char ready = 1;
    DWORD count = 0;
    if (WriteFile(pipe, &ready, 1, &count, nullptr) && count == 1)
      while (true) {
        DWORD available = 0;
        if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) break;
        if (available) {
          char mode = 0;
          if (!ReadFile(pipe, &mode, 1, &count, nullptr) || count != 1 || (mode != 'K' && mode != 'U')) break;
          keep_default = mode == 'K';
          if (keep_default) enforce();
          if (!WriteFile(pipe, &mode, 1, &count, nullptr) || count != 1) break;
          continue;
        }
        if (keep_default) enforce();
        Sleep(100);
      }
  }

  inline int desktop_audio_route(const wchar_t *endpoint, const wchar_t *lifetime, bool keep_default = false) {
    if (std::wstring_view(lifetime).starts_with(LR"(\\.\pipe\SunshineMatDesktop-)")) {
      auto pipe = CreateFileW(lifetime, FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
      if (pipe == INVALID_HANDLE_VALUE) return 1;
      struct Close { HANDLE pipe; ~Close() { CloseHandle(pipe); } } close {pipe};
      try {
        BedRoute route(endpoint);
        route.start([&] { return PeekNamedPipe(pipe, nullptr, 0, nullptr, nullptr, nullptr) != FALSE; });
        maintain_route_lease(route, pipe, keep_default);
        return route.restore() ? 0 : 1;
      } catch (const std::exception &e) {
        fprintf(stderr, "MAT desktop audio route failed: %s\n", e.what());
        return 1;
      }
    }
    HANDLE lease = OpenMutexW(SYNCHRONIZE, FALSE, lifetime);
    if (!lease) return 1;
    int result = 0;
    try {
      const DWORD first = WaitForSingleObject(lease, 0);
      if (first == WAIT_TIMEOUT) {
        BedRoute route(endpoint);
        route.start();
        const DWORD end = WaitForSingleObject(lease, INFINITE);
        if (!route.restore() || (end != WAIT_OBJECT_0 && end != WAIT_ABANDONED))
          throw std::runtime_error("Desktop route ended unexpectedly");
      } else if (first != WAIT_OBJECT_0 && first != WAIT_ABANDONED) {
        throw std::runtime_error("Desktop route owner unavailable");
      }
    } catch (const std::exception &e) {
      fprintf(stderr, "MAT desktop audio route failed: %s\n", e.what());
      result = 1;
    }
    CloseHandle(lease);
    return result;
  }
}  // namespace sonic_live
