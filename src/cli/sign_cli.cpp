#include "cli/sign_cli.hpp"
#include "base/fs.hpp"

#include "base/base64.hpp"
#include "base/crypto.hpp"
#include "base/ed25519.hpp"
#include "config/paths.hpp"
#include "plugin/signature.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace pi::cli {

namespace {

Result<std::string> read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return fail("无法读取文件: " + pi::fs::to_utf8(path));
  }
  return std::string{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

bool write_file(const std::filesystem::path& path, std::string_view content) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  if (!out) {
    return false;
  }
  out.write(content.data(), static_cast<std::streamsize>(content.size()));
  return out.good();
}

std::string base64_public_key(std::string_view seed) {
  const auto key = crypto::ed25519_public_key(seed);
  return base::base64_encode(
      std::string_view{reinterpret_cast<const char*>(key.data()), key.size()});
}

constexpr const char* kSignUsage = R"(用法: pith sign <file> (--key <key.json> | --seed <base64>) [选项]

选项:
  --key <key.json>      Ed25519 私钥文件（pith plugin keygen 生成）
  --seed <base64>       32 字节 Ed25519 种子
  --key-id <id>         签名 keyId
  -o, --output <file>   输出 .sig.json（默认 <file>.sig.json）
  -h, --help            显示帮助
)";

constexpr const char* kVerifyUsage = R"(用法: pith verify <file> [--sig <sig.json>] (--key <key.json|base64> | --key-id <id>)

选项:
  --sig <file>          签名文件（默认 <file>.sig.json）
  --key <key.json|base64>
                        公钥文件或 base64 公钥
  --key-id <id>         从信任库按 keyId 查找公钥
  -h, --help            显示帮助
)";

int run_sign(int argc, char** argv) {
  std::filesystem::path input;
  std::filesystem::path output;
  std::filesystem::path key_file;
  std::string seed_text;
  std::string key_id;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      std::cout << kSignUsage;
      return 0;
    }
    auto take = [&](const char* name, std::string& out) -> int {
      const std::string_view view{name};
      if (arg == view) {
        if (i + 1 >= argc) {
          std::fprintf(stderr, "pith: %s 需要参数\n", name);
          return -1;
        }
        out = argv[++i];
        return 1;
      }
      const std::string prefix = std::string{name} + "=";
      if (arg.rfind(prefix, 0) == 0) {
        out = arg.substr(prefix.size());
        return 1;
      }
      return 0;
    };
    std::string value;
    int matched = take("--out", value);
    if (matched == 0) {
      matched = take("-o", value);
    }
    if (matched != 0) {
      if (matched < 0) {
        return 2;
      }
      output = value;
      continue;
    }
    if ((matched = take("--key", value)) != 0) {
      if (matched < 0) {
        return 2;
      }
      key_file = value;
      continue;
    }
    if ((matched = take("--seed", value)) != 0) {
      if (matched < 0) {
        return 2;
      }
      seed_text = value;
      continue;
    }
    if ((matched = take("--key-id", value)) != 0) {
      if (matched < 0) {
        return 2;
      }
      key_id = value;
      continue;
    }
    if (!arg.empty() && arg[0] == '-') {
      std::fprintf(stderr, "pith: 未知参数: %s\n", arg.c_str());
      return 2;
    }
    if (!input.empty()) {
      std::fprintf(stderr, "pith: 参数过多\n");
      return 2;
    }
    input = arg;
  }
  if (input.empty()) {
    std::fputs(kSignUsage, stderr);
    return 2;
  }

  std::string seed;
  std::string public_key;
  if (!key_file.empty()) {
    auto key = plugin::read_key_file(key_file);
    if (!key) {
      std::fprintf(stderr, "pith: %s\n", key.error().message.c_str());
      return 1;
    }
    const auto decoded = base::base64_decode(key->seed);
    if (!decoded || decoded->size() != 32) {
      std::fprintf(stderr, "pith: 密钥文件 privateKey 无效\n");
      return 1;
    }
    seed = *decoded;
    public_key = key->public_key;
    if (key_id.empty()) {
      key_id = key->key_id;
    }
  } else if (!seed_text.empty()) {
    const auto decoded = base::base64_decode(seed_text);
    if (!decoded || decoded->size() != 32) {
      std::fprintf(stderr, "pith: --seed 必须是 base64 的 32 字节种子\n");
      return 2;
    }
    seed = *decoded;
    public_key = base64_public_key(seed);
  } else {
    std::fprintf(stderr, "pith: 需要 --key 或 --seed\n");
    return 2;
  }
  if (key_id.empty()) {
    key_id = "key-" + crypto::sha256_hex(public_key).substr(0, 8);
  }

  auto bytes = read_file(input);
  if (!bytes) {
    std::fprintf(stderr, "pith: %s\n", bytes.error().message.c_str());
    return 1;
  }
  const auto signature = crypto::ed25519_sign(*bytes, seed);
  const Json sidecar{
      {"algorithm", "ed25519"},
      {"keyId", key_id},
      {"publicKey", public_key},
      {"value", base::base64_encode(std::string_view{
                    reinterpret_cast<const char*>(signature.data()), signature.size()})},
  };
  if (output.empty()) {
    output = input;
    output += ".sig.json";
  }
  if (!write_file(output, sidecar.dump(2) + "\n")) {
    std::fprintf(stderr, "pith: 无法写入 %s\n", pi::fs::to_utf8(output).c_str());
    return 1;
  }
  std::printf("signed %s -> %s (keyId %s)\n", pi::fs::to_utf8(input).c_str(), pi::fs::to_utf8(output).c_str(),
              key_id.c_str());
  return 0;
}

