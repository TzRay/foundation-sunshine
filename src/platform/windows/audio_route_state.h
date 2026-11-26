#pragma once
#include <array>
#include <cstdint>
#include <exception>
#include <string>
#include <utility>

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

    // While pending is present the old owner and original defaults are still
    // committed. The snapshot is sufficient even if a helper dies after a write.
    RouteOwner pending;
    std::wstring target;
    std::array<std::wstring, 3> before;

    bool owns(size_t role, const std::wstring &device) const {
      return owner.pid && !original[role].empty() && !device.empty() && (device == endpoint || device == transitioning_from[role]);
    }
    template<class Read, class Write, class Save>
    void rollback(Read read, Write write, Save save) {
      if (!pending.pid) return;
      for (size_t role = 0; role < before.size(); ++role) {
        if (!before[role].empty() && before[role] != target && read(role) == target)
          write(role, before[role]);
      }
      pending = {};
      target.clear();
      before = {};
      save(*this);
    }

    template<class Read, class Write, class Save>
    void take(RouteOwner next_owner, const std::wstring &selected, Read read, Write write, Save save) {
      rollback(read, write, save);
      if (owner == next_owner) return;
      BedRouteState next {};
      next.owner = next_owner;
      next.endpoint = selected;
      for (size_t role = 0; role < before.size(); ++role) {
        before[role] = read(role);
        next.original[role] = owns(role, before[role]) ? original[role] : before[role];
      }
      pending = next_owner;
      target = selected;
      save(*this);
      try {
        for (size_t role = 0; role < before.size(); ++role) {
          const auto current = read(role);
          if (current != before[role]) {
            next.original[role] = current; // A manual selection during handoff wins.
          } else if (current != selected) {
            write(role, selected);
          }
        }
        save(next);
      } catch (...) {
        rollback(read, write, save);
        throw;
      }
      *this = std::move(next);
    }

    template<class Read, class Write>
    void enforce(RouteOwner requesting, Read read, Write write) const {
      if (owner != requesting || pending.pid) return;
      for (size_t role = 0; role < original.size(); ++role)
        if (read(role) != endpoint) write(role, endpoint);
    }

    template<class Read, class Write, class Save, class Failed>
    bool release(RouteOwner ending, Read read, Write write, Save save, Failed failed) {
      rollback(read, write, save);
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
