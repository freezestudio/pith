#pragma once

// Azure OpenAI：复用 OpenAI Chat Completions / Responses 的请求与解析，
// 使用 Azure v1 base URL、api-version 查询参数与 api-key 头。

#include "provider/types.hpp"

namespace pi::provider {

[[nodiscard]] std::unique_ptr<Provider> make_azure_completions_provider(Config config);
[[nodiscard]] std::unique_ptr<Provider> make_azure_responses_provider(Config config);

} // namespace pi::provider
