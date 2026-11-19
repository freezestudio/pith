#include "agent/loop.hpp"
#include "context/cache_warmer.hpp"
#include "context/tokens.hpp"
#include "provider/stream_event_batcher.hpp"
#include "provider/types.hpp"
#include "session/store.hpp"
#include "tool_api/tool.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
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

void bench_tool_batch() {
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
  const double ms = elapsed_ms(start);
  const int calls = tool->calls.load();
  std::printf("tool_batch      %d calls (%dx%d)  %8.2f ms  %7.1f us/call\n", calls, kRounds,
              kToolsPerBatch, ms, ms * 1000.0 / static_cast<double>(calls));
}

void bench_token_estimate() {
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
  std::int64_t tokens = 0;
  const auto start = Clock::now();
  for (int i = 0; i < 20; ++i) {
    tokens = pi::context::estimate_context_tokens(messages, "system", tools).tokens;
  }
  const double ms = elapsed_ms(start);
  std::printf("token_estimate  2000 msgs x20  %8.2f ms  tokens=%lld\n", ms,
              static_cast<long long>(tokens));
}

void bench_stream_batcher() {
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
  const double ms = elapsed_ms(start);
  std::printf("stream_batcher  %d events      %8.2f ms  %7.1fM events/s  flushes=%d\n", kEvents,
              ms, static_cast<double>(kEvents) / ms / 1000.0, flushed.load());
}

void bench_cache_decision() {
  constexpr int kOps = 1000000;
  const pi::context::CacheWarmingSettings settings;
  const pi::provider::CostRates rates{1.0, 2.0, 0.01, 1.0};
  int warm = 0;
  const auto start = Clock::now();
  for (int i = 0; i < kOps; ++i) {
    warm += pi::context::evaluate_cache_warming(1'000'000, rates, settings).warm ? 1 : 0;
  }
  const double ms = elapsed_ms(start);
  std::printf("cache_decision  %d ops         %8.2f ms  %7.1f ns/op  warm=%d\n", kOps, ms,
              ms * 1000000.0 / static_cast<double>(kOps), warm);
}

} // namespace

int main() {
  std::printf("pith benchmark %s\n", PITH_VERSION);
#if defined(__linux__)
  const char* os_name = "linux";
#elif defined(__APPLE__)
  const char* os_name = "darwin";
#else
  const char* os_name = "unknown";
#endif
#if defined(__x86_64__)
  const char* arch = "x86_64";
#elif defined(__aarch64__)
  const char* arch = "arm64";
#else
  const char* arch = "unknown";
#endif
  std::printf("platform=%s/%s cxx=%ld compiler=%s\n", os_name, arch,
              static_cast<long>(__cplusplus), __VERSION__);
  bench_tool_batch();
  bench_token_estimate();
  bench_stream_batcher();
  bench_cache_decision();
  return 0;
}
