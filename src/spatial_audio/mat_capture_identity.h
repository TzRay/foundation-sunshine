#pragma once
#include <windows.h>
#include <sddl.h>
#include <string>
#include <vector>
#include <system_error>

namespace spatial_audio {
  struct MatCaptureIdentity {
    std::wstring sid;
    DWORD session;
    bool operator==(const MatCaptureIdentity &) const = default;
  };

  inline MatCaptureIdentity mat_capture_identity(HANDLE process) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token))
      throw std::system_error(GetLastError(), std::system_category(), "Read MAT process token");
    struct Close { HANDLE token; ~Close() { CloseHandle(token); } } close {token};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<BYTE> user(size);
    MatCaptureIdentity id {};
    if (!GetTokenInformation(token, TokenUser, user.data(), size, &size) ||
        !GetTokenInformation(token, TokenSessionId, &id.session, sizeof(id.session), &size))
      throw std::system_error(GetLastError(), std::system_category(), "Read MAT account and session");
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(user.data())->User.Sid, &text))
      throw std::system_error(GetLastError(), std::system_category(), "Read MAT account SID");
    id.sid = text;
    LocalFree(text);
    return id;
  }

  // Local kernel names isolate sessions. Only the actual host account and
  // SYSTEM can open the mutex and read/write the endpoint selection mapping.
  inline std::wstring mat_endpoint_sddl(const MatCaptureIdentity &host) {
    return L"D:P(A;;GA;;;SY)(A;;GA;;;" + host.sid + L")";
  }
}
