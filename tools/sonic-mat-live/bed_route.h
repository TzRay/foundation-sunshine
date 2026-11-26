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
      if (FAILED(enumerator_->GetDefaultAudioEndpoint(eRender, role, &device))) return {};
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
      state.take(owner_, endpoint_, [&](int role) {
        auto id = current(ERole(role));
        printf("BED_ROUTE_SAVE role=%d endpoint=%ls\n", role, id.c_str());
        return id;
      },
        [&](int role, const std::wstring &id) { bed_hr(policy_->SetDefaultEndpoint(id.c_str(), ERole(role)), "BED_ROUTE_SELECT"); },
        [&](const auto &record) { journal.save(record); });
      printf("BED_ROUTE_SELECTED endpoint=%ls interactiveUser=1\n", endpoint_.c_str());
    }
    bool
    restore() noexcept {
      if (!owner_.pid) return true;
      try {
        audio_route::BedRouteJournal journal;
        auto state = journal.load();
        const auto okay = state.release(owner_, [&](int role) { return current(ERole(role)); },
          [&](int role, const std::wstring &id) {
            bed_hr(policy_->SetDefaultEndpoint(id.c_str(), ERole(role)), "BED_ROUTE_RESTORE");
            printf("BED_ROUTE_RESTORED role=%d endpoint=%ls\n", role, id.c_str());
          },
          [&](const auto &record) { journal.save(record); },
          [](int role, const char *error) { printf("BED_ROUTE_RESTORE_FAILED role=%d %s\n", role, error); });
        if (okay) owner_ = {};
        puts(okay ? "BED_ROUTE_RELEASED" : "BED_ROUTE_RELEASE_INCOMPLETE");
        return okay;
      } catch (const std::exception &e) {
        fprintf(stderr, "BED_ROUTE_RESTORE_FAILED %s\n", e.what());
        return false;
      }
    }
    ~BedRoute() { restore(); }
    static bool restore_abandoned() {
      if (!audio_route::BedRouteJournal::exists()) return true;
      BedRoute route;
      {
        audio_route::BedRouteJournal journal;
        const auto record = journal.load();
        if (!record.owner.pid || !journal.owner_ended(record.owner)) return true;
        route.owner_ = record.owner;
      }
      return route.restore();
    }
  };

  inline int desktop_audio_route(const wchar_t *endpoint, const wchar_t *lifetime) {
    if (std::wstring_view(lifetime).starts_with(LR"(\\.\pipe\SunshineMatDesktop-)")) {
      auto pipe = CreateFileW(lifetime, FILE_READ_DATA | FILE_WRITE_DATA | SYNCHRONIZE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
      if (pipe == INVALID_HANDLE_VALUE) return 1;
      struct Close { HANDLE pipe; ~Close() { CloseHandle(pipe); } } close {pipe};
      try {
        BedRoute route(endpoint);
        route.start([&] { return PeekNamedPipe(pipe, nullptr, 0, nullptr, nullptr, nullptr) != FALSE; });
        char ready = 1;
        DWORD count = 0;
        if (WriteFile(pipe, &ready, 1, &count, nullptr) && count == 1)
          ReadFile(pipe, &ready, 1, &count, nullptr);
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
