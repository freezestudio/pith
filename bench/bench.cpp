#include "agent/loop.hpp"
#include "context/cache_warmer.hpp"
#include "context/tokens.hpp"
#include "provider/stream_event_batcher.hpp"
#include "provider/types.hpp"
#include "session/store.hpp"
#include "tool_api/tool.hpp"
#include "tui/markdown.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#ifndef PITH_VERSION
#define PITH_VERSION "0.0.0"
#endif

namespace {

using Clock = std::chrono::steady_clock;
using pi::Json;

double elapsed_ms(Clock::time_point start) {
  return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct TempDir {
  std::filesystem::path path;
  TempDir() {
    path = std::filesystem::temp_directory_path() /
           ("pith-bench-" + pi::session::generate_session_id());
    std::filesystem::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

struct Metrics {
  int tool_calls = 0;
  double tool_ms = 0.0;
  double token_ms = 0.0;
  std::int64_t tokens = 0;
  int stream_events = 0;
  double stream_ms = 0.0;
  int stream_flushes = 0;
  int cache_ops = 0;
  double cache_ms = 0.0;
  int markdown_lines = 0;
  double markdown_ms = 0.0;

  [[nodiscard]] double tool_us_per_call() const {
    return tool_calls == 0 ? 0.0 : tool_ms * 1000.0 / tool_calls;
  }
  [[nodiscard]] double stream_events_per_sec() const {
    return stream_ms <= 0.0 ? 0.0 : static_cast<double>(stream_events) / stream_ms / 1000.0;
  }
  [[nodiscard]] double cache_ns_per_op() const {
    return cache_ops == 0 ? 0.0 : cache_ms * 1000000.0 / cache_ops;
  }
};

class MockTool final : public pi::agent::Tool {
public:
  explicit MockTool(std::string name) : name_(std::move(name)) {}
  [[nodiscard]] std::string_view name() const noexcept override { return name_; }
  [[nodiscard]] std::string_view description() const noexcept override { return "bench"; }
  [[nodiscard]] Json parameters() const override {
    return Json::parse(R"({"type":"object","properties":{},"additionalProperties":true})");
  }
  pi::agent::ToolResult execute(const Json&, const pi::agent::ToolContext&) override {
    calls.fetch_add(1, std::memory_order_relaxed);
    return pi::agent::ToolResult{"ok", false, Json::object()};
  }
  std::atomic_int calls{0};

private:
  std::string name_;
};

class ToolBatchProvider final : public pi::provider::Provider {
public:
  explicit ToolBatchProvider(int tools_per_batch) : tools_per_batch_(tools_per_batch) {}

  [[nodiscard]] pi::provider::Api api() const noexcept override {
    return pi::provider::Api::OpenAiCompletions;
  }

  pi::provider::ChatResult chat(const pi::provider::ChatRequest&,
                                const pi::provider::EventCallback&,
                                const std::atomic_bool*) override {
    pi::provider::ChatResult result;
    result.provider = "bench";
    result.model = "bench";
    if (!called_) {
      called_ = true;
      result.stop_reason = "toolUse";
      for (int i = 0; i < tools_per_batch_; ++i) {
        pi::provider::ToolCall call;
        call.index = i;
        call.id = "call_" + std::to_string(i);
        call.name = "probe";
        call.arguments = "{}";
        result.tool_calls.push_back(call);
      }
      return result;
    }
    result.stop_reason = "stop";
    result.text = "done";
    return result;
  }

  void reset() { called_ = false; }

private:
  int tools_per_batch_ = 1;
  bool called_ = false;
};

void bench_tool_batch(Metrics& metrics) {
  constexpr int kRounds = 20;
  constexpr int kToolsPerBatch = 20;
  TempDir dir;
  auto session = pi::session::Session::create(dir.path / "bench.jsonl", "/tmp");
  pi::agent::ToolRegistry tools;
  auto tool = std::make_shared<MockTool>("probe");
  tools.add(tool);
  ToolBatchProvider provider{kToolsPerBatch};
  pi::agent::AgentOptions options;
  options.max_turns = 4;
  options.tool_execution = pi::agent::ToolExecutionMode::Parallel;
  pi::agent::AgentLoop loop(provider, session, tools, options);

  const auto start = Clock::now();
  for (int i = 0; i < kRounds; ++i) {
    provider.reset();
    const auto result = loop.run("run tools", {});
    if (!result.completed) {
      std::fprintf(stderr, "bench: tool batch run failed: %s\n", result.error.c_str());
    }
  }
  metrics.tool_ms = elapsed_ms(start);
  metrics.tool_calls = tool->calls.load();
}

void bench_token_estimate(Metrics& metrics) {
  std::vector<Json> messages;
  messages.reserve(2000);
  const std::string text(200, 'x');
  for (int i = 0; i < 2000; ++i) {
    const char* role = i % 2 == 0 ? "user" : "assistant";
    messages.push_back(Json{{"role", role},
                            {"content", Json::array({Json{{"type", "text"}, {"text", text}}})}});
  }
  std::vector<pi::ToolSpec> tools{
      pi::ToolSpec{"probe", "bench", Json::parse(R"({"type":"object","properties":{}})")}};
  const auto start = Clock::now();
  for (int i = 0; i < 20; ++i) {
    metrics.tokens = pi::context::estimate_context_tokens(messages, "system", tools).tokens;
  }
  metrics.token_ms = elapsed_ms(start);
}

void bench_stream_batcher(Metrics& metrics) {
  constexpr int kEvents = 200000;
  const pi::provider::ProviderStreamInfo info{"bench", "bench", "openai-completions"};
  std::atomic_int flushed{0};
  pi::provider::StreamEventBatcher batcher(
      [&](const pi::provider::ProviderStreamInfo&, const pi::provider::StreamEvent&) {
        flushed.fetch_add(1, std::memory_order_relaxed);
      });
  pi::provider::StreamEvent event;
  event.kind = pi::provider::StreamEvent::Kind::TextDelta;
  event.text = "x";
  const auto start = Clock::now();
  for (int i = 0; i < kEvents; ++i) {
    batcher.push(info, event);
  }
  batcher.flush();
  metrics.stream_ms = elapsed_ms(start);
  metrics.stream_events = kEvents;
  metrics.stream_flushes = flushed.load();
}

void bench_cache_decision(Metrics& metrics) {
  constexpr int kOps = 1000000;
  const pi::context::CacheWarmingSettings settings;
  const pi::provider::CostRates rates{1.0, 2.0, 0.01, 1.0};
  int warm = 0;
  const auto start = Clock::now();
  for (int i = 0; i < kOps; ++i) {
    warm += pi::context::evaluate_cache_warming(1'000'000, rates, settings).warm ? 1 : 0;
  }
  metrics.cache_ms = elapsed_ms(start);
  metrics.cache_ops = kOps;
  (void)warm;
}

void bench_markdown(Metrics& metrics) {
  std::string body;
  body.reserve(2000 * 64);
  for (int i = 0; i < 250; ++i) {
    body += "## Section " + std::to_string(i) + "\n";
    body += "- item **bold** and `code` with a [link](https://example.com)\n";
    body += "> quote line with *emphasis*\n";
    body += "```cpp\nint value = " + std::to_string(i) + ";\n```\n";
    body += "plain paragraph line with some words to wrap at width\n";
    body += "| a | b |\n|---|---|\n| 1 | 2 |\n";
    body += "\n";
  }
  pi::tui::MarkdownRenderer renderer(false);
  renderer.set_width(120);
  const auto start = Clock::now();
  std::string rendered = renderer.feed(body);
  rendered += renderer.flush();
  metrics.markdown_ms = elapsed_ms(start);
  metrics.markdown_lines =
      static_cast<int>(std::count(rendered.begin(), rendered.end(), '\n'));
}

const char* os_name() {
#if defined(__linux__)
  return "linux";
#elif defined(__APPLE__)
  return "darwin";
#else
  return "unknown";
#endif
}

const char* arch_name() {
#if defined(__x86_64__)
  return "x86_64";
#elif defined(__aarch64__)
  return "arm64";
#else
  return "unknown";
#endif
}

} // namespace

int main(int argc, char** argv) {
  const bool json_output = argc > 1 && std::string_view{argv[1]} == "--json";
  Metrics metrics;
  bench_tool_batch(metrics);
  bench_token_estimate(metrics);
  bench_stream_batcher(metrics);
  bench_cache_decision(metrics);
  bench_markdown(metrics);

  if (json_output) {
    const Json out{{"version", PITH_VERSION},
                   {"platform", std::string{os_name()} + "/" + arch_name()},
                   {"tool_batch_us_per_call", metrics.tool_us_per_call()},
                   {"tool_batch_calls", metrics.tool_calls},
                   {"token_estimate_ms", metrics.token_ms},
                   {"token_estimate_tokens", metrics.tokens},
                   {"stream_events_per_sec",
                    metrics.stream_ms <= 0.0
                        ? 0.0
                        : static_cast<double>(metrics.stream_events) * 1000.0 /
                              metrics.stream_ms},
                   {"stream_events", metrics.stream_events},
                   {"stream_flushes", metrics.stream_flushes},
                   {"cache_decision_ns_per_op", metrics.cache_ns_per_op()},
                   {"cache_decision_ops", metrics.cache_ops},
                   {"markdown_render_ms", metrics.markdown_ms},
                   {"markdown_lines", metrics.markdown_lines}};
    std::printf("%s\n", out.dump(2).c_str());
    return 0;
  }

  std::printf("pith benchmark %s\n", PITH_VERSION);
  std::printf("platform=%s/%s cxx=%ld compiler=%s\n", os_name(), arch_name(),
              static_cast<long>(__cplusplus), __VERSION__);
  std::printf("tool_batch      %d calls        %8.2f ms  %7.1f us/call\n", metrics.tool_calls,
              metrics.tool_ms, metrics.tool_us_per_call());
  std::printf("token_estimate  2000 msgs x20  %8.2f ms  tokens=%lld\n", metrics.token_ms,
              static_cast<long long>(metrics.tokens));
  std::printf("stream_batcher  %d events      %8.2f ms  %7.1fM events/s  flushes=%d\n",
              metrics.stream_events, metrics.stream_ms, metrics.stream_events_per_sec(),
              metrics.stream_flushes);
  std::printf("cache_decision  %d ops         %8.2f ms  %7.1f ns/op\n", metrics.cache_ops,
              metrics.cache_ms, metrics.cache_ns_per_op());
  std::printf("markdown_render %d lines       %8.2f ms\n", metrics.markdown_lines,
              metrics.markdown_ms);
  return 0;
}
