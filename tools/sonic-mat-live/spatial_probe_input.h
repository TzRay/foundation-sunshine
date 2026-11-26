#pragma once
#include "bed_source.h"
#include "desktop_mat_input.h"
#include <array>
#include <deque>

// Test only. The rendering application knows its own IMMDevice and samples.
// Compare the normal source selector with exactly what this application sent.
class SpatialProbeInput {
  sonic_live::BedSource loopback_;
  sonic_live::DesktopMatInput input_;
  std::wstring render_endpoint_;
  q4::Quantum quantum_;
  sonic_live::BedBlock pcm_;
  struct Expected { std::array<float, 3> position; std::array<float, receiver::frames> samples; };
  std::deque<Expected> submitted_;
  const bool renderer_only_;
  bool same_endpoint_;
  unsigned periods_ = 0, objects_ = 0, submitted_periods_ = 0;

  void inspect() {
    const auto *packet = input_.desktop(pcm_.pcm, pcm_.firstQpc, pcm_.lastQpc);
    if (!packet) return;
    sonic_live::check(packet->header.index == periods_++, "Discontinuous selected audio clock");
    if (!input_.using_objects()) return;
    ++objects_;
    unsigned active = 0;
    for (unsigned i = 0; i < packet->header.calls; ++i) {
      const auto &call = packet->calls[i];
      if (call.flags == 8) continue;
      const auto known = std::find_if(submitted_.begin(), submitted_.end(), [&](const Expected &e) {
        return std::equal(e.position.begin(), e.position.end(), call.xyz) &&
               std::equal(e.samples.begin(), e.samples.end(), call.pcm);
      });
      sonic_live::check(call.type == 1 && known != submitted_.end(), "Missing, repeated or incorrect object position/samples");
      submitted_.erase(known);
      ++active;
    }
    sonic_live::check(active == 2, "Missing test object");
  }
  void desktop_periods(unsigned count) {
    const auto until = GetTickCount64() + 1500;
    const auto target = periods_ + count;
    while (periods_ < target && GetTickCount64() < until)
      if (loopback_.next(pcm_, 20)) inspect();
    sonic_live::check(periods_ == target && !input_.using_objects(), "Missing ordinary audio from selected endpoint");
  }
public:
  SpatialProbeInput(IMMDevice *render, const std::wstring &selected, bool renderer_only):
      loopback_(selected), input_(loopback_.mask(), loopback_.endpoint()), renderer_only_(renderer_only) {
    LPWSTR id = nullptr;
    if (FAILED(render->GetId(&id))) throw std::runtime_error("Could not identify the spatial render endpoint");
    render_endpoint_ = id;
    CoTaskMemFree(id);
    same_endpoint_ = !_wcsicmp(render_endpoint_.c_str(), loopback_.endpoint().c_str());
    quantum_.renderer = quantum_.domain = GetCurrentProcessId();
    quantum_.frames = receiver::frames;
    quantum_.fullSpanLayoutReady = true;
    desktop_periods(8);
  }
  void object(unsigned lane, const float *samples, unsigned frames, std::array<float, 3> position, float volume) {
    sonic_live::check(frames == receiver::frames, "Unexpected spatial render period");
    auto &observation = quantum_.objects.emplace_back();
    observation.offset = 0;
    observation.resultSeen = true;
    observation.state.generation = 1;
    observation.state.volumeKnown = 1;
    observation.state.positionState = position_state::Updated;
    auto &audio = observation.state.audio;
    audio.type = 1;
    audio.objectId = lane + 1;
    audio.x = position[0]; audio.y = position[1]; audio.z = position[2];
    audio.volume = volume;
    audio.callGain = 1;
    observation.pcm.assign(samples, samples + frames);
    if (renderer_only_ || same_endpoint_) {
      // The selector holds at most six object blocks and two desktop blocks.
      sonic_live::check(submitted_.size() < 32, "Selected endpoint stopped consuming spatial objects");
      auto &expected = submitted_.emplace_back();
      expected.position = position;
      std::transform(samples, samples + frames, expected.samples.begin(), [volume](float v) { return v * volume; });
    }
  }
  void end_period(int64_t first, uint32_t rate) {
    // Called only after Windows has accepted all of these objects.
    if (renderer_only_) input_.observe_renderer(quantum_, first, receiver::qpc(), rate);
    else input_.observe(quantum_, first, receiver::qpc(), rate, render_endpoint_);
    ++submitted_periods_;
    quantum_.objects.clear();
    while (loopback_.next(pcm_, 0)) inspect();
  }
  void finish() {
    if (renderer_only_) input_.retire_renderer(quantum_.domain);
    else input_.retire(quantum_.domain, render_endpoint_);
    desktop_periods(16);
    sonic_live::check(submitted_periods_ && objects_ == ((renderer_only_ || same_endpoint_) ? submitted_periods_ : 0) && submitted_.empty(),
                      "Incorrect object endpoint selection or missing periods");
    printf("VERIFIED_OBJECT_INPUT matching=%d periods=%u objectPeriods=%u returnedToPcm=1 endpointTag=%s\n",
           same_endpoint_, periods_, objects_, renderer_only_ ? "absent" : "present");
  }
};
