#pragma once
#include "bed_input.h"
#include "plugin_bridge.h"
#include <algorithm>
#include <deque>
#include <string>

namespace sonic_live {
  // The WASAPI endpoint supplies the clock for the whole connection. Hold two
  // 10-ms blocks so independently scheduled object callbacks can be matched to
  // the desktop interval they replace. Exactly one input feeds each interval.
  class DesktopMatInput {
    struct ObjectBlock {
      uint64_t generation;
      std::unique_ptr<receiver::Slot> packet;
    };
    struct DesktopBlock {
      std::vector<float> pcm;
      int64_t first, last;
    };
    struct Identity {
      uint32_t input, wire, type, content;
    };
    BedInput bed_;
    std::wstring endpoint_;
    PluginBridge bridge_;
    uint64_t domain_ = 0, generation_ = 0, active_generation_ = 0;
    uint64_t last_rejected_domain_ = 0;
    std::map<uint64_t, int64_t> live_domains_;
    const int64_t period_;
    std::deque<ObjectBlock> objects_;
    std::deque<DesktopBlock> desktop_;
    std::vector<Identity> active_, next_;
    uint32_t index_ = 0, next_id_ = 1;
    std::unique_ptr<receiver::Slot> output_ = std::make_unique<receiver::Slot>();

    void discard_object_input() {
      objects_.clear();
      domain_ = 0;
      bridge_ = {};
    }

    void render(const receiver::Slot &input, uint64_t generation, int64_t first, int64_t last) {
      auto &out = *output_;
      out.header = {};
      out.header.index = index_++;
      out.header.frames = receiver::frames;
      out.header.kind = 1;
      out.header.firstQpc = first;
      out.header.lastQpc = last;
      next_.clear();
      for (unsigned i = 0; i < input.header.calls; ++i) {
        const auto &c = input.calls[i];
        if (c.flags == 8) continue;
        auto prior = std::find_if(active_.begin(), active_.end(), [&](const Identity &id) {
          return generation == active_generation_ && id.input == c.id && id.type == c.type;
        });
        const auto wire_id = prior == active_.end() ? next_id_++ : prior->wire;
        next_.push_back({c.id, wire_id, c.type, c.contentType});
      }
      // Release old channels before creating a new channel of the same type.
      for (const auto &id : active_) {
        if (std::none_of(next_.begin(), next_.end(), [&](const Identity &n) { return n.wire == id.wire; })) {
          auto &c = out.calls[out.header.calls++];
          c = {};
          c.id = id.wire; c.type = id.type; c.contentType = id.content; c.frames = receiver::frames; c.flags = 8;
        }
      }
      size_t n = 0;
      for (unsigned i = 0; i < input.header.calls; ++i) {
        if (input.calls[i].flags == 8) continue;
        const auto &id = next_[n++];
        auto &c = out.calls[out.header.calls++];
        c = input.calls[i];
        c.id = id.wire;
        const bool existing = std::any_of(active_.begin(), active_.end(), [&](const Identity &a) { return a.wire == id.wire; });
        c.flags = existing ? receiver::updateFlags(c.type) : receiver::createFlags(c.type);
      }
      active_.swap(next_);
      active_generation_ = generation;
    }

  public:
    DesktopMatInput(uint32_t mask, const std::wstring &endpoint, int64_t hz = receiver::hz()):
        bed_(mask, BedSubmission::subset), endpoint_(endpoint), period_(hz / 100) {
      active_.reserve(20); next_.reserve(20);
    }
    void select_desktop(uint32_t mask, const std::wstring &endpoint) {
      bed_ = BedInput(mask, BedSubmission::subset);
      endpoint_ = endpoint;
      discard_object_input();
      desktop_.clear();
      live_domains_.clear();
      last_rejected_domain_ = 0;
    }
    bool using_objects() const { return active_generation_ != 0; }

    // A feed that supplies endpoint IDs must also scope its end notifications.
    void retire(uint64_t domain, const std::wstring &source_endpoint) {
      if (!source_endpoint.empty() && !_wcsicmp(source_endpoint.c_str(), endpoint_.c_str())) {
        retire_renderer(domain);
      }
    }
    void observe(const q4::Quantum &q, int64_t first, int64_t last, uint32_t rate,
                 const std::wstring &source_endpoint) {
      if (!source_endpoint.empty() && !_wcsicmp(source_endpoint.c_str(), endpoint_.c_str())) {
        observe_renderer(q, first, last, rate);
      }
    }

