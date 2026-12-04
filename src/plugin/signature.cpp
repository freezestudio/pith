#include "plugin/signature.hpp"
#include "base/fs.hpp"

#include "base/base64.hpp"
#include "base/crypto.hpp"
#include "base/ed25519.hpp"
#include "platform/fsutil.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <random>

namespace pi::plugin {

namespace {

using nlohmann::json;
using nlohmann::ordered_json;

// 递归排序对象键，消除清单字段顺序与格式差异。
json sorted_copy(const Json& value) {
  if (value.is_object()) {
    json out = json::object();
    std::vector<std::string> keys;
    keys.reserve(value.size());
    for (auto it = value.begin(); it != value.end(); ++it) {
      keys.push_back(it.key());
    }
    std::sort(keys.begin(), keys.end());
    for (const auto& key : keys) {
      out[key] = sorted_copy(value.at(key));
    }
    return out;
  }
  if (value.is_array()) {
    json out = json::array();
    for (const auto& item : value) {
      out.push_back(sorted_copy(item));
    }
    return out;
  }
  return json(value);
}

std::optional<std::string> decode_base64_fixed(std::string_view text, std::size_t expected,
                                               std::string& error) {
  const auto decoded = base::base64_decode(text);
  if (!decoded) {
    error = "签名 base64 解码失败";
    return std::nullopt;
  }
  if (decoded->size() != expected) {
    error = "签名长度错误：期望 " + std::to_string(expected) + " 字节，实际 " +
            std::to_string(decoded->size());
    return std::nullopt;
  }
  return decoded;
}

std::filesystem::path trust_store_path(const std::filesystem::path& agent_dir) {
  return agent_dir / "plugin-keys.json";
}

void merge_trust_file(std::map<std::string, std::string>& keys,
                      const std::filesystem::path& path, std::vector<std::string>& warnings) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return;
  }
  Json root;
  try {
    root = Json::parse(in);
  } catch (const std::exception& e) {
    warnings.push_back(pi::fs::to_utf8(path) + ": 插件信任库解析失败: " + e.what());
    return;
  }
  const auto entries = root.find("keys");
  if (entries == root.end() || !entries->is_object()) {
    warnings.push_back(pi::fs::to_utf8(path) + ": 插件信任库缺少 keys 对象");
    return;
  }
  for (auto it = entries->begin(); it != entries->end(); ++it) {
    if (it.value().is_string()) {
      keys[it.key()] = it.value().get<std::string>();
    } else if (it.value().is_object()) {
      const std::string public_key = it.value().value("publicKey", "");
      if (!public_key.empty()) {
        keys[it.key()] = public_key;
      }
    }
  }
}

bool write_private_file(const std::filesystem::path& path, std::string_view content,
                        std::string& error) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    error = "无法写入 " + pi::fs::to_utf8(path);
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  out.close();
  (void)platform::restrict_permissions(path, 0600);
  return true;
}

Result<PluginKeyFile> parse_key_json(const Json& root, const std::filesystem::path& path) {
  PluginKeyFile key;
  key.key_id = root.value("keyId", "");
  key.public_key = root.value("publicKey", "");
  key.seed = root.value("privateKey", "");
  if (key.seed.empty()) {
    return fail(pi::fs::to_utf8(path) + ": 缺少 privateKey（base64 种子）");
  }
  const auto seed_bytes = base::base64_decode(key.seed);
  if (!seed_bytes || seed_bytes->size() != 32) {
    return fail(pi::fs::to_utf8(path) + ": privateKey 必须是 32 字节种子（base64）");
  }
  const std::string& seed = *seed_bytes;
  const auto derived = crypto::ed25519_public_key(seed);
  key.public_key = base::base64_encode(
      std::string_view{reinterpret_cast<const char*>(derived.data()), derived.size()});
  if (key.key_id.empty()) {
    key.key_id = "key-" + crypto::sha256_hex(key.public_key).substr(0, 8);
  }
  return key;
}

} // namespace

std::string_view to_string(SignatureState state) noexcept {
  switch (state) {
    case SignatureState::Unsigned:
      return "unsigned";
    case SignatureState::Valid:
      return "valid";
    case SignatureState::Invalid:
      return "invalid";
    case SignatureState::UnknownKey:
      return "unknown-key";
    case SignatureState::Malformed:
      return "malformed";
  }
  return "unknown";
}

