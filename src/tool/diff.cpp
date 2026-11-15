#include "tool/diff.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pi::tool {

namespace {

constexpr int kMaxTraceD = 2000;
constexpr std::size_t kMaxInputLines = 20'000;
constexpr std::size_t kMaxDiffLines = 4000;

std::vector<std::string_view> split_lines(std::string_view text) {
  std::vector<std::string_view> lines;
  if (text.empty()) {
    return lines;
  }
  std::size_t start = 0;
  while (start < text.size()) {
    const std::size_t newline = text.find('\n', start);
    if (newline == std::string_view::npos) {
      lines.push_back(text.substr(start));
      break;
    }
    lines.push_back(text.substr(start, newline - start));
    start = newline + 1;
    if (start == text.size()) {
      break;
    }
  }
  return lines;
}

std::string_view strip_cr(std::string_view line) {
  if (!line.empty() && line.back() == '\r') {
    line.remove_suffix(1);
  }
  return line;
}

struct Op {
  enum class Kind { Equal, Delete, Insert };
  Kind kind = Kind::Equal;
  std::size_t old_index = 0;
  std::size_t new_index = 0;
};

bool build_ops(const std::vector<std::string_view>& old_lines,
               const std::vector<std::string_view>& new_lines, std::vector<Op>& ops) {
  const int n = static_cast<int>(old_lines.size());
  const int m = static_cast<int>(new_lines.size());
  if (static_cast<std::size_t>(n) > kMaxInputLines ||
      static_cast<std::size_t>(m) > kMaxInputLines) {
    return false;
  }
  if (n == 0 && m == 0) {
    return true;
  }

  const int max = n + m;
  const int offset = max;
  std::vector<int> v(static_cast<std::size_t>(2 * max + 1), 0);
  std::vector<std::vector<int>> trace;
  trace.reserve(static_cast<std::size_t>(std::min(max, kMaxTraceD) + 1));

  int found_d = -1;
  for (int d = 0; d <= max; ++d) {
    if (d > kMaxTraceD) {
      return false;
    }
    trace.push_back(v);
    for (int k = -d; k <= d; k += 2) {
      int x = 0;
      if (k == -d || (k != d && v[static_cast<std::size_t>(offset + k - 1)] <
                                    v[static_cast<std::size_t>(offset + k + 1)])) {
        x = v[static_cast<std::size_t>(offset + k + 1)];
      } else {
        x = v[static_cast<std::size_t>(offset + k - 1)] + 1;
      }
      int y = x - k;
      while (x < n && y < m &&
             old_lines[static_cast<std::size_t>(x)] == new_lines[static_cast<std::size_t>(y)]) {
        ++x;
        ++y;
      }
      v[static_cast<std::size_t>(offset + k)] = x;
      if (x >= n && y >= m) {
        found_d = d;
        break;
      }
    }
    if (found_d >= 0) {
      break;
    }
  }
  if (found_d < 0) {
    return false;
  }

  std::vector<Op> reversed;
  int x = n;
  int y = m;
  for (int d = found_d; d > 0; --d) {
    const std::vector<int>& previous = trace[static_cast<std::size_t>(d)];
    const int k = x - y;
    int previous_k = 0;
    if (k == -d || (k != d && previous[static_cast<std::size_t>(offset + k - 1)] <
                                  previous[static_cast<std::size_t>(offset + k + 1)])) {
      previous_k = k + 1;
    } else {
      previous_k = k - 1;
    }
    const int previous_x = previous[static_cast<std::size_t>(offset + previous_k)];
    const int previous_y = previous_x - previous_k;
    while (x > previous_x && y > previous_y) {
      reversed.push_back(
          Op{Op::Kind::Equal, static_cast<std::size_t>(x - 1), static_cast<std::size_t>(y - 1)});
      --x;
      --y;
    }
    if (x == previous_x) {
      reversed.push_back(
          Op{Op::Kind::Insert, static_cast<std::size_t>(x), static_cast<std::size_t>(previous_y)});
      y = previous_y;
    } else {
      reversed.push_back(
          Op{Op::Kind::Delete, static_cast<std::size_t>(previous_x), static_cast<std::size_t>(y)});
      x = previous_x;
    }
  }
  while (x > 0 && y > 0) {
    reversed.push_back(
        Op{Op::Kind::Equal, static_cast<std::size_t>(x - 1), static_cast<std::size_t>(y - 1)});
    --x;
    --y;
  }
  while (x > 0) {
    reversed.push_back(Op{Op::Kind::Delete, static_cast<std::size_t>(x - 1), 0});
    --x;
  }
  while (y > 0) {
    reversed.push_back(Op{Op::Kind::Insert, 0, static_cast<std::size_t>(y - 1)});
    --y;
  }
  std::reverse(reversed.begin(), reversed.end());
  ops = std::move(reversed);
  return true;
}

} // namespace

