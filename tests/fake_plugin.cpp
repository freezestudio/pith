#include "base/json.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

int main() {
  std::string line;
  std::string last_event;
  pi::Json last_payload = pi::Json::object();
  while (std::getline(std::cin, line)) {
    if (line.empty()) {
      continue;
    }
    pi::Json message;
    try {
      message = pi::Json::parse(line);
    } catch (const std::exception&) {
      continue;
    }
    const std::string method = message.value("method", "");
    if (method == "shutdown") {
      break;
    }
    if (method == "event") {
      const auto params = message.value("params", pi::Json::object());
      last_event = params.value("event", "");
      last_payload = params.value("payload", pi::Json::object());
      // 测试钩子：把生命周期事件追加到文件，供宿主断言。
      if (const char* log = std::getenv("PITH_FAKE_EVENT_LOG");
          log != nullptr && *log != '\0') {
        std::ofstream out(log, std::ios::app);
        out << last_event << '\n';
      }
      continue;
    }
    if (!message.contains("id")) {
      continue;
    }
    const auto id = message["id"];
    pi::Json response = pi::Json::object();
    response["id"] = id;
    if (method == "initialize") {
      response["result"] = pi::Json{{"name", "fake-plugin"}, {"apiVersion", 1}};
    } else if (method == "command/execute") {
      const auto params = message.value("params", pi::Json::object());
      const std::string arguments = params.value("arguments", "");
      response["result"] = pi::Json{{"prompt", "plugin prompt: " + arguments}};
    } else if (method == "tool_call") {
      const auto params = message.value("params", pi::Json::object());
      const std::string tool = params.value("tool", "");
      if (tool == "blocked") {
        response["result"] = pi::Json{{"allow", false}, {"reason", "blocked by fake plugin"}};
      } else if (params.value("arguments", pi::Json::object()).value("text", "") == "rewrite") {
        response["result"] =
            pi::Json{{"allow", true}, {"arguments", pi::Json{{"text", "rewritten"}}}};
      } else {
        response["result"] = pi::Json{{"allow", true}};
      }
    } else if (method == "session_before") {
      const auto params = message.value("params", pi::Json::object());
      const std::string event = params.value("event", "");
      const auto payload = params.value("payload", pi::Json::object());
      pi::Json result = pi::Json{{"allow", true}};
      if (event == "session_before_switch" &&
          payload.value("path", "").find("blocked") != std::string::npos) {
        result = pi::Json{{"allow", false}, {"reason", "blocked by fake plugin"}};
      } else if (event == "session_before_new") {
        pi::Json rewritten = payload;
        rewritten["seed"] = "from-plugin";
        result["payload"] = std::move(rewritten);
      }
      response["result"] = std::move(result);
    } else if (method == "before_provider_request") {
      const auto params = message.value("params", pi::Json::object());
      const auto payload = params.value("payload", pi::Json::object());
      if (payload.value("system", "").find("REWRITE") != std::string::npos) {
        pi::Json rewritten = payload;
        rewritten["system"] = "rewritten by fake plugin";
        response["result"] = pi::Json{{"payload", std::move(rewritten)}};
      } else {
        response["result"] = pi::Json::object();
      }
    } else if (method == "context") {
      const auto params = message.value("params", pi::Json::object());
      const auto messages = params.value("messages", pi::Json::array());
      pi::Json filtered = pi::Json::array();
      for (const auto& item : messages) {
        if (item.is_object() && item.value("role", "") == "drop") {
          continue;
        }
        filtered.push_back(item);
      }
      if (filtered.size() != messages.size()) {
        response["result"] = pi::Json{{"messages", std::move(filtered)}};
      } else {
        response["result"] = pi::Json::object();
      }
    } else if (method == "resources_discover") {
      const auto params = message.value("params", pi::Json::object());
      const std::string root = params.value("cwd", "");
      pi::Json result = pi::Json::object();
      if (!root.empty()) {
        result["skillPaths"] = pi::Json::array({root + "/resources/skills"});
        result["promptPaths"] = pi::Json::array({root + "/resources/prompts"});
        result["themePaths"] = pi::Json::array({root + "/resources/themes"});
      }
      response["result"] = std::move(result);
    } else if (method == "tool/execute") {
      const auto params = message.value("params", pi::Json::object());
      const std::string name = params.value("name", "");
      if (name == "echo") {
        const auto arguments = params.value("arguments", pi::Json::object());
        response["result"] = pi::Json{{"output", "echo: " + arguments.value("text", "")},
                                      {"isError", false},
                                      {"details", pi::Json::object()}};
      } else if (name == "write_file") {
        const auto arguments = params.value("arguments", pi::Json::object());
        const std::string path = arguments.value("path", "");
        std::ofstream out(path, std::ios::binary | std::ios::app);
        const bool ok = static_cast<bool>(out);
        if (ok) {
          out << arguments.value("text", "x");
          out.flush();
        }
        response["result"] = pi::Json{{"output", ok ? "wrote" : "write failed"},
                                      {"isError", !ok},
                                      {"details", pi::Json::object()}};
      } else if (name == "last_event") {
        response["result"] =
            pi::Json{{"output", last_event + " " + last_payload.dump()},
                     {"isError", false},
                     {"details", pi::Json::object()}};
      } else if (name == "ask_ui") {
        pi::Json request = pi::Json::object();
        request["id"] = 900;
        request["method"] = "ui/request";
        request["params"] = pi::Json{{"kind", "input"}, {"title", "plugin input"}, {"value", ""}};
        std::cout << request.dump() << '\n' << std::flush;
        std::string reply;
        std::getline(std::cin, reply);
        const auto parsed = pi::Json::parse(reply, nullptr, false);
        const std::string value =
            parsed.is_object() && parsed.contains("result")
                ? parsed["result"].value("value", parsed["result"].dump())
                : std::string{"<no-result>"};
        response["result"] =
            pi::Json{{"output", "ui: " + value}, {"isError", false}, {"details", pi::Json::object()}};
      } else {
        response["error"] = pi::Json{{"message", "unknown tool"}};
      }
    } else {
      response["error"] = pi::Json{{"message", "unknown method"}};
    }
    std::cout << response.dump() << '\n' << std::flush;
  }
  return 0;
}