std::optional<std::string> resolve_trusted_key(const std::filesystem::path& key_file,
                                               const std::string& key_text,
                                               const std::string& key_id,
                                               std::string& error) {
  if (!key_file.empty()) {
    // 支持两种文件：plugin keygen 的 key.json，或仅含 base64 公钥的 .pub。
    if (auto raw = read_file(key_file)) {
      std::string text = *raw;
      while (!text.empty() && (text.back() == '\n' || text.back() == '\r' ||
                               text.back() == ' ')) {
        text.pop_back();
      }
      if (const auto decoded = base::base64_decode(text);
          decoded && decoded->size() == 32) {
        return text;
      }
    }
    auto key = plugin::read_key_file(key_file);
    if (!key) {
      error = key.error().message;
      return std::nullopt;
    }
    return key->public_key;
  }
  if (!key_text.empty()) {
    if (const auto decoded = base::base64_decode(key_text);
        decoded && decoded->size() == 32) {
      return key_text;
    }
    std::error_code ec;
    if (std::filesystem::is_regular_file(key_text, ec)) {
      auto key = plugin::read_key_file(key_text);
      if (!key) {
        error = key.error().message;
        return std::nullopt;
      }
      return key->public_key;
    }
    error = "--key 不是 base64 公钥或密钥文件";
    return std::nullopt;
  }
  if (!key_id.empty()) {
    std::vector<std::string> warnings;
    const auto trust = plugin::TrustStore::load(config::default_agent_dir(),
                                                std::filesystem::current_path() / ".pith",
                                                true, warnings);
    const auto stored = trust.find(key_id);
    if (!stored) {
      error = "信任库中没有 keyId: " + key_id + "（pith plugin trust <key>）";
      return std::nullopt;
    }
    return *stored;
  }
  error = "需要 --key 或 --key-id 指定可信公钥";
  return std::nullopt;
}

