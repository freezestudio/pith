#include "provider/azure.hpp"
#include "base/json.hpp"

#include "provider/openai.hpp"
#include "provider/responses.hpp"
#include "provider/retry.hpp"

#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace pi::provider {

namespace {

std::string trim_trailing_slash(std::string url) {
  while (!url.empty() && url.back() == '/') {
    url.pop_back();
  }
  return url;
}

std::string normalize_azure_base(std::string base) {
  base = trim_trailing_slash(std::move(base));
  if (base.empty()) {
    return base;
  }
  // Azure 资源根路径统一补成 /openai/v1；已有自定义路径时保持不变。
  const bool azure_host = base.find(".openai.azure.com") != std::string::npos ||
                          base.find(".cognitiveservices.azure.com") != std::string::npos ||
                          base.find(".ai.azure.com") != std::string::npos;
  if (azure_host) {
    const auto scheme_end = base.find("://");
    const std::size_t path_start =
        scheme_end == std::string::npos ? std::string::npos : base.find('/', scheme_end + 3);
    if (path_start == std::string::npos || path_start + 1 >= base.size()) {
      return base + "/openai/v1";
    }
    const std::string path = base.substr(path_start);
    if (path == "/openai") {
      return base + "/v1";
    }
  }
  return base;
}

std::string azure_url(const Config& config, std::string_view path) {
  std::string base = normalize_azure_base(config.base_url);
  if (base.empty()) {
    throw std::runtime_error("Azure OpenAI: 缺少 baseUrl（models.json、AZURE_OPENAI_BASE_URL 或 "
                             "AZURE_OPENAI_RESOURCE_NAME）");
  }
  const std::string version = config.api_version.empty() ? "v1" : config.api_version;
  return base + "/" + std::string{path} + "?api-version=" + version;
}

std::vector<std::string> azure_headers(const Config& config) {
  return {"api-key: " + config.api_key, "Content-Type: application/json",
          "Accept: text/event-stream"};
}

class AzureCompletionsProvider final : public Provider {
public:
  explicit AzureCompletionsProvider(Config config) : config_(std::move(config)) {}

  [[nodiscard]] Api api() const noexcept override { return Api::AzureOpenAiCompletions; }

  ChatResult chat(const ChatRequest& request, const EventCallback& on_event,
                  const std::atomic_bool* cancel) override {
    if (config_.api_key.empty()) {
      throw std::runtime_error("Azure OpenAI: 缺少 api_key");
    }
    const std::string url = azure_url(config_, "chat/completions");
    const Json body = build_openai_body(config_, request);
    auto headers = azure_headers(config_);
    headers.insert(headers.end(), request.extra_headers.begin(), request.extra_headers.end());

    for (int attempt = 0;; ++attempt) {
      OpenAiStreamParser parser(on_event);
      const HttpResponse response = post_json_stream(
          url, headers, dump_json(body), [&parser](std::string_view bytes) { parser.feed(bytes); },
          config_.timeout_ms, cancel, config_.on_response);
      if (response.ok()) {
        parser.finish();
        ChatResult result = parser.result();
        result.provider = config_.provider;
        result.api = "azure-openai-completions";
        if (result.model.empty()) {
          result.model = config_.model;
        }
        return result;
      }
      if (attempt < config_.max_retries && is_retryable_response(response)) {
        if (!sleep_with_cancel(retry_delay_ms(response, attempt, config_.max_retry_delay_ms),
                               cancel)) {
          throw ProviderError{ErrorKind::Aborted, "aborted"};
        }
        continue;
      }
      throw_http_error(response, &parser.result());
    }
  }

private:
  Config config_;
};

class AzureResponsesProvider final : public Provider {
public:
  explicit AzureResponsesProvider(Config config) : config_(std::move(config)) {}

  [[nodiscard]] Api api() const noexcept override { return Api::AzureOpenAiResponses; }

  ChatResult chat(const ChatRequest& request, const EventCallback& on_event,
                  const std::atomic_bool* cancel) override {
    if (config_.api_key.empty()) {
      throw std::runtime_error("Azure OpenAI: 缺少 api_key");
    }
    const std::string url = azure_url(config_, "responses");
    const Json body = build_responses_body(config_, request);
    auto headers = azure_headers(config_);
    headers.insert(headers.end(), request.extra_headers.begin(), request.extra_headers.end());

    for (int attempt = 0;; ++attempt) {
      ResponsesStreamParser parser(on_event);
      const HttpResponse response = post_json_stream(
          url, headers, dump_json(body), [&parser](std::string_view bytes) { parser.feed(bytes); },
          config_.timeout_ms, cancel, config_.on_response);
      if (response.ok()) {
        parser.finish();
        if (!parser.error().empty()) {
          throw std::runtime_error(parser.error());
        }
        ChatResult result = parser.result();
        result.provider = config_.provider;
        result.api = "azure-openai-responses";
        if (result.model.empty()) {
          result.model = config_.model;
        }
        return result;
      }
      if (attempt < config_.max_retries && is_retryable_response(response)) {
        if (!sleep_with_cancel(retry_delay_ms(response, attempt, config_.max_retry_delay_ms),
                               cancel)) {
          throw ProviderError{ErrorKind::Aborted, "aborted"};
        }
        continue;
      }
      throw_http_error(response, &parser.result());
    }
  }

private:
  Config config_;
};

} // namespace

std::unique_ptr<Provider> make_azure_completions_provider(Config config) {
  return std::make_unique<AzureCompletionsProvider>(std::move(config));
}

std::unique_ptr<Provider> make_azure_responses_provider(Config config) {
  return std::make_unique<AzureResponsesProvider>(std::move(config));
}

} // namespace pi::provider
