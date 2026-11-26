#pragma once
#include <array>
#include <cstdint>
#include <exception>
#include <string>

namespace audio_route {
  struct RouteOwner {
    uint32_t pid = 0;
    uint64_t created = 0, lease = 0;
    bool operator==(const RouteOwner &) const = default;
  };

  // One record per Windows user, shared by every process that can set a MAT route.
  // A caller holds the journal lock across reading, persisting and applying changes.
  struct BedRouteState {
    RouteOwner owner;
    std::wstring endpoint;
    std::array<std::wstring, 3> original, transitioning_from;

    bool owns(size_t role, const std::wstring &device) const {
      return owner.pid && !original[role].empty() && !device.empty() && (device == endpoint || device == transitioning_from[role]);
    }

    template<class Read, class Write, class Save>
    void take(RouteOwner next_owner, const std::wstring &target, Read read, Write write, Save save) {
      if (owner == next_owner) return;
      BedRouteState next {next_owner, target, {}, {}};
      std::array<std::wstring, 3> current;
      for (size_t role = 0; role < current.size(); ++role) {
        current[role] = read(role);
        if (owns(role, current[role])) {
          next.original[role] = original[role];
          if (current[role] != target) next.transitioning_from[role] = current[role];
        } else {
          next.original[role] = current[role];
        }
      }
      save(next); // The original defaults must survive partial selection or process exit.
      *this = next;
      for (size_t role = 0; role < current.size(); ++role)
        if (current[role] != target) write(role, target);
      if (transitioning_from != std::array<std::wstring, 3>{}) {
        transitioning_from = {};
        save(*this);
      }
    }

    template<class Read, class Write, class Save, class Failed>
    bool release(RouteOwner ending, Read read, Write write, Save save, Failed failed) {
      if (!owner.pid || owner != ending) return true;
      bool okay = true;
      for (size_t role = 0; role < original.size(); ++role) {
        try {
          if (!original[role].empty()) {
            const auto current = read(role);
            if (current != original[role] && owns(role, current)) write(role, original[role]);
          }
          original[role].clear();
          transitioning_from[role].clear();
        } catch (const std::exception &e) {
          okay = false;
          failed(role, e.what());
        }
      }
      if (okay) *this = {};
      save(*this);
      return okay;
    }
  };
}
