// 测试用 MCP stdio server：实现 initialize / tools / resources / prompts。
#include "provider/types.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace {

using Json = pi::provider::Json;

Json text_content(std::string text) {
  return Json::array({Json{{"type", "text"}, {"text", std::move(text)}}});
}

Json handle(const Json& request) {
  const std::string method = request.value("method", "");
  const auto id = request.find("id");
  if (id == request.end() || !id->is_number_integer()) {
    return Json(nullptr); // notification
  }

  Json response = Json::object();
  response["jsonrpc"] = "2.0";
  if (const char* string_id = std::getenv("PITH_FAKE_STRING_ID");
      string_id != nullptr && *string_id != '\0') {
    response["id"] = std::to_string(id->get<std::int64_t>());
  } else {
    response["id"] = *id;
  }

  if (method == "initialize") {
    response["result"] = Json{{"protocolVersion", "2024-11-05"},
                              {"capabilities", Json{{"tools", Json::object()},
                                                    {"resources", Json::object()},
                                                    {"prompts", Json::object()}}},
                              {"serverInfo", Json{{"name", "fake"}, {"version", "1.0"}}}};
    return response;
  }
  if (method == "tools/list") {
    Json echo_schema = Json::parse(
        R"({"type":"object","properties":{"text":{"type":"string"}},"required":["text"]})");
    Json env_schema = Json::parse(R"({"type":"object","properties":{}})");
    response["result"] = Json{
        {"tools",
         Json::array(
             {Json{{"name", "echo"}, {"description", "Echo text"}, {"inputSchema", echo_schema}},
              Json{{"name", "fail"}, {"description", "Always fails"}, {"inputSchema", echo_schema}},
              Json{{"name", "env"},
                   {"description", "Return test env"},
                   {"inputSchema", env_schema}}})}};
    return response;
  }
  if (method == "resources/list") {
    response["result"] = Json{{"resources", Json::array({Json{{"uri", "file:///a.txt"},
                                                              {"name", "a.txt"},
                                                              {"mimeType", "text/plain"}}})}};
    return response;
  }
  if (method == "resources/templates/list") {
    response["result"] =
        Json{{"resourceTemplates",
              Json::array({Json{{"uriTemplate", "file:///{path}"}, {"name", "file"}}})}};
    return response;
  }
  if (method == "resources/read") {
    response["result"] = Json{{"contents", Json::array({Json{{"uri", "file:///a.txt"},
                                                             {"mimeType", "text/plain"},
                                                             {"text", "resource body"}}})}};
    return response;
  }
  if (method == "prompts/list") {
    response["result"] = Json{
        {"prompts",
         Json::array(
             {Json{{"name", "greet"},
                   {"description", "Greet someone"},
                   {"arguments",
                    Json::array(
                        {Json{{"name", "who"}, {"description", "person"}, {"required", true}},
                         Json{{"name", "style"}, {"description", "tone"}, {"required", false}}})}},
              Json{{"name", "noargs"}, {"description", "No arguments"}}})}};
    return response;
  }
  if (method == "prompts/get") {
    const Json params = request.value("params", Json::object());
    const std::string name = params.value("name", "");
    const Json arguments = params.value("arguments", Json::object());
    if (name == "greet") {
      const std::string who = arguments.value("who", "");
      const std::string style = arguments.value("style", "cordial");
      if (who.empty()) {
        response["error"] = Json{{"code", -32602}, {"message", "missing who"}};
        return response;
      }
      response["result"] =
          Json{{"description", "greeting"},
               {"messages",
                Json::array({Json{{"role", "user"},
                                  {"content", Json{{"type", "text"},
                                                   {"text", "Hello " + who + " (" + style + ")"}}}},
                             Json{{"role", "assistant"},
                                  {"content", Json{{"type", "text"}, {"text", "Hi!"}}}}})}};
      return response;
    }
    if (name == "noargs") {
      response["result"] = Json{
          {"messages",
           Json::array({Json{{"role", "user"},
                             {"content", Json{{"type", "text"}, {"text", "no-args-prompt"}}}}})}};
      return response;
    }
  }
  if (method == "tools/call") {
    const Json params = request.value("params", Json::object());
    const std::string name = params.value("name", "");
    const Json arguments = params.value("arguments", Json::object());
    if (name == "echo") {
      response["result"] = Json{{"content", text_content("echo: " + arguments.value("text", ""))},
                                {"isError", false}};
      return response;
    }
    if (name == "fail") {
      response["result"] = Json{{"content", text_content("boom")}, {"isError", true}};
      return response;
    }
    if (name == "env") {
      const char* value = std::getenv("FAKE_MCP_ENV");
      response["result"] =
          Json{{"content", text_content(value == nullptr ? "" : value)}, {"isError", false}};
      return response;
    }
  }

  response["error"] = Json{{"code", -32601}, {"message", "method not found: " + method}};
  return response;
}

} // namespace

int main() {
  std::string line;
  while (std::getline(std::cin, line)) {
    if (line.empty()) {
      continue;
    }
    Json response;
    try {
      response = handle(Json::parse(line));
    } catch (const std::exception&) {
      continue;
    }
    if (!response.is_null()) {
      std::cout << response.dump() << '\n' << std::flush;
    }
  }
  return 0;
}
