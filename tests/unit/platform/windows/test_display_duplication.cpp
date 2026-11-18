#ifdef _WIN32
#include <gtest/gtest.h>
#include <src/platform/windows/display.h>

namespace {
  // Drive the production capture loop and duplication owner without acquiring
  // an actual desktop surface. S, A, P and R mark snapshot, acquire, push and release.
  struct recording_duplication: IDXGIOutputDuplication {
    std::string calls;
    HRESULT acquire_result = S_OK;
    HRESULT release_result = S_OK;
    HRESULT STDMETHODCALLTYPE AcquireNextFrame(UINT, DXGI_OUTDUPL_FRAME_INFO *, IDXGIResource **) override {
      calls += 'A';
      return acquire_result;
    }
    HRESULT STDMETHODCALLTYPE ReleaseFrame() override { calls += 'R'; return release_result; }
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void **) override { return E_NOINTERFACE; }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID, UINT, const void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID, const IUnknown *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID, UINT *, void *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetParent(REFIID, void **) override { return E_NOTIMPL; }
    void STDMETHODCALLTYPE GetDesc(DXGI_OUTDUPL_DESC *) override {}
    HRESULT STDMETHODCALLTYPE GetFrameDirtyRects(UINT, RECT *, UINT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFrameMoveRects(UINT, DXGI_OUTDUPL_MOVE_RECT *, UINT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE GetFramePointerShape(UINT, void *, UINT *, DXGI_OUTDUPL_POINTER_SHAPE_INFO *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE MapDesktopSurface(DXGI_MAPPED_RECT *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE UnMapDesktopSurface() override { return E_NOTIMPL; }
  };

  struct recording_display: platf::dxgi::display_ddup_vram_t {
    recording_duplication &recorder;
    bool switch_display = false;
    bool surface_changed = false;
    recording_display(recording_duplication &record, UINT refresh_rate): recorder(record) {
      dup.dup.reset(&record);
      client_frame_rate = 60;
      client_frame_rate_rational = {60, 1};
      display_refresh_rate_rounded = refresh_rate;
      display_refresh_rate = {refresh_rate, 1};
    }
    bool is_hdr() override { return false; }
    platf::capture_e snapshot(const pull_free_image_cb_t &, std::shared_ptr<platf::img_t> &img,
                              std::chrono::milliseconds timeout, bool) override {
      recorder.calls += 'S';
      if (switch_display) return platf::capture_e::reinit;
      DXGI_OUTDUPL_FRAME_INFO info {};
      IDXGIResource *resource = nullptr;
      const auto status = dup.next_frame(info, timeout, &resource);
      if (status == platf::capture_e::ok) {
        if (surface_changed) return platf::capture_e::reinit;
        img = std::make_shared<platf::img_t>();
        img->frame_timestamp = std::chrono::steady_clock::now();
      }
      return status;
    }
  };
}

TEST(WindowsDesktopDuplication, ReleasesBeforeReacquiringAndOnStopOrRebuild) {
  enum class exit_mode { stop, device_lost, display_switch, surface_change };
  struct scenario {
    exit_mode mode;
    const char *calls;
  };
  const scenario cases[] = {
    {exit_mode::stop, "SAPRSAPR"},
    {exit_mode::device_lost, "SAPRSA"},
    {exit_mode::display_switch, "SAPRS"},
    {exit_mode::surface_change, "SAPRSAR"},
  };
  for (const UINT refresh_rate : {60u, 120u}) {
    for (const auto &[mode, calls] : cases) {
      SCOPED_TRACE(::testing::Message() << refresh_rate << " Hz, expected " << calls);
      recording_duplication recorder;
      recording_display display(recorder, refresh_rate);
      IDXGIFactory1 *factory = nullptr;
      ASSERT_HRESULT_SUCCEEDED(CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void **>(&factory)));
      display.factory.reset(factory);
      unsigned frames = 0;
      bool cursor = false;
      const auto status = display.capture([&](auto &&, bool captured) {
        EXPECT_TRUE(captured);
        EXPECT_TRUE(display.dup.has_frame);
        recorder.calls += 'P';
        if (mode == exit_mode::device_lost) recorder.acquire_result = DXGI_ERROR_DEVICE_REMOVED;
        display.switch_display = mode == exit_mode::display_switch;
        display.surface_changed = mode == exit_mode::surface_change;
        return ++frames < 2;
      }, {}, &cursor);
      EXPECT_FALSE(display.dup.has_frame);
      EXPECT_EQ(status, mode == exit_mode::stop ? platf::capture_e::ok : platf::capture_e::reinit);
      EXPECT_EQ(recorder.calls, calls);
    }
  }
}

TEST(WindowsDesktopDuplication, DistinguishesTimeoutFromAcquireAndReleaseAccessLoss) {
  recording_duplication recorder;
  platf::dxgi::duplication_t dup;
  dup.dup.reset(&recorder);
  DXGI_OUTDUPL_FRAME_INFO info {};
  IDXGIResource *resource = nullptr;
  auto acquire = [&]() { return dup.next_frame(info, std::chrono::milliseconds(0), &resource); };
  recorder.acquire_result = DXGI_ERROR_WAIT_TIMEOUT;
  EXPECT_EQ(acquire(), platf::capture_e::timeout);
  recorder.acquire_result = DXGI_ERROR_ACCESS_LOST;
  EXPECT_EQ(acquire(), platf::capture_e::reinit);
  recorder.acquire_result = DXGI_ERROR_ACCESS_DENIED;
  EXPECT_EQ(acquire(), platf::capture_e::reinit);
  recorder.acquire_result = S_OK;
  ASSERT_EQ(acquire(), platf::capture_e::ok);
  recorder.release_result = DXGI_ERROR_ACCESS_LOST;
  EXPECT_EQ(dup.release_frame(), platf::capture_e::reinit);
  EXPECT_FALSE(dup.has_frame);
  EXPECT_EQ(recorder.calls, "AAAAR");
}
#endif