int run_verify(int argc, char** argv) {
  std::filesystem::path input;
  std::filesystem::path sig_file;
  std::filesystem::path key_file;
  std::string key_text;
  std::string key_id;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--help" || arg == "-h") {
      std::cout << kVerifyUsage;
      return 0;
    }
    auto take = [&](const char* name, std::string& out) -> int {
      const std::string_view view{name};
      if (arg == view) {
        if (i + 1 >= argc) {
          std::fprintf(stderr, "pith: %s 需要参数\n", name);
          return -1;
        }
        out = argv[++i];
        return 1;
      }
      const std::string prefix = std::string{name} + "=";
      if (arg.rfind(prefix, 0) == 0) {
        out = arg.substr(prefix.size());
        return 1;
      }
      return 0;
    };
    std::string value;
    int matched = take("--sig", value);
    if (matched != 0) {
      if (matched < 0) {
        return 2;
      }
      sig_file = value;
      continue;
    }
    if ((matched = take("--key", value)) != 0) {
      if (matched < 0) {
        return 2;
      }
      if (std::filesystem::is_regular_file(value)) {
        key_file = value;
      } else {
        key_text = value;
      }
      continue;
    }
    if ((matched = take("--key-id", value)) != 0) {
      if (matched < 0) {
        return 2;
      }
      key_id = value;
      continue;
    }
    if (!arg.empty() && arg[0] == '-') {
      std::fprintf(stderr, "pith: 未知参数: %s\n", arg.c_str());
      return 2;
    }
    if (!input.empty()) {
      std::fprintf(stderr, "pith: 参数过多\n");
      return 2;
    }
    input = arg;
  }
  if (input.empty()) {
    std::fputs(kVerifyUsage, stderr);
    return 2;
  }
  if (sig_file.empty()) {
    sig_file = input;
    sig_file += ".sig.json";
  }
  auto sig_text = read_file(sig_file);
  if (!sig_text) {
    std::fprintf(stderr, "pith: %s\n", sig_text.error().message.c_str());
    return 1;
  }
  Json sidecar;
  try {
    sidecar = Json::parse(*sig_text);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "pith: 签名文件解析失败: %s\n", e.what());
    return 1;
  }
  if (!sidecar.is_object() || sidecar.value("algorithm", "") != "ed25519") {
    std::fprintf(stderr, "pith: 不支持的签名文件\n");
    return 1;
  }
  const std::string sig_key_id = sidecar.value("keyId", "");
  const std::string embedded_key = sidecar.value("publicKey", "");
  const auto signature_bytes = base::base64_decode(sidecar.value("value", ""));
  if (!signature_bytes || signature_bytes->size() != 64) {
    std::fprintf(stderr, "pith: 签名值无效\n");
    return 1;
  }
  if (!key_id.empty() && key_id != sig_key_id) {
    std::fprintf(stderr, "pith: keyId 不匹配: 期望 %s，实际 %s\n", key_id.c_str(),
                 sig_key_id.c_str());
    return 1;
  }

  std::string error;
  const auto trusted = resolve_trusted_key(key_file, key_text, key_id, error);
  if (!trusted) {
    std::fprintf(stderr, "pith: %s\n", error.c_str());
    return 1;
  }
  if (!embedded_key.empty() && *trusted != embedded_key) {
    std::fprintf(stderr, "pith: 签名公钥与可信公钥不一致\n");
    return 1;
  }
  const auto public_key_bytes = base::base64_decode(*trusted);
  if (!public_key_bytes || public_key_bytes->size() != 32) {
    std::fprintf(stderr, "pith: 可信公钥无效\n");
    return 1;
  }
  auto bytes = read_file(input);
  if (!bytes) {
    std::fprintf(stderr, "pith: %s\n", bytes.error().message.c_str());
    return 1;
  }

  crypto::Ed25519PublicKey public_key{};
  std::copy(public_key_bytes->begin(), public_key_bytes->end(), public_key.begin());
  crypto::Ed25519Signature signature{};
  std::copy(signature_bytes->begin(), signature_bytes->end(), signature.begin());
  if (!crypto::ed25519_verify(public_key, *bytes, signature)) {
    std::fprintf(stderr, "pith: 签名校验失败\n");
    return 1;
  }
  std::printf("verified %s (keyId %s)\n", pi::fs::to_utf8(input).c_str(), sig_key_id.c_str());
  return 0;
}

} // namespace

int run_sign_command(int argc, char** argv) {
  if (argc < 1) {
    return 2;
  }
  const std::string command = argv[0];
  if (command == "sign") {
    return run_sign(argc, argv);
  }
  if (command == "verify") {
    return run_verify(argc, argv);
  }
  std::fprintf(stderr, "pith: 未知命令: %s\n", command.c_str());
  return 2;
}

} // namespace pi::cli
