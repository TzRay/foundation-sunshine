#include "bed_route.h"

int wmain(int argc, wchar_t **argv) {
  try {
    if (argc == 2 && std::wstring_view(argv[1]) == L"--restore")
      return sonic_live::BedRoute::restore_abandoned();
    if (argc == 5 && std::wstring_view(argv[1]) == L"--restore-ended")
      return sonic_live::BedRoute::restore_abandoned({static_cast<uint32_t>(std::stoul(argv[2])),
        std::stoull(argv[3]), std::stoull(argv[4])});
    if (argc == 5 && std::wstring_view(argv[1]) == L"--desktop-audio-route" && std::wstring_view(argv[4]) == L"--keep-default")
      return sonic_live::desktop_audio_route(argv[2], argv[3], true);
    if (argc == 4 && std::wstring_view(argv[1]) == L"--desktop-audio-route")
      return sonic_live::desktop_audio_route(argv[2], argv[3]);
    return 2;
  } catch (const std::exception &e) {
    fprintf(stderr, "Desktop audio route: %s\n", e.what());
    return 1;
  }
}
