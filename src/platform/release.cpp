#include "platform/release.hpp"

namespace pi::platform {

std::string release_platform_tag() {
  const char* os = "linux";
  const char* arch = "x86_64";
#if defined(_WIN32)
  os = "windows";
#if defined(_M_ARM64)
  arch = "arm64";
#endif
#elif defined(__APPLE__)
  os = "darwin";
#if defined(__aarch64__) || defined(__arm64__)
  arch = "arm64";
#endif
#else
#if defined(__aarch64__)
  arch = "arm64";
#endif
#endif
  return std::string{os} + "-" + arch;
}

} // namespace pi::platform
