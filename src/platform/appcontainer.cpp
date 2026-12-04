#include "platform/appcontainer.hpp"

#include "base/fs.hpp"
#include "platform/fsutil.hpp"
#include "platform/win32_utf8.hpp"

#if defined(_WIN32)

#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <userenv.h>

#include <mutex>
#include <string>
#include <vector>

#endif

namespace pi::platform {

#if defined(_WIN32)

namespace {

constexpr wchar_t kInternetClientSid[] = L"S-1-15-3-1";

// profile 名带当前用户 SID 的哈希，避免同机不同用户共享同一个 AppContainer
// SID 而获得彼此工作区的 ACL 授权。
const std::wstring& profile_name() {
  static const std::wstring name = [] {
    HANDLE token = nullptr;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) == 0) {
      return std::wstring{L"PithWorkspaceSandbox"};
    }
    DWORD size = 0;
    ::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<unsigned char> buffer(size);
    std::wstring hash_text{L"PithWorkspaceSandbox"};
    if (::GetTokenInformation(token, TokenUser, buffer.data(), size, &size) != 0) {
      const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
      LPWSTR sid_text = nullptr;
      if (::ConvertSidToStringSidW(user->User.Sid, &sid_text) != 0 && sid_text != nullptr) {
        std::uint64_t hash = 1469598103934665603ULL;
        for (const wchar_t* ch = sid_text; *ch != L'\0'; ++ch) {
          hash ^= static_cast<std::uint64_t>(*ch);
          hash *= 1099511628211ULL;
        }
        wchar_t suffix[24] = {};
        std::swprintf(suffix, std::size(suffix), L".%016llx",
                      static_cast<unsigned long long>(hash));
        hash_text += suffix;
        ::LocalFree(sid_text);
      }
    }
    ::CloseHandle(token);
    return hash_text;
  }();
  return name;
}

bool profile_exists_or_creatable() {
  static std::once_flag once;
  static bool available = false;
  std::call_once(once, [] {
    PSID sid = nullptr;
    const std::wstring& name = profile_name();
    // Derive 不创建 profile，供 status/doctor 做无副作用的能力探测。
    const HRESULT derived = ::DeriveAppContainerSidFromAppContainerName(name.c_str(), &sid);
    if (SUCCEEDED(derived) && sid != nullptr) {
      ::FreeSid(sid);
      available = true;
      return;
    }
    available = false;
  });
  return available;
}

Result<void> grant_path_access(const std::filesystem::path& target, PSID sid, DWORD rights) {
  std::error_code ec;
  const bool is_directory = std::filesystem::is_directory(target, ec);
  if (is_directory) {
    std::filesystem::create_directories(target, ec);
    if (ec) {
      return fail("无法创建沙箱目录: " + ec.message());
    }
  } else if (!std::filesystem::exists(target, ec)) {
    return fail("沙箱授权路径不存在: " + detail::from_wide(target.wstring()));
  }

  PACL old_acl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  const DWORD read = ::GetNamedSecurityInfoW(
      target.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old_acl,
      nullptr, &descriptor);
  if (read != ERROR_SUCCESS) {
    return fail("读取 ACL 失败: " + std::to_string(read));
  }

  EXPLICIT_ACCESSW access{};
  access.grfAccessPermissions = rights;
  access.grfAccessMode = GRANT_ACCESS;
  access.grfInheritance =
      is_directory ? static_cast<DWORD>(SUB_CONTAINERS_AND_OBJECTS_INHERIT) : NO_INHERITANCE;
  access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  access.Trustee.TrusteeType = TRUSTEE_IS_USER;
  access.Trustee.ptstrName = static_cast<LPWSTR>(sid);

  PACL new_acl = nullptr;
  const DWORD merged = ::SetEntriesInAclW(1, &access, old_acl, &new_acl);
  if (merged != ERROR_SUCCESS) {
    ::LocalFree(descriptor);
    return fail("合并 ACL 失败: " + std::to_string(merged));
  }
  const DWORD written = ::SetNamedSecurityInfoW(
      const_cast<LPWSTR>(target.c_str()), SE_FILE_OBJECT,
      DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr, new_acl,
      nullptr);
  ::LocalFree(new_acl);
  ::LocalFree(descriptor);
  if (written != ERROR_SUCCESS) {
    return fail("设置 ACL 失败: " + std::to_string(written));
  }
  return {};
}

} // namespace

bool appcontainer_available() { return profile_exists_or_creatable(); }

struct AppContainer::Impl {
  PSID sid = nullptr;
  std::vector<SID_AND_ATTRIBUTES> capabilities;
  std::vector<PSID> capability_sids;

  ~Impl() {
    for (PSID capability : capability_sids) {
      ::LocalFree(capability);
    }
    if (sid != nullptr) {
      ::FreeSid(sid);
    }
  }
};

AppContainer::AppContainer() : impl_(std::make_unique<Impl>()) {}
AppContainer::~AppContainer() = default;
AppContainer::AppContainer(AppContainer&& other) noexcept = default;
AppContainer& AppContainer::operator=(AppContainer&& other) noexcept = default;

