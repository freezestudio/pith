#pragma once

// AWS Signature V4（Bedrock 使用）。

#include <string>
#include <string_view>
#include <vector>

namespace pi::aws {

struct Credentials {
  std::string access_key;
  std::string secret_key;
  std::string session_token;
};

// 返回需要附加到 HTTP 请求的头（含 Authorization / x-amz-date /
// 可选 x-amz-security-token）。extra_headers 中除
// content-type 外不参与签名。
[[nodiscard]] std::vector<std::string>
sign_v4(std::string_view method, std::string_view url, std::string_view body,
        std::string_view region, std::string_view service, const Credentials& credentials,
        const std::vector<std::string>& extra_headers = {}, std::string_view timestamp = {});

// AWS 时间格式：20260830T123600Z。
[[nodiscard]] std::string aws_timestamp_now();

} // namespace pi::aws
