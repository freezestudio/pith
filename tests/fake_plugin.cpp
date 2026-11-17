#include "base/json.hpp"

#include <iostream>
#include <string>

int main() {
  std::string line;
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
    if (!message.contains("id")) {
      continue;
    }
    const auto id = message["id"];
    pi::Json response = pi::Json::object();
    response["id"] = id;
    if (method == "initialize") {
      response["result"] = pi::Json{{"name", "fake-plugin"}, {"apiVersion", 1}};
    } else if (method == "tool/execute") {
      const auto params = message.value("params", pi::Json::object());
      const std::string name = params.value("name", "");
      if (name != "echo") {
        response["error"] = pi::Json{{"message", "unknown tool"}};
      } else {
        const auto arguments = params.value("arguments", pi::Json::object());
        response["result"] = pi::Json{{"output", "echo: " + arguments.value("text", "")},
                                      {"isError", false},
                                      {"details", pi::Json::object()}};
      }
    } else {
      response["error"] = pi::Json{{"message", "unknown method"}};
    }
    std::cout << response.dump() << '\n' << std::flush;
  }
  return 0;
}
