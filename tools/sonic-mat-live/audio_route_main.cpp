#include "bed_route.h"

int wmain(int argc, wchar_t **argv) {
  try {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--restore")
      return sonic_live::BedRoute::restore_abandoned() ? 0 : 1;
    if (argc == 4 && std::wstring_view(argv[1]) == L"--desktop-audio-route")
      return sonic_live::desktop_audio_route(argv[2], argv[3]);
    return 2;
  } catch (const std::exception &e) {
    fprintf(stderr, "Desktop audio route: %s\n", e.what());
    return 1;
  }
}
