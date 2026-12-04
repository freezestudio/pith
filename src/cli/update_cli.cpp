#include "cli/update_cli.hpp"

#include "base/json.hpp"
#include "base/version.hpp"
#include "platform/release.hpp"
#include "provider/http.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <string_view>
#include <vector>

namespace pi::cli {

namespace {

std::string strip_version_prefix(std::string version) {
  while (!version.empty() && (version.front() == ' ' || version.front() == '\t')) {
    version.erase(version.begin());
  }
  while (!version.empty() && (version.back() == ' ' || version.back() == '\t' ||
                              version.back() == '\n' || version.back() == '\r')) {
    version.pop_back();
  }
  if (!version.empty() && (version.front() == 'v' || version.front() == 'V')) {
    version.erase(version.begin());
  }
  // 比较时忽略预发布/构建后缀（0.1.16-rc1 视为 0.1.16）。
  const std::size_t suffix = version.find_first_of("-+");
  if (suffix != std::string::npos) {
    version.resize(suffix);
  }
  return version;
}

std::vector<std::string> split_version(const std::string& version) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (start <= version.size()) {
    const std::size_t dot = version.find('.', start);
    parts.push_back(version.substr(start, dot == std::string::npos ? std::string::npos
                                                                  : dot - start));
    if (dot == std::string::npos) {
      break;
    }
    start = dot + 1;
  }
  return parts;
}

int component_number(const std::string& part) {
  int value = 0;
  for (const char c : part) {
    if (std::isdigit(static_cast<unsigned char>(c)) == 0) {
      break;
    }
    value = value * 10 + (c - '0');
  }
  return value;
}

void print_usage() {
  std::puts(
      "用法: pith update [选项]\n"
      "\n"
      "检查发布源的最新版本；只读检查，不会替换当前二进制。\n"
      "\n"
      "选项:\n"
      "  --url <url>   发布 JSON 地址（也可用 PITH_UPDATE_URL）\n"
      "  --json        以 JSON 输出结果\n"
      "  -h, --help    显示帮助\n"
      "\n"
      "发布 JSON 支持 Gitea/GitHub release（tag_name/assets）或\n"
      "{\"version\":\"0.1.16\",\"url\":\"…\",\"sha256\":\"…\",\"notes\":\"…\"}。");
}

} // namespace

std::string current_platform_tag() {
  return platform::release_platform_tag();
}

bool version_newer(const std::string& candidate, const std::string& current) {
  const std::vector<std::string> lhs = split_version(strip_version_prefix(candidate));
  const std::vector<std::string> rhs = split_version(strip_version_prefix(current));
  const std::size_t count = std::max(lhs.size(), rhs.size());
  for (std::size_t i = 0; i < count; ++i) {
    const int left = i < lhs.size() ? component_number(lhs[i]) : 0;
    const int right = i < rhs.size() ? component_number(rhs[i]) : 0;
    if (left != right) {
      return left > right;
    }
  }
  return false;
}

std::optional<UpdateInfo> parse_release_json(const Json& root, const std::string& platform) {
  if (!root.is_object()) {
    return std::nullopt;
  }
  UpdateInfo info;
  info.version = strip_version_prefix(root.value("version", root.value("tag_name", "")));
  if (info.version.empty()) {
    return std::nullopt;
  }
  info.url = root.value("url", "");
  info.sha256 = root.value("sha256", "");
  info.notes = root.value("notes", root.value("body", ""));

  const auto assets = root.find("assets");
  if (assets != root.end() && assets->is_array()) {
    const std::string expected = "pith-" + info.version + "-" + platform + ".tar.gz";
    for (const auto& asset : *assets) {
      if (!asset.is_object()) {
        continue;
      }
      const std::string name = asset.value("name", "");
      if (name.find(expected) == std::string::npos) {
        continue;
      }
      if (info.url.empty()) {
        info.url = asset.value("browser_download_url", asset.value("download_url", ""));
      }
      if (info.sha256.empty()) {
        const std::string digest = asset.value("digest", "");
        if (digest.rfind("sha256:", 0) == 0) {
          info.sha256 = digest.substr(7);
        }
      }
      break;
    }
  }
  return info;
}

int run_update_command(int argc, char** argv) {
  std::string url;
  bool json = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg = argv[i];
    if (arg == "--url") {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "pith update: --url 缺少参数\n");
        return 2;
      }
      url = argv[++i];
    } else if (arg.rfind("--url=", 0) == 0) {
      url = std::string{arg.substr(6)};
    } else if (arg == "--json") {
      json = true;
    } else if (arg == "-h" || arg == "--help") {
      print_usage();
      return 0;
    } else {
      std::fprintf(stderr, "pith update: 未知参数 %s\n", std::string{arg}.c_str());
      return 2;
    }
  }
  if (url.empty()) {
    if (const char* env = std::getenv("PITH_UPDATE_URL"); env != nullptr) {
      url = env;
    }
  }
  if (url.empty()) {
    std::fprintf(stderr, "pith update: 需要 --url 或 PITH_UPDATE_URL\n");
    return 2;
  }

  std::string body;
  bool too_large = false;
  try {
    const provider::HttpResponse response = provider::get_json(
        url, {"Accept: application/json"},
        [&body, &too_large](std::string_view bytes) {
          if (body.size() + bytes.size() > 4 * 1024 * 1024) {
            too_large = true;
            return;
          }
          body.append(bytes);
        },
        15'000);
    if (!response.ok()) {
      std::fprintf(stderr, "pith update: %s\n",
                   provider::describe_http_error(response).c_str());
      return 1;
    }
    if (too_large) {
      std::fprintf(stderr, "pith update: 发布 JSON 超过 4 MiB\n");
      return 1;
    }
  } catch (const std::exception& e) {
    std::fprintf(stderr, "pith update: %s\n", e.what());
    return 1;
  }

  Json root;
  try {
    root = Json::parse(body);
  } catch (const std::exception& e) {
    std::fprintf(stderr, "pith update: 发布 JSON 解析失败: %s\n", e.what());
    return 1;
  }
  const auto info = parse_release_json(root, current_platform_tag());
  if (!info) {
    std::fprintf(stderr, "pith update: 发布 JSON 缺少版本信息\n");
    return 1;
  }
  const bool newer = version_newer(info->version, PITH_VERSION);

  if (json) {
    Json out = Json{{"current", PITH_VERSION},
                    {"latest", info->version},
                    {"updateAvailable", newer}};
    if (!info->url.empty()) {
      out["url"] = info->url;
    }
    if (!info->sha256.empty()) {
      out["sha256"] = info->sha256;
    }
    if (!info->notes.empty()) {
      out["notes"] = info->notes;
    }
    std::puts(dump_json(out).c_str());
    return 0;
  }

  std::printf("current: %s\n", PITH_VERSION);
  std::printf("latest:  %s\n", info->version.c_str());
  std::printf("status:  %s\n", newer ? "update available" : "up to date");
  if (!info->url.empty()) {
    std::printf("url:     %s\n", info->url.c_str());
  }
  if (!info->sha256.empty()) {
    std::printf("sha256:  %s\n", info->sha256.c_str());
  }
  if (newer && !info->notes.empty()) {
    std::printf("notes:   %s\n", info->notes.substr(0, 240).c_str());
  }
  return 0;
}

} // namespace pi::cli