DiffResult unified_diff(std::string_view old_text, std::string_view new_text, std::string_view path,
                        std::size_t context_lines) {
  DiffResult result;
  const std::vector<std::string_view> old_lines = split_lines(old_text);
  const std::vector<std::string_view> new_lines = split_lines(new_text);
  if (old_lines == new_lines) {
    return result;
  }

  std::vector<Op> ops;
  if (!build_ops(old_lines, new_lines, ops)) {
    result.complete = false;
    return result;
  }

  std::vector<std::size_t> changes;
  for (std::size_t i = 0; i < ops.size(); ++i) {
    if (ops[i].kind != Op::Kind::Equal) {
      changes.push_back(i);
    }
  }
  if (changes.empty()) {
    return result;
  }

  std::string out;
  out += "--- " + std::string{path} + "\n";
  out += "+++ " + std::string{path} + "\n";

  std::size_t group_start = 0;
  while (group_start < changes.size()) {
    std::size_t group_end = group_start;
    while (group_end + 1 < changes.size() &&
           changes[group_end + 1] - changes[group_end] <= context_lines * 2 + 1) {
      ++group_end;
    }
    const std::size_t first = changes[group_start];
    const std::size_t last = changes[group_end];
    const std::size_t hunk_start = first > context_lines ? first - context_lines : 0;
    const std::size_t hunk_end = std::min(ops.size(), last + context_lines + 1);

    std::size_t old_start = 1;
    std::size_t new_start = 1;
    for (std::size_t i = 0; i < hunk_start; ++i) {
      if (ops[i].kind != Op::Kind::Insert) {
        ++old_start;
      }
      if (ops[i].kind != Op::Kind::Delete) {
        ++new_start;
      }
    }
    std::size_t old_count = 0;
    std::size_t new_count = 0;
    for (std::size_t i = hunk_start; i < hunk_end; ++i) {
      if (ops[i].kind != Op::Kind::Insert) {
        ++old_count;
      }
      if (ops[i].kind != Op::Kind::Delete) {
        ++new_count;
      }
    }

    out += "@@ -" + std::to_string(old_start) + "," + std::to_string(old_count) + " +" +
           std::to_string(new_start) + "," + std::to_string(new_count) + " @@\n";

    std::size_t new_line = new_start;
    std::size_t emitted_lines = 0;
    bool first_change_seen = false;
    for (std::size_t i = hunk_start; i < hunk_end; ++i) {
      const Op& op = ops[i];
      switch (op.kind) {
      case Op::Kind::Equal:
        out += " ";
        out += strip_cr(old_lines[op.old_index]);
        out += "\n";
        ++new_line;
        ++emitted_lines;
        break;
      case Op::Kind::Delete:
        if (!first_change_seen) {
          result.first_changed_line = new_line;
          first_change_seen = true;
        }
        out += "-";
        out += strip_cr(old_lines[op.old_index]);
        out += "\n";
        ++emitted_lines;
        break;
      case Op::Kind::Insert:
        if (!first_change_seen) {
          result.first_changed_line = new_line;
          first_change_seen = true;
        }
        out += "+";
        out += strip_cr(new_lines[op.new_index]);
        out += "\n";
        ++new_line;
        ++emitted_lines;
        break;
      }
      if (emitted_lines > kMaxDiffLines) {
        result.complete = false;
        out += "... (diff truncated)\n";
        group_start = changes.size();
        break;
      }
    }
    if (group_start >= changes.size()) {
      break;
    }
    group_start = group_end + 1;
  }

  result.unified = std::move(out);
  return result;
}

} // namespace pi::tool
