#include "diff.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace tfe::code {
namespace {

constexpr size_t kContext = 3;
// A codemod diff is for review, not for a patch-application contract. Above
// this many LCS cells the middle block is reported as a replacement instead of
// growing an O(n*m) table; the result is still a valid unified diff.
constexpr size_t kMaxCells = 2'000'000;

struct Op {
  char kind;  // ' ', '-', '+'
  std::string line;
};

std::vector<std::string> SplitLines(const std::string& text, bool& trailing_newline) {
  std::vector<std::string> lines;
  trailing_newline = false;
  size_t start = 0;
  while (start < text.size()) {
    const size_t newline = text.find('\n', start);
    if (newline == std::string::npos) {
      lines.push_back(text.substr(start));
      return lines;
    }
    lines.push_back(text.substr(start, newline - start));
    start = newline + 1;
    trailing_newline = start == text.size();
  }
  return lines;
}

std::vector<Op> DiffOps(const std::vector<std::string>& before,
                        const std::vector<std::string>& after) {
  size_t prefix = 0;
  while (prefix < before.size() && prefix < after.size() && before[prefix] == after[prefix]) {
    ++prefix;
  }
  size_t suffix = 0;
  while (suffix < before.size() - prefix && suffix < after.size() - prefix &&
         before[before.size() - 1 - suffix] == after[after.size() - 1 - suffix]) {
    ++suffix;
  }
  const size_t old_count = before.size() - prefix - suffix;
  const size_t new_count = after.size() - prefix - suffix;

  std::vector<Op> ops;
  ops.reserve(before.size() + after.size());
  for (size_t i = 0; i < prefix; ++i) ops.push_back({' ', before[i]});

  const bool too_large = old_count != 0 && new_count > kMaxCells / old_count;
  if (old_count == 0 || new_count == 0 || too_large) {
    for (size_t i = 0; i < old_count; ++i) ops.push_back({'-', before[prefix + i]});
    for (size_t i = 0; i < new_count; ++i) ops.push_back({'+', after[prefix + i]});
  } else {
    const size_t columns = new_count + 1;
    std::vector<uint32_t> lcs((old_count + 1) * columns, 0);
    for (size_t i = old_count; i-- > 0;) {
      for (size_t j = new_count; j-- > 0;) {
        lcs[i * columns + j] =
            before[prefix + i] == after[prefix + j]
                ? lcs[(i + 1) * columns + j + 1] + 1
                : std::max(lcs[(i + 1) * columns + j], lcs[i * columns + j + 1]);
      }
    }
    size_t i = 0;
    size_t j = 0;
    while (i < old_count && j < new_count) {
      if (before[prefix + i] == after[prefix + j]) {
        ops.push_back({' ', before[prefix + i]});
        ++i;
        ++j;
      } else if (lcs[(i + 1) * columns + j] >= lcs[i * columns + j + 1]) {
        ops.push_back({'-', before[prefix + i]});
        ++i;
      } else {
        ops.push_back({'+', after[prefix + j]});
        ++j;
      }
    }
    while (i < old_count) ops.push_back({'-', before[prefix + i++]});
    while (j < new_count) ops.push_back({'+', after[prefix + j++]});
  }

  for (size_t i = 0; i < suffix; ++i) {
    ops.push_back({' ', before[before.size() - suffix + i]});
  }
  return ops;
}

struct Position {
  size_t old_before = 0;
  size_t new_before = 0;
};

std::vector<Position> PrefixPositions(const std::vector<Op>& ops) {
  std::vector<Position> positions(ops.size() + 1);
  for (size_t i = 0; i < ops.size(); ++i) {
    positions[i + 1] = positions[i];
    if (ops[i].kind != '+') ++positions[i + 1].old_before;
    if (ops[i].kind != '-') ++positions[i + 1].new_before;
  }
  return positions;
}

std::vector<std::pair<size_t, size_t>> Hunks(const std::vector<Op>& ops) {
  std::vector<std::pair<size_t, size_t>> ranges;
  size_t i = 0;
  while (i < ops.size()) {
    if (ops[i].kind == ' ') {
      ++i;
      continue;
    }
    size_t start = i >= kContext ? i - kContext : 0;
    size_t end = i + 1;
    while (true) {
      size_t next_change = end;
      while (next_change < ops.size() && ops[next_change].kind == ' ') ++next_change;
      if (next_change >= ops.size() || next_change - end > 2 * kContext) break;
      end = next_change + 1;
    }
    end = std::min(ops.size(), end + kContext);
    ranges.emplace_back(start, end);
    i = end;
  }
  return ranges;
}

void AppendLine(std::string& out, char kind, const std::string& line) {
  out += kind;
  out += line;
  out += '\n';
}

}  // namespace

std::string UnifiedDiff(const std::string& path, const std::string& before,
                        const std::string& after) {
  if (before == after) return "";

  bool before_newline = false;
  bool after_newline = false;
  const auto old_lines = SplitLines(before, before_newline);
  const auto new_lines = SplitLines(after, after_newline);
  const auto ops = DiffOps(old_lines, new_lines);
  const auto positions = PrefixPositions(ops);

  std::string out;
  out += "--- a/" + path + "\n";
  out += "+++ b/" + path + "\n";

  for (const auto& [start, end] : Hunks(ops)) {
    const size_t old_start = positions[start].old_before;
    const size_t new_start = positions[start].new_before;
    size_t old_count = positions[end].old_before - old_start;
    size_t new_count = positions[end].new_before - new_start;
    // A zero-length side keeps the position itself (git prints `-0,0` for an
    // insertion into an empty file), so shift only the non-empty side to 1-based.
    out += "@@ -" + std::to_string(old_count == 0 ? old_start : old_start + 1) + "," +
           std::to_string(old_count) + " +" +
           std::to_string(new_count == 0 ? new_start : new_start + 1) + "," +
           std::to_string(new_count) + " @@\n";

    size_t old_line = old_start;
    size_t new_line = new_start;
    for (size_t i = start; i < end; ++i) {
      const Op& op = ops[i];
      AppendLine(out, op.kind, op.line);
      const bool old_at_end =
          op.kind != '+' && !before_newline && old_line + 1 == old_lines.size();
      const bool new_at_end =
          op.kind != '-' && !after_newline && new_line + 1 == new_lines.size();
      // One marker is enough when a context line is the unterminated last line
      // of both sides.
      if (old_at_end || new_at_end) out += "\\ No newline at end of file\n";
      if (op.kind != '+') ++old_line;
      if (op.kind != '-') ++new_line;
    }
  }
  return out;
}

}  // namespace tfe::code