Result<std::unique_ptr<AppContainer>>
AppContainer::create(const std::filesystem::path& workspace,
                     const std::vector<std::filesystem::path>& read_paths) {
  if (!profile_exists_or_creatable()) {
    return fail("当前环境无法创建 AppContainer profile");
  }
  auto container = std::unique_ptr<AppContainer>(new AppContainer());
  const HRESULT hr =
      ::CreateAppContainerProfile(profile_name().c_str(), profile_name().c_str(),
                                L"pith workspace sandbox", nullptr, 0,
                                  &container->impl_->sid);
  if (FAILED(hr)) {
    if (hr != HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
      return fail("创建 AppContainer profile 失败: " + std::to_string(static_cast<unsigned long>(hr)));
    }
    const HRESULT derived =
        ::DeriveAppContainerSidFromAppContainerName(profile_name().c_str(),
                                                    &container->impl_->sid);
    if (FAILED(derived) || container->impl_->sid == nullptr) {
      return fail("解析 AppContainer SID 失败");
    }
  }
  if (auto granted =
          grant_path_access(workspace, container->impl_->sid, FILE_ALL_ACCESS);
      !granted) {
    return fail(granted.error().message);
  }
  for (const auto& read_path : read_paths) {
    if (read_path.empty()) {
      continue;
    }
    std::error_code exists_ec;
    if (!std::filesystem::exists(read_path, exists_ec)) {
      continue;
    }
    // 给家目录/其祖先递归加可继承 ACE 会触发整棵树的 ACL 传播，可能卡住
    // 数分钟；明确拒绝，用户应指向具体工具目录。
    const std::filesystem::path home = home_dir();
    if (!home.empty()) {
      const auto home_abs = std::filesystem::weakly_canonical(home, exists_ec);
      const auto read_abs = std::filesystem::weakly_canonical(read_path, exists_ec);
      if (!exists_ec && path_is_within(read_abs, home_abs)) {
        return fail("PITH_SANDBOX_READ_PATHS 不要指向家目录或其祖先目录: " +
                    pi::fs::to_utf8(read_abs));
      }
    }
    if (auto granted = grant_path_access(read_path, container->impl_->sid,
                                         FILE_GENERIC_READ | FILE_GENERIC_EXECUTE);
        !granted) {
      return fail(granted.error().message);
    }
  }

  PSID internet = nullptr;
  if (::ConvertStringSidToSidW(kInternetClientSid, &internet) != 0 && internet != nullptr) {
    container->impl_->capability_sids.push_back(internet);
    container->impl_->capabilities.push_back(SID_AND_ATTRIBUTES{internet, SE_GROUP_ENABLED});
  }
  return container;
}

bool AppContainer::remove_profile() {
  const HRESULT hr = ::DeleteAppContainerProfile(profile_name().c_str());
  return SUCCEEDED(hr) || hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND) ||
         hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
}

bool AppContainer::revoke_workspace_access(const std::filesystem::path& workspace) {
  PSID sid = nullptr;
  if (FAILED(::DeriveAppContainerSidFromAppContainerName(profile_name().c_str(), &sid)) ||
      sid == nullptr) {
    return false;
  }
  PACL old_acl = nullptr;
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  bool ok = false;
  if (::GetNamedSecurityInfoW(workspace.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, &old_acl, nullptr, &descriptor) == ERROR_SUCCESS) {
    EXPLICIT_ACCESSW access{};
    access.grfAccessPermissions = FILE_ALL_ACCESS;
    access.grfAccessMode = REVOKE_ACCESS;
    access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
    access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    access.Trustee.TrusteeType = TRUSTEE_IS_USER;
    access.Trustee.ptstrName = static_cast<LPWSTR>(sid);
    PACL new_acl = nullptr;
    if (::SetEntriesInAclW(1, &access, old_acl, &new_acl) == ERROR_SUCCESS) {
      ok = ::SetNamedSecurityInfoW(
               const_cast<LPWSTR>(workspace.c_str()), SE_FILE_OBJECT,
               DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION, nullptr, nullptr,
               new_acl, nullptr) == ERROR_SUCCESS;
      ::LocalFree(new_acl);
    }
    ::LocalFree(descriptor);
  }
  ::FreeSid(sid);
  return ok;
}

void* AppContainer::sid() const noexcept { return impl_->sid; }

void* AppContainer::capabilities() const noexcept {
  return impl_->capabilities.empty() ? nullptr : impl_->capabilities.data();
}

unsigned AppContainer::capability_count() const noexcept {
  return static_cast<unsigned>(impl_->capabilities.size());
}

#else

bool appcontainer_available() { return false; }

struct AppContainer::Impl {};

AppContainer::AppContainer() : impl_(std::make_unique<Impl>()) {}
AppContainer::~AppContainer() = default;
AppContainer::AppContainer(AppContainer&& other) noexcept = default;
AppContainer& AppContainer::operator=(AppContainer&& other) noexcept = default;

Result<std::unique_ptr<AppContainer>>
AppContainer::create(const std::filesystem::path& /*workspace*/,
                     const std::vector<std::filesystem::path>& /*read_paths*/) {
  return fail("AppContainer 仅 Windows 可用");
}

bool AppContainer::remove_profile() { return false; }

bool AppContainer::revoke_workspace_access(const std::filesystem::path& /*workspace*/) {
  return false;
}

void* AppContainer::sid() const noexcept { return nullptr; }
void* AppContainer::capabilities() const noexcept { return nullptr; }
unsigned AppContainer::capability_count() const noexcept { return 0; }

#endif

} // namespace pi::platform