std::string canonical_payload(const Json& manifest_json) {
  Json copy = manifest_json;
  copy.erase("signature");
  return "pith-plugin-signature-v1\n" + sorted_copy(copy).dump();
}

TrustStore TrustStore::load(const std::filesystem::path& agent_dir,
                            const std::filesystem::path& project_dir, bool load_project,
                            std::vector<std::string>& warnings) {
  TrustStore store;
  if (!agent_dir.empty()) {
    merge_trust_file(store.keys_, trust_store_path(agent_dir), warnings);
  }
  if (load_project && !project_dir.empty()) {
    merge_trust_file(store.keys_, trust_store_path(project_dir), warnings);
  }
  return store;
}

std::optional<std::string> TrustStore::find(std::string_view key_id) const {
  const auto it = keys_.find(std::string{key_id});
  if (it == keys_.end()) {
    return std::nullopt;
  }
  return it->second;
}

Result<void> TrustStore::add(const std::filesystem::path& agent_dir, std::string_view key_id,
                             std::string_view public_key_base64) {
  if (key_id.empty()) {
    return fail("keyId 不能为空");
  }
  std::string error;
  const auto decoded = decode_base64_fixed(public_key_base64, 32, error);
  if (!decoded) {
    return fail(error);
  }
  const auto path = trust_store_path(agent_dir);
  Json root = Json::object();
  std::ifstream in(path, std::ios::binary);
  if (in) {
    try {
      root = Json::parse(in);
    } catch (const std::exception& e) {
      return fail(pi::fs::to_utf8(path) + ": 信任库解析失败: " + e.what());
    }
    if (!root.is_object()) {
      return fail(pi::fs::to_utf8(path) + ": 信任库根节点必须是对象");
    }
  }
  if (!root.contains("keys") || !root["keys"].is_object()) {
    root["keys"] = Json::object();
  }
  root["keys"][std::string{key_id}] = Json{{"publicKey", std::string{public_key_base64}}};
  if (!write_private_file(path, root.dump(2) + "\n", error)) {
    return fail(error);
  }
  return {};
}

SignatureCheck check_signature(const PluginManifest& manifest, const TrustStore& store) {
  SignatureCheck check;
  check.key_id = manifest.signature.key_id;
  if (manifest.signature.value.empty()) {
    check.state = SignatureState::Unsigned;
    check.message = "插件未签名";
    return check;
  }
  if (manifest.signature.algorithm != "ed25519") {
    check.state = SignatureState::Malformed;
    check.message = "不支持的签名算法: " + manifest.signature.algorithm;
    return check;
  }
  if (manifest.signature.key_id.empty()) {
    check.state = SignatureState::Malformed;
    check.message = "签名缺少 keyId";
    return check;
  }
  if (!manifest.library.empty() && manifest.sha256.empty()) {
    check.state = SignatureState::Malformed;
    check.message = "native 插件签名必须同时提供 library 的 sha256";
    return check;
  }

  const auto stored = store.find(manifest.signature.key_id);
  if (!stored) {
    check.state = SignatureState::UnknownKey;
    check.message = "未知签名密钥: " + manifest.signature.key_id +
                    "（使用 pith plugin trust <key> 添加）";
    return check;
  }

  std::string error;
  const auto public_key_bytes = decode_base64_fixed(*stored, 32, error);
  if (!public_key_bytes) {
    check.state = SignatureState::Malformed;
    check.message = "信任库公钥无效: " + error;
    return check;
  }
  const auto signature_bytes = decode_base64_fixed(manifest.signature.value, 64, error);
  if (!signature_bytes) {
    check.state = SignatureState::Malformed;
    check.message = error;
    return check;
  }

  crypto::Ed25519PublicKey public_key{};
  std::copy(public_key_bytes->begin(), public_key_bytes->end(), public_key.begin());
  crypto::Ed25519Signature signature{};
  std::copy(signature_bytes->begin(), signature_bytes->end(), signature.begin());

  if (!crypto::ed25519_verify(public_key, manifest.canonical_payload, signature)) {
    check.state = SignatureState::Invalid;
    check.message = "插件签名校验失败";
    return check;
  }
  check.state = SignatureState::Valid;
  check.message = "签名有效";
  return check;
}

