#include "desktop_mat_input.h"
#include <array>
#include <cstdio>
#include <map>

int main() {
  try {
    using sonic_live::check;
    sonic_live::DesktopMatInput source(SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT, 48000);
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
        source.observe(game, at + offset, at + offset + 40, 48000);
        auto drain = game;
        drain.objects.clear(); drain.producedBytes = 3840;
        source.observe(drain, at + offset + 60, at + offset + 90, 48000);
      };
      // Real Steam playback briefly starved after startup with no reserve.
      // Deliver three quanta together, just after the original two-tick lookahead.
      if (n == 12) for (int delayed = 9; delayed < 12; ++delayed) observe(delayed);
      if ((n >= 5 && n <= 14 && (n < 9 || n >= 12)) || (n >= 24 && n <= 29)) observe(n);
      if (n == 15) source.retire(7);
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
    // If two renderers carry objects we cannot attribute either to Steam.
    // The chosen desktop endpoint remains available throughout.
    sonic_live::DesktopMatInput ambiguous(SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT, 48000);
    for (int n = 0; n < 10; ++n) {
      const int64_t t = 4800 + n * 480;
      for (uint64_t renderer : {7, 8}) {
        game.domain = renderer;
        game.renderer = renderer;
        ambiguous.observe(game, t + 80, t + 100, 48000);
      }
      const auto *packet = ambiguous.desktop(stereo, t, t + 479);
      if (packet) check(!ambiguous.using_objects() && packet->header.calls == 2, "ambiguous renderer replaced the desktop");
    }
    puts("PASS desktop -> game -> desktop -> silent moving object -> desktop; one clock, PCM and positions verified");
    return 0;
  } catch (const std::exception &e) { fprintf(stderr, "%s\n", e.what()); return 1; }
}
