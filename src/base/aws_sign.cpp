#include "base/aws_sign.hpp"

#include "base/crypto.hpp"
#include "base/time.hpp"

#include <algorithm>
#include <ranges>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace pi::aws {

namespace {

std::string trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r')) {
    text.remove_suffix(1);
  }
  return std::string{text};
}

std::string lowercase(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

struct ParsedUrl {
  std::string host;
  std::string path;
  std::string query;
};

ParsedUrl parse_url(std::string_view url) {
  ParsedUrl out;
  const std::size_t scheme = url.find("://");
  const std::size_t start = scheme == std::string_view::npos ? 0 : scheme + 3;
  const std::size_t slash = url.find('/', start);
  const std::size_t query = url.find('?', start);
  const std::size_t host_end = std::min(slash == std::string_view::npos ? url.size() : slash,
                                        query == std::string_view::npos ? url.size() : query);
  out.host = std::string{url.substr(start, host_end - start)};
  if (slash != std::string_view::npos && (query == std::string_view::npos || slash < query)) {
    out.path = std::string{
        url.substr(slash, (query == std::string_view::npos ? url.size() : query) - slash)};
  } else {
    out.path = "/";
  }
  if (query != std::string_view::npos) {
    out.query = std::string{url.substr(query + 1)};
  }
  return out;
}

std::string canonical_query(std::string_view query) {
  if (query.empty()) {
    return {};
  }
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (start <= query.size()) {
    const std::size_t end = query.find('&', start);
    parts.emplace_back(
        query.substr(start, end == std::string_view::npos ? query.size() - start : end - start));
    if (end == std::string_view::npos) {
      break;
    }
    start = end + 1;
  }
  std::ranges::sort(parts);
  std::string out;
  for (const auto& part : parts) {
    if (!out.empty()) {
      out.push_back('&');
    }
    out += part;
  }
  return out;
}

} // namespace

std::string aws_timestamp_now() {
  const auto now = std::chrono::system_clock::now();
  const std::time_t seconds = std::chrono::system_clock::to_time_t(now);
  const std::tm utc = pi::base::gmtime_copy(seconds);
  char buffer[32];
  std::strftime(buffer, sizeof(buffer), "%Y%m%dT%H%M%SZ", &utc);
  return buffer;
}

std::vector<std::string> sign_v4(std::string_view method, std::string_view url,
                                 std::string_view body, std::string_view region,
                                 std::string_view service, const Credentials& credentials,
                                 const std::vector<std::string>& extra_headers,
                                 std::string_view timestamp) {
  const ParsedUrl parsed = parse_url(url);
  const std::string amz_date = timestamp.empty() ? aws_timestamp_now() : std::string{timestamp};
  const std::string date = amz_date.substr(0, 8);
  const std::string payload_hash = pi::crypto::sha256_hex(body);

  std::map<std::string, std::string> signed_headers;
  signed_headers["host"] = parsed.host;
  signed_headers["x-amz-date"] = amz_date;
  for (const auto& header : extra_headers) {
    const std::size_t colon = header.find(':');
    if (colon == std::string::npos) {
      continue;
    }
    const std::string name = lowercase(trim(std::string_view{header}.substr(0, colon)));
    if (name == "content-type") {
      signed_headers[name] = trim(std::string_view{header}.substr(colon + 1));
    }
  }
  if (!credentials.session_token.empty()) {
    signed_headers["x-amz-security-token"] = credentials.session_token;
  }

  std::string canonical_headers;
  std::string signed_names;
  for (const auto& [name, value] : signed_headers) {
    canonical_headers += name + ":" + value + "\n";
    if (!signed_names.empty()) {
      signed_names.push_back(';');
    }
    signed_names += name;
  }

  const std::string canonical_request = std::string{method} + "\n" + parsed.path + "\n" +
                                        canonical_query(parsed.query) + "\n" + canonical_headers +
                                        "\n" + signed_names + "\n" + payload_hash;
  const std::string scope =
      date + "/" + std::string{region} + "/" + std::string{service} + "/aws4_request";
  const std::string string_to_sign = "AWS4-HMAC-SHA256\n" + amz_date + "\n" + scope + "\n" +
                                     pi::crypto::sha256_hex(canonical_request);

  const std::string key = "AWS4" + credentials.secret_key;
  const auto k_date = pi::crypto::hmac_sha256(key, date);
  const auto k_region = pi::crypto::hmac_sha256(
      std::string_view{reinterpret_cast<const char*>(k_date.data()), k_date.size()}, region);
  const auto k_service = pi::crypto::hmac_sha256(
      std::string_view{reinterpret_cast<const char*>(k_region.data()), k_region.size()}, service);
  const auto k_signing = pi::crypto::hmac_sha256(
      std::string_view{reinterpret_cast<const char*>(k_service.data()), k_service.size()},
      "aws4_request");
  const auto signature = pi::crypto::hmac_sha256(
      std::string_view{reinterpret_cast<const char*>(k_signing.data()), k_signing.size()},
      string_to_sign);

  std::vector<std::string> headers = extra_headers;
  headers.push_back("x-amz-date: " + amz_date);
  if (!credentials.session_token.empty()) {
    headers.push_back("x-amz-security-token: " + credentials.session_token);
  }
  headers.push_back("Authorization: AWS4-HMAC-SHA256 Credential=" + credentials.access_key + "/" +
                    scope + ", SignedHeaders=" + signed_names +
                    ", Signature=" + pi::crypto::hex(signature));
  return headers;
}

} // namespace pi::aws
