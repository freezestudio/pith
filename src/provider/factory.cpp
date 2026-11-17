#include "provider/types.hpp"

#include "provider/anthropic.hpp"
#include "provider/azure.hpp"
#include "provider/bedrock.hpp"
#include "provider/google.hpp"
#include "provider/openai.hpp"
#include "provider/responses.hpp"

#include <stdexcept>
#include <utility>

namespace pi::provider {

std::unique_ptr<Provider> make_provider(Api api, Config config) {
  switch (api) {
  case Api::OpenAiCompletions:
    return make_openai_provider(std::move(config));
  case Api::AnthropicMessages:
    return make_anthropic_provider(std::move(config));
  case Api::OpenAiResponses:
    return make_responses_provider(std::move(config));
  case Api::GoogleGenerativeAi:
    return make_google_provider(std::move(config));
  case Api::AzureOpenAiCompletions:
    return make_azure_completions_provider(std::move(config));
  case Api::AzureOpenAiResponses:
    return make_azure_responses_provider(std::move(config));
  case Api::AwsBedrock:
    return make_bedrock_provider(std::move(config));
  }
  throw std::invalid_argument("未知的 provider API");
}

} // namespace pi::provider