    // The bundled renderer feed supplies domain IDs only. Use its sole active
    // object stream on the desktop clock without attributing it to a device.
    void retire_renderer(uint64_t domain) {
      live_domains_.erase(domain);
      if (last_rejected_domain_ == domain) last_rejected_domain_ = 0;
      if (domain && domain == domain_) {
        domain_ = 0;
        bridge_ = {};
      }
    }
    void observe_renderer(const q4::Quantum &q, int64_t first, int64_t last, uint32_t rate) {
      const bool dynamic = std::any_of(q.objects.begin(), q.objects.end(), [](const q4::Object &o) { return o.state.audio.type == 1; });
      if (!dynamic) {
        // A Dolby headphone renderer can emit a buffered output callback with
        // no new object samples. It consumes no desktop interval.
        if (!q.objects.empty() || !q.producedBytes) retire_renderer(q.domain);
        return;
      }
      std::erase_if(live_domains_, [&](const auto &entry) { return first - entry.second > 3 * period_; });
      if (domain_ && !live_domains_.contains(domain_)) retire_renderer(domain_);
      live_domains_[q.domain] = first;
      // Two simultaneous object-bearing domains cannot replace a single
      // desktop interval without dropping one of them.
      if (live_domains_.size() != 1 || !q.fullSpanLayoutReady || q.frames != receiver::frames || rate != 48000 ||
          q.objects.size() > sonic_live::objects) {
        discard_object_input();
        return;
      }
      if (!domain_) {
        domain_ = q.domain;
        ++generation_;
      }
      // The bridge checks object identities, positions, channel layout and
      // samples. A rejected object block must leave the desktop clock running.
      try {
        bridge_.push(q, first, last, rate, [&](const receiver::Slot &packet) {
          objects_.push_back({generation_, std::make_unique<receiver::Slot>(packet)});
          return true;
        }, false);
        last_rejected_domain_ = 0;
      } catch (const std::runtime_error &error) {
        if (last_rejected_domain_ != q.domain) {
          fprintf(stderr, "Desktop MAT using PCM after rejecting renderer %llu: %s\n", q.domain, error.what());
        }
        last_rejected_domain_ = q.domain;
        discard_object_input();
        return;
      }
      // Keep the pending objects bounded if the endpoint stops delivering PCM.
      while (objects_.size() > 6) objects_.pop_front();
    }

    // nullptr only during the initial two-block lookahead.
    const receiver::Slot *desktop(std::span<const float> pcm, int64_t first, int64_t last) {
      desktop_.push_back({{pcm.begin(), pcm.end()}, first, last});
      if (desktop_.size() <= 2) return nullptr;
      auto bed = std::move(desktop_.front());
      desktop_.pop_front();
      const auto begin = bed.first, end = bed.last;
      // Steam's headphone renderer can deliver the first submissions in a burst
      // then leave a tick empty. Keep playing desktop through the first two
      // object ticks. The queued game starts at its first sample and the desktop
      // clock keeps its original latency, including for games that never submit.
      const auto takeover_deadline = end - 2 * period_;
      while (!objects_.empty() && objects_.front().generation != active_generation_ &&
             objects_.front().packet->header.firstQpc < begin - 3 * period_) objects_.pop_front();
      if (!objects_.empty() && (objects_.front().generation == active_generation_ ||
                                objects_.front().packet->header.firstQpc <= takeover_deadline)) {
        const auto &o = objects_.front();
        render(*o.packet, o.generation, begin, end);
        objects_.pop_front();
      } else {
        render(*bed_.data(bed.pcm, begin, end), 0, begin, end);
      }
      return output_.get();
    }
    const receiver::Slot &finish() {
      receiver::Slot &out = *output_;
      out.header = {};
      out.header.kind = 2; out.header.frames = receiver::frames; out.header.index = index_;
      for (const auto &a : active_) {
        auto &c = out.calls[out.header.calls++];
        c = {}; c.id = a.wire; c.type = a.type; c.contentType = a.content; c.frames = receiver::frames; c.flags = 8;
      }
      return out;
    }
  };
}
