#include "platform/dpapi.hpp"

#if defined(_WIN32)
#include <windows.h>
#include <dpapi.h>

#include <string>
#endif

namespace pi::platform {

#if defined(_WIN32)

bool dpapi_available() { return true; }

namespace {

constexpr wchar_t kEntropy[] = L"pith-auth-v1";

Result<std::string> protect_or_unprotect(std::string_view input, bool protect) {
  DATA_BLOB in{};
  in.cbData = static_cast<DWORD>(input.size());
  in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(input.data()));
  DATA_BLOB entropy{};
  entropy.cbData = static_cast<DWORD>((sizeof(kEntropy) / sizeof(wchar_t) - 1) * sizeof(wchar_t));
  entropy.pbData = reinterpret_cast<BYTE*>(const_cast<wchar_t*>(kEntropy));
  DATA_BLOB out{};
  const BOOL ok = protect
                      ? ::CryptProtectData(&in, L"pith auth", &entropy, nullptr, nullptr,
                                           CRYPTPROTECT_UI_FORBIDDEN, &out)
                      : ::CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr,
                                             CRYPTPROTECT_UI_FORBIDDEN, &out);
  if (ok == 0) {
    return fail(protect ? "DPAPI 加密失败" : "DPAPI 解密失败");
  }
  std::string result{reinterpret_cast<const char*>(out.pbData), out.cbData};
  ::LocalFree(out.pbData);
  return result;
}

} // namespace

Result<std::string> dpapi_protect(std::string_view plaintext) {
  return protect_or_unprotect(plaintext, true);
}

Result<std::string> dpapi_unprotect(std::string_view ciphertext) {
  return protect_or_unprotect(ciphertext, false);
}

#else

bool dpapi_available() { return false; }

Result<std::string> dpapi_protect(std::string_view /*plaintext*/) {
  return fail("DPAPI 仅 Windows 可用");
}

Result<std::string> dpapi_unprotect(std::string_view /*ciphertext*/) {
  return fail("DPAPI 仅 Windows 可用");
}

#endif

} // namespace pi::platform
