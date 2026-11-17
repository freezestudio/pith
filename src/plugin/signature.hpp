#pragma once

// 插件签名：Ed25519 验签、信任库与信任策略。
//
// 签名覆盖「清单去掉 signature 字段后的规范化 JSON」。native 插件（dlopen，
// 进程内执行）默认必须通过签名校验；进程外插件允许未签名但会给出警告。
// 清单若声明了 sha256，加载时仍会校验库文件哈希，因此签名间接绑定二进制内容。

#include "base/error.hpp"
#include "plugin/manifest.hpp"

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pi::plugin {

enum class SignatureState {
  Unsigned,
  Valid,
  Invalid,
  UnknownKey,
  Malformed,
};

struct SignatureCheck {
  SignatureState state = SignatureState::Unsigned;
  std::string key_id;
  std::string message;
};

[[nodiscard]] std::string_view to_string(SignatureState state) noexcept;

// 规范化待签名载荷（清单去掉 signature，键按字典序排序后 dump）。
[[nodiscard]] std::string canonical_payload(const Json& manifest_json);

// 信任库：keyId -> base64 Ed25519 公钥。
class TrustStore {
public:
  // 读取 <agent>/plugin-keys.json 与 <project>/plugin-keys.json（后者覆盖前者）。
  [[nodiscard]] static TrustStore load(const std::filesystem::path& agent_dir,
                                       const std::filesystem::path& project_dir,
                                       bool load_project, std::vector<std::string>& warnings);

  [[nodiscard]] std::optional<std::string> find(std::string_view key_id) const;

  // 写入 <agent>/plugin-keys.json（存在则合并）。
  [[nodiscard]] static Result<void> add(const std::filesystem::path& agent_dir,
                                        std::string_view key_id,
                                        std::string_view public_key_base64);

  [[nodiscard]] const std::map<std::string, std::string>& keys() const noexcept { return keys_; }

private:
  std::map<std::string, std::string> keys_;
};

// 校验清单签名（不检查策略）。native 插件缺少 sha256 视为 Malformed。
[[nodiscard]] SignatureCheck check_signature(const PluginManifest& manifest,
                                             const TrustStore& store);

// 应用信任策略：返回错误表示拒绝加载。
[[nodiscard]] Result<void> enforce_signature(const PluginManifest& manifest,
                                             const SignatureCheck& check, bool allow_unsigned);

// 用 32 字节种子对清单文件签名并写回（保留其他字段）。
[[nodiscard]] Result<SignatureCheck> sign_manifest_file(const std::filesystem::path& path,
                                                        std::string_view seed, std::string_view key_id);

// 读取密钥文件：{"keyId":..., "publicKey":..., "privateKey": base64 seed}
struct PluginKeyFile {
  std::string key_id;
  std::string public_key;
  std::string seed;
};

[[nodiscard]] Result<PluginKeyFile> read_key_file(const std::filesystem::path& path);

// 生成随机密钥；若 path 非空则写入（权限 0600）。
[[nodiscard]] Result<PluginKeyFile> generate_key_file(const std::filesystem::path& path,
                                                      std::string_view key_id = {});

} // namespace pi::plugin
