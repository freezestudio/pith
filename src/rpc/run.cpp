#include "rpc/run.hpp"

#include "cli/runtime.hpp"
#include "rpc/server.hpp"

#include <csignal>
#include <iostream>
#include <string>

namespace pi::rpc {

namespace {

std::atomic<pi::agent::AgentLoop*> g_active_loop{nullptr};

void on_sigint(int) {
  if (auto* loop = g_active_loop.load(std::memory_order_relaxed); loop != nullptr) {
    loop->abort();
  }
}

} // namespace

int run(const cli::Options& options) {
  int exit_code = 0;
  auto runtime = cli::build_runtime(options, exit_code);
  if (!runtime) {
    return exit_code;
  }

  pi::agent::AgentLoop loop(*runtime->provider, *runtime->session, *runtime->tools,
                            runtime->agent_options);

  Meta meta;
  meta.cwd = runtime->cwd.native();
  meta.session_file = runtime->session_path.native();
  meta.session_id = runtime->session->header().id;
  meta.provider = runtime->model.provider;
  meta.model = runtime->model.id;
  meta.base_url = options.base_url_set ? options.base_url : runtime->model.base_url;
  meta.api = options.api_set
                 ? (options.api == "anthropic" ? "anthropic-messages" : "openai-completions")
                 : runtime->model.api;
  meta.thinking_level = options.thinking ? options.effort : "off";

  g_active_loop.store(&loop, std::memory_order_relaxed);
  std::signal(SIGINT, on_sigint);

  Server server(loop, *runtime->session, runtime->resources, std::move(meta), std::cin, std::cout);
  const int result = server.serve();

  g_active_loop.store(nullptr, std::memory_order_relaxed);
  std::signal(SIGINT, SIG_DFL);
  return result;
}

} // namespace pi::rpc
