#pragma once

#include <string>

namespace tfe::code {

// A line-oriented unified diff between two in-memory texts, labelled with
// `path` on the `---`/`+++` lines and using three lines of context. Returns an
// empty string when the texts are byte-identical, so a caller can concatenate
// the diffs of changed files without a separate equality check.
std::string UnifiedDiff(const std::string& path, const std::string& before,
                        const std::string& after);

}  // namespace tfe::code
