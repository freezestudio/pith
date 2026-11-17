#include "agent/permission.hpp"

#include "base/glob.hpp"

namespace pi::agent {

PermissionMode PermissionPolicy::resolve(std::string_view tool,
                                         std::string* matched_pattern) const {
  PermissionMode mode = default_mode;
  if (matched_pattern != nullptr) {
    matched_pattern->clear();
  }
  for (const auto& rule : rules) {
    if (rule.pattern.empty() || !pi::base::glob_match(rule.pattern, tool)) {
      continue;
    }
    mode = rule.mode;
    if (matched_pattern != nullptr) {
      *matched_pattern = rule.pattern;
    }
  }
  return mode;
}

bool parse_permission_mode(std::string_view text, PermissionMode& out) {
  if (text == "allow") {
    out = PermissionMode::Allow;
    return true;
  }
  if (text == "ask") {
    out = PermissionMode::Ask;
    return true;
  }
  if (text == "deny") {
    out = PermissionMode::Deny;
    return true;
  }
  return false;
}

const char* permission_mode_name(PermissionMode mode) {
  switch (mode) {
  case PermissionMode::Allow:
    return "allow";
  case PermissionMode::Ask:
    return "ask";
  case PermissionMode::Deny:
    return "deny";
  }
  return "allow";
}

} // namespace pi::agent
