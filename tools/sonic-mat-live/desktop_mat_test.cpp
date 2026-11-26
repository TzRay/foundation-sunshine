#include "desktop_mat_input.h"
#include <array>
#include <cstdio>
#include <map>

static void check_input(const std::wstring &endpoint) {
    using sonic_live::check;
    sonic_live::DesktopMatInput source(SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT, endpoint, 48000);
    std::array<float, 960> stereo;
    for (size_t n = 0; n < stereo.size(); n += 2) {
      stereo[n] = .125f;
      stereo[n + 1] = -.25f;
    }
    std::map<uint32_t, uint32_t> active;
    unsigned delivered = 0;
    q4::Quantum game;
    game.frames = 480; game.renderer = 42; game.fullSpanLayoutReady = true;
    q4::Object object;
    object.offset = 0; object.resultSeen = true; object.state.volumeKnown = 1;
    object.state.generation = 100; object.state.audio.objectId = 19;
    object.state.audio.type = 1; object.state.audio.volume = .5f; object.state.audio.callGain = 1;
    object.state.positionState = position_state::Updated;
    game.objects.push_back(object);
    for (int n = 0; n < 42; ++n) {
      const int64_t t = 4800 + n * 480;
      // Once the game delays a full output quantum by one tick. Silence inside
      // the second game still carries positions and must stay in object mode.
      const auto observe = [&](int frame) {
        const auto at = int64_t(4800 + frame * 480);
        game.domain = frame < 20 ? 7 : 9;
        game.objects[0].pcm.assign(480, frame < 20 ? .5f : 0.f);
        game.objects[0].state.audio.x = float(frame) / 40;
        // A delayed callback can cross into the next desktop interval; the
        // following pass catches up. Both still carry consecutive samples.
        const int offset = (frame == 11 || frame == 26) ? 500 : (frame % 2 ? 64 : 32);
        source.observe(game, at + offset, at + offset + 40, 48000, endpoint);
        auto drain = game;
        drain.objects.clear(); drain.producedBytes = 3840;
        source.observe(drain, at + offset + 60, at + offset + 90, 48000, endpoint);
      };
      // Real Steam playback briefly starved after startup with no reserve.
      // Deliver three quanta together, just after the original two-tick lookahead.
      if (n == 12) for (int delayed = 9; delayed < 12; ++delayed) observe(delayed);
      if ((n >= 5 && n <= 14 && (n < 9 || n >= 12)) || (n >= 24 && n <= 29)) observe(n);
      if (n == 15) source.retire(7, endpoint);
      // Second game ceases producing data without a DomainEnd notification.
      const auto *packet = source.desktop(stereo, t, t + 479);
      if (n < 2) { check(!packet, "lookahead"); continue; }
      const int f = n - 2;
      const int object_frame = f - 2;
      const bool want_objects = (object_frame >= 5 && object_frame <= 14) || (object_frame >= 24 && object_frame <= 29);
      check(packet && packet->header.kind == 1 && packet->header.index == delivered++ &&
            packet->header.firstQpc == t - 960 && source.using_objects() == want_objects, "source clock and selection");
      unsigned data = 0;
      for (unsigned i = 0; i < packet->header.calls; ++i) {
        const auto &c = packet->calls[i];
        if (c.flags == 8) { check(active.erase(c.id) == 1, "unknown retired object"); continue; }
        ++data;
        if (c.flags == receiver::createFlags(c.type)) {
          check(active.emplace(c.id, c.type).second, "duplicate create");
        } else check(active.at(c.id) == c.type && c.flags == receiver::updateFlags(c.type), "update without create");
        if (want_objects) {
          check(c.type == 1 && c.xyz[0] == float(object_frame) / 40, "spatial metadata");
        } else check(c.type == 2 || c.type == 4, "stereo channels");
        const float expected = want_objects ? (f < 20 ? .25f : 0.f) : (c.type == 2 ? .125f : -.25f);
        check(std::all_of(std::begin(c.pcm), std::end(c.pcm), [&](float v) {return v == expected;}), "PCM contamination");
      }
      check(data == (want_objects ? 1 : 2) && active.size() == data, "two sources mixed or missing");
    }
    const auto &eof = source.finish();
    check(eof.header.kind == 2 && eof.header.index == delivered, "single terminal frame");
    for (unsigned i = 0; i < eof.header.calls; ++i) check(eof.calls[i].flags == 8 && active.erase(eof.calls[i].id), "end");
    check(active.empty(), "leaked objects");
    sonic_live::DesktopMatInput ambiguous(SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT, endpoint, 48000);
    for (int n = 0; n < 10; ++n) {
      const int64_t t = 4800 + n * 480;
      for (uint64_t renderer : {7, 8}) {
        game.domain = renderer;
        game.renderer = renderer;
        ambiguous.observe(game, t + 80, t + 100, 48000, endpoint);
      }
      const auto *packet = ambiguous.desktop(stereo, t, t + 479);
      if (packet) check(!ambiguous.using_objects() && packet->header.calls == 2, "ambiguous renderer replaced the desktop");
    }
    // The production object feed carries renderer IDs and no endpoint tags.
    // A second game overlaps the first, then continues alone after DomainEnd.
    sonic_live::DesktopMatInput renderer_feed(SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT, endpoint, 48000);
    unsigned renderer_periods = 0;
    for (int n = 0; n < 68; ++n) {
      const int64_t t = 4800 + n * 480;
      auto submit = [&](uint64_t domain, float sample, uint32_t rate) {
        game.domain = game.renderer = domain;
        game.objects.front().pcm.assign(480, sample);
        renderer_feed.observe_renderer(game, t + 40, t + 60, rate);
      };
      if (n == 22) renderer_feed.retire_renderer(7);
      if (n >= 4 && n < 22) submit(7, .5f, 48000);
      if (n >= 14 && n < 34) submit(8, -.75f, n < 18 ? 44100 : 48000);
      // The second renderer stops sending without a DomainEnd record.
      if (n >= 44 && n < 58) {
        game.objects.front().state.volumeKnown = n >= 48;
        submit(8, -.75f, 48000);
      }
      const auto *packet = renderer_feed.desktop(stereo, t, t + 479);
      if (!packet) { check(n < 2, "missing desktop interval"); continue; }
      check(packet->header.index == renderer_periods++ && packet->header.firstQpc == t - 960, "renderer handoff reset clock");
      if ((n >= 8 && n < 14) || (n >= 26 && n < 34) || (n >= 52 && n < 58)) {
        const auto &call = packet->calls[packet->header.calls - 1];
        check(renderer_feed.using_objects() && call.type == 1 && call.pcm[0] == (n < 14 ? .25f : -.375f),
              "sole untagged renderer was not delivered");
      }
      if (n < 4 || (n >= 14 && n < 22) || (n >= 39 && n < 48) || n >= 63) {
        const auto &call = packet->calls[packet->header.calls - 1];
        check(!renderer_feed.using_objects() && call.type == 4 && call.pcm[0] == stereo[1],
              "missing desktop PCM while objects were absent or ambiguous");
      }
    }
    check(renderer_feed.finish().header.index == renderer_periods, "renderer switch ended the MAT track");

    for (const auto *unrelated : {L"HDMI", L""}) {
      sonic_live::DesktopMatInput isolated(SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT, endpoint, 48000);
      for (int n = 0; n < 16; ++n) {
        const int64_t t = 4800 + n * 480;
        isolated.observe(game, t + 80, t + 100, 48000, unrelated);
        if (const auto *p = isolated.desktop(stereo, t, t + 479)) {
          check(!isolated.using_objects() && p->header.calls == 2 && p->calls[0].pcm[0] == stereo[0],
                "foreign or unidentified object replaced the selected endpoint");
        }
      }
      // A renderer on each card may use the same local stream identifier.
      unsigned matched = 0;
      for (int n = 0; n < 22; ++n) {
        const int64_t t = 16000 + n * 480;
        if (n < 16) {
          game.objects.front().pcm.assign(480, .5f);
          isolated.observe(game, t, t + 40, 48000, endpoint);
          game.objects.front().pcm.assign(480, -.75f);
          isolated.observe(game, t + 50, t + 90, 48000, unrelated);
          isolated.retire(game.domain, unrelated);
        }
        const auto *packet = isolated.desktop(stereo, t, t + 479);
        if (packet && isolated.using_objects()) {
          const auto &call = packet->calls[packet->header.calls - 1];
          check(call.type == 1 && call.pcm[0] == .25f, "Foreign samples reached selected stream");
          ++matched;
        }
      }
      check(matched == 16 && !isolated.using_objects(), "Foreign stream cancelled valid same-card objects");
    }
}

int main() {
  try {
    check_input(L"Steam");
    check_input(L"Headphones");
    puts("PASS desktop, sole untagged renderer, conflict and return to PCM on one clock; tagged foreign input excluded");
    return 0;
  } catch (const std::exception &e) { fprintf(stderr, "%s\n", e.what()); return 1; }
}