Result<void> enforce_signature(const PluginManifest& manifest, const SignatureCheck& check,
                               bool allow_unsigned) {
  const bool native = !manifest.library.empty();
  switch (check.state) {
    case SignatureState::Valid:
      return {};
    case SignatureState::Unsigned:
      if (allow_unsigned || !native) {
        // 进程外插件默认允许未签名；native 必须显式放行。
        return {};
      }
      return fail("拒绝加载未签名的 native 插件 " + manifest.name + "（可加 --allow-unsigned-plugin）");
    case SignatureState::UnknownKey:
      if (allow_unsigned) {
        return {};
      }
      return fail("拒绝加载插件 " + manifest.name + ": " + check.message);
    case SignatureState::Invalid:
    case SignatureState::Malformed:
      return fail("拒绝加载插件 " + manifest.name + ": " + check.message);
  }
  return {};
}

Result<SignatureCheck> sign_manifest_file(const std::filesystem::path& path, std::string_view seed,
                                          std::string_view key_id) {
  if (seed.size() != 32) {
    return fail("签名种子必须是 32 字节");
  }
  if (key_id.empty()) {
    return fail("keyId 不能为空");
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return fail("无法读取插件清单: " + pi::fs::to_utf8(path));
  }
  Json root;
  try {
    root = Json::parse(in);
  } catch (const std::exception& e) {
    return fail(pi::fs::to_utf8(path) + ": 清单解析失败: " + e.what());
  }
  if (!root.is_object()) {
    return fail(pi::fs::to_utf8(path) + ": 清单根节点必须是对象");
  }

  const std::string payload = canonical_payload(root);
  const auto signature = crypto::ed25519_sign(payload, seed);
  root["signature"] = Json{{"algorithm", "ed25519"},
                           {"keyId", std::string{key_id}},
                           {"value", base::base64_encode(std::string_view{
                                         reinterpret_cast<const char*>(signature.data()),
                                         signature.size()})}};
  std::string error;
  if (!write_private_file(path, root.dump(2) + "\n", error)) {
    return fail(error);
  }

  // 重新加载以返回规范化后的状态。
  auto manifest = load_manifest(path);
  if (!manifest) {
    return fail(manifest.error().message);
  }
  const auto public_key = crypto::ed25519_public_key(seed);
  const auto signature_bytes = base::base64_decode(manifest->signature.value);
  crypto::Ed25519Signature check_signature_value{};
  if (!signature_bytes || signature_bytes->size() != check_signature_value.size()) {
    return fail("签名写入后无法回读");
  }
  std::copy(signature_bytes->begin(), signature_bytes->end(), check_signature_value.begin());
  if (!crypto::ed25519_verify(public_key, manifest->canonical_payload, check_signature_value)) {
    return fail("签名写入后自检失败");
  }
  return SignatureCheck{SignatureState::Valid, std::string{key_id}, "签名已写入"};
}

Result<PluginKeyFile> read_key_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return fail("无法读取密钥文件: " + pi::fs::to_utf8(path));
  }
  Json root;
  try {
    root = Json::parse(in);
  } catch (const std::exception& e) {
    return fail(pi::fs::to_utf8(path) + ": 密钥解析失败: " + e.what());
  }
  return parse_key_json(root, path);
}

Result<PluginKeyFile> generate_key_file(const std::filesystem::path& path,
                                        std::string_view key_id) {
  std::random_device device;
  std::string seed;
  seed.reserve(32);
  for (int i = 0; i < 32; ++i) {
    seed.push_back(static_cast<char>(device() & 0xFF));
  }
  const auto public_key = crypto::ed25519_public_key(seed);
  PluginKeyFile key;
  key.public_key = base::base64_encode(
      std::string_view{reinterpret_cast<const char*>(public_key.data()), public_key.size()});
  key.key_id = key_id.empty() ? "key-" + crypto::sha256_hex(key.public_key).substr(0, 8)
                              : std::string{key_id};
  key.seed = base::base64_encode(seed);
  if (!path.empty()) {
    Json root{{"keyId", key.key_id},
              {"publicKey", key.public_key},
              {"privateKey", key.seed}};
    std::string error;
    if (!write_private_file(path, root.dump(2) + "\n", error)) {
      return fail(error);
    }
  }
  return key;
}

} // namespace pi::plugin
