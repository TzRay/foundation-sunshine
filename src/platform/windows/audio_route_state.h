#pragma once
#include <array>
#include <cstdint>
#include <exception>
#include <string>
#include <stdexcept>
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
    template<class Read, class Write, class Save, class Failed>
    bool rollback(Read read, Write write, Save save, Failed failed) {
      if (!pending.pid) return true;
      bool okay = true;
      for (size_t role = 0; role < before.size(); ++role) {
        try {
          if (!before[role].empty() && before[role] != target && read(role) == target)
            write(role, before[role]);
          before[role].clear();
        } catch (const std::exception &e) {
          okay = false;
          failed(role, e.what());
        }
      }
      if (okay) {
        pending = {};
        target.clear();
      }
      save(*this);
      return okay;
    }

    template<class Read, class Write, class Save, class Failed>
    void take(RouteOwner next_owner, const std::wstring &selected, Read read, Write write, Save save, Failed failed) {
      if (!rollback(read, write, save, failed)) throw std::runtime_error("Previous audio route handoff still needs rollback");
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
        rollback(read, write, save, failed);
        throw;
      }
      *this = std::move(next);
    }

    template<class Read, class Write, class Failed>
    void enforce(RouteOwner requesting, Read read, Write write, Failed failed) const {
      if (owner != requesting || pending.pid) return;
      for (size_t role = 0; role < original.size(); ++role) {
        try {
          if (read(role) != endpoint) write(role, endpoint);
        } catch (const std::exception &e) {
          failed(role, e.what());
        }
      }
    }

    template<class Read, class Write>
    void enforce(RouteOwner requesting, Read read, Write write) const {
      std::exception_ptr first_failure;
      enforce(requesting, read, write, [&](size_t, const char *) {
        if (!first_failure) first_failure = std::current_exception();
      });
      if (first_failure) std::rethrow_exception(first_failure);
    }

    template<class Read, class Write, class Save, class Failed>
    bool release(RouteOwner ending, Read read, Write write, Save save, Failed failed) {
      bool okay = rollback(read, write, save, failed);
      if (!owner.pid || owner != ending) return okay;
      for (size_t role = 0; role < original.size(); ++role) {
        if (pending.pid && !before[role].empty()) continue; // This role still belongs to the interrupted handoff.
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
