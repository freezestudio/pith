#include "plugin/signature.hpp"
#include "platform/process.hpp"

#include "base/base64.hpp"
#include "base/ed25519.hpp"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>


namespace {

int g_failures = 0;

void check(bool cond, const char* what) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", what);
    ++g_failures;
  }
}

struct TempDir {
  std::filesystem::path path;
  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pith-plugin-signature-test-" + std::to_string(pi::platform::process_id()) + "-" +
            std::to_string(std::rand()));
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

void write_file(const std::filesystem::path& path, std::string_view text) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
}

std::string seed_bytes() {
  std::string seed(32, '\0');
  for (std::size_t i = 0; i < seed.size(); ++i) {
    seed[i] = static_cast<char>(i * 7 + 3);
  }
  return seed;
}

std::string seed_from_b64(std::string_view text) {
  const auto decoded = pi::base::base64_decode(text);
  return decoded ? *decoded : std::string{};
}

std::string public_key_base64(std::string_view seed) {
  const auto key = pi::crypto::ed25519_public_key(seed);
  return pi::base::base64_encode(
      std::string_view{reinterpret_cast<const char*>(key.data()), key.size()});
}

constexpr const char* kManifestBody = R"json({
  "name": "signed-demo",
  "version": "1.0.0",
  "apiVersion": 1,
  "command": "/bin/echo",
  "tools": [{"name": "noop", "description": "Noop"}]
})json";

void test_canonical_payload() {
  const auto first = pi::Json::parse(R"json({"b":1,"a":{"z":true,"y":[1,2]}})json");
  const auto second = pi::Json::parse(R"json({"a":{"y":[1,2],"z":true},"b":1})json");
  check(pi::plugin::canonical_payload(first) == pi::plugin::canonical_payload(second),
        "signature: 规范化忽略键顺序");

  pi::Json signed_json = first;
  signed_json["signature"] = pi::Json{{"value", "x"}};
  check(pi::plugin::canonical_payload(first) == pi::plugin::canonical_payload(signed_json),
        "signature: 规范化忽略 signature 字段");
}

void test_key_file_and_signing() {
  TempDir dir;
  const auto key_path = dir.path / "key.json";
  auto key = pi::plugin::generate_key_file(key_path, "test-key");
  check(static_cast<bool>(key), "signature: 生成密钥");
  check(std::filesystem::exists(key_path), "signature: 密钥文件写入");

  auto reloaded = pi::plugin::read_key_file(key_path);
  check(static_cast<bool>(reloaded) && reloaded->key_id == "test-key",
        "signature: 读取密钥");
  check(reloaded->public_key == public_key_base64(seed_from_b64(reloaded->seed)),
        "signature: 公钥与种子一致");

  const auto manifest_path = dir.path / "plugins" / "signed-demo" / "pith-plugin.json";
  write_file(manifest_path, kManifestBody);
  auto signed_result = pi::plugin::sign_manifest_file(manifest_path, seed_from_b64(key->seed),
                                                      key->key_id);
  check(static_cast<bool>(signed_result), "signature: 清单签名");

  auto manifest = pi::plugin::load_manifest(manifest_path);
  check(static_cast<bool>(manifest), "signature: 重新加载清单");
  check(manifest->signature.key_id == "test-key", "signature: 清单 keyId");

  pi::plugin::TrustStore store;
  std::vector<std::string> warnings;
  auto added = pi::plugin::TrustStore::add(dir.path, key->key_id, key->public_key);
  check(static_cast<bool>(added), "signature: 写入信任库");
  store = pi::plugin::TrustStore::load(dir.path, {}, false, warnings);
  check(store.find("test-key").has_value(), "signature: 信任库读取");

  const auto check_result = pi::plugin::check_signature(*manifest, store);
  check(check_result.state == pi::plugin::SignatureState::Valid, "signature: 验签通过");
  check(static_cast<bool>(pi::plugin::enforce_signature(*manifest, check_result, false)),
        "signature: 策略允许已签名插件");

  // 未信任的 keyId。
  pi::plugin::TrustStore empty;
  const auto unknown = pi::plugin::check_signature(*manifest, empty);
  check(unknown.state == pi::plugin::SignatureState::UnknownKey, "signature: 未知密钥");
  check(!pi::plugin::enforce_signature(*manifest, unknown, false),
        "signature: 未知密钥默认拒绝");

  // 篡改清单：签名失效。
  std::ifstream signed_in{manifest_path};
  pi::Json tampered = pi::Json::parse(signed_in);
  tampered["version"] = "9.9.9";
  write_file(manifest_path, tampered.dump(2));
  auto tampered_manifest = pi::plugin::load_manifest(manifest_path);
  check(static_cast<bool>(tampered_manifest), "signature: 篡改清单可解析");
  const auto tampered_check = pi::plugin::check_signature(*tampered_manifest, store);
  check(tampered_check.state == pi::plugin::SignatureState::Invalid, "signature: 篡改检测");
  check(!pi::plugin::enforce_signature(*tampered_manifest, tampered_check, true),
        "signature: 篡改即使 allow_unsigned 也拒绝");

  // 未签名清单。
  const auto plain_path = dir.path / "plain" / "pith-plugin.json";
  write_file(plain_path, kManifestBody);
  auto plain = pi::plugin::load_manifest(plain_path);
  check(static_cast<bool>(plain), "signature: 未签名清单可解析");
  const auto plain_check = pi::plugin::check_signature(*plain, store);
  check(plain_check.state == pi::plugin::SignatureState::Unsigned, "signature: 未签名状态");
  check(static_cast<bool>(pi::plugin::enforce_signature(*plain, plain_check, false)),
        "signature: 进程外未签名默认允许");

  // 伪造的 native 清单需要 sha256，否则视为格式错误。
  const auto native_path = dir.path / "native" / "pith-plugin.json";
  write_file(native_path, R"json({"name":"n","apiVersion":1,"library":"/tmp/x.so","signature":{"algorithm":"ed25519","keyId":"test-key","value":"AAAA"}})json");
  auto native = pi::plugin::load_manifest(native_path);
  check(static_cast<bool>(native), "signature: native 清单可解析");
  check(pi::plugin::check_signature(*native, store).state ==
            pi::plugin::SignatureState::Malformed,
        "signature: native 缺 sha256 拒绝");
}

} // namespace

int main() {
  test_canonical_payload();
  test_key_file_and_signing();
  if (g_failures != 0) {
    std::fprintf(stderr, "signature: %d 项失败\n", g_failures);
    return 1;
  }
  std::puts("signature: all checks passed");
  return 0;
}
