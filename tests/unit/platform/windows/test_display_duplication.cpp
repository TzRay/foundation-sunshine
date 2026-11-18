#ifdef _WIN32
#include <gtest/gtest.h>
#include <src/platform/windows/display.h>

namespace {
  // Drive the production capture loop and duplication owner without acquiring
  // an actual desktop surface. S marks entry to the next capture attempt.
  struct recording_duplication: IDXGIOutputDuplication {
    std::string calls;
    bool lose_next = false;
    HRESULT STDMETHODCALLTYPE AcquireNextFrame(UINT, DXGI_OUTDUPL_FRAME_INFO *, IDXGIResource **) override {
      calls += 'A';
      return lose_next ? DXGI_ERROR_DEVICE_REMOVED : S_OK;
    }
    HRESULT STDMETHODCALLTYPE ReleaseFrame() override { calls += 'R'; return S_OK; }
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
    explicit recording_display(recording_duplication &record): recorder(record) {
      dup.dup.reset(&record);
      client_frame_rate = 60;
      client_frame_rate_rational = {60, 1};
      display_refresh_rate_rounded = 120;
      display_refresh_rate = {120, 1};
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
        img = std::make_shared<platf::img_t>();
        img->frame_timestamp = std::chrono::steady_clock::now();
      }
      return status;
    }
  };
}

TEST(WindowsDesktopDuplication, ReleasesBeforeReacquiringAndOnStopOrRebuild) {
  for (int exit_mode = 0; exit_mode < 3; ++exit_mode) {
    recording_duplication recorder;
    recording_display display(recorder);
    IDXGIFactory1 *factory = nullptr;
    ASSERT_HRESULT_SUCCEEDED(CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void **>(&factory)));
    display.factory.reset(factory);
    unsigned frames = 0;
    bool cursor = false;
    const auto status = display.capture([&](auto &&, bool captured) {
      EXPECT_TRUE(captured);
      EXPECT_TRUE(display.dup.has_frame);
      recorder.calls += 'P';
      ++frames;
      recorder.lose_next = exit_mode == 1;
      display.switch_display = exit_mode == 2;
      return frames < 2;
    }, {}, &cursor);
    EXPECT_FALSE(display.dup.has_frame);
    EXPECT_EQ(status, exit_mode ? platf::capture_e::reinit : platf::capture_e::ok);
    const char *expected[] = {"SAPSRAPR", "SAPSRA", "SAPSR"};
    EXPECT_EQ(recorder.calls, expected[exit_mode]);
  }
}
#endif
