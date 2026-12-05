#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "project.h"
#include "objectbox_store.h"

namespace tfe::code {

struct RoleEdit {
  std::string role;
  std::string expected_version;
  std::string old;
  std::string new_text;
  // Several independent replacements inside one role. This exists because a
  // single old/new pair cannot express "change the signature and change the body
  // call", and duplicating the role entry instead is rejected as ambiguous.
  // Each pair must match exactly once, applied in order to the evolving text.
  std::vector<std::pair<std::string, std::string>> replace;
  // Used with `apply --amend` to remove a broken role edit from the saved draft.
  bool drop = false;
};

struct Receipt {
  std::string command;
  std::string key;
  bool passed = false;
};

struct State {
  int schema = 1;
  std::string project_hash;
  std::map<std::string, std::string> source_hashes;
  std::map<std::string, std::string> render_hashes;
  std::optional<Receipt> receipt;
};

struct ApplyResult {
  std::vector<std::string> changed;
  bool checked = false;
  // True for a preview: validations and rendering ran, nothing was written.
  bool dry_run = false;
  bool passed = true;
  // Structural operations surface what they created or moved so callers see
  // the final ids even when the role tree changed without a rewrite.
  std::vector<std::string> created;
  std::vector<std::string> moved;
  // Source files whose tree-sitter parse has ERROR nodes (Qt macros, for
  // example) import as one whole-file role; these are their workspace paths.
  std::vector<std::string> degraded;
};

// Outcome of a mechanical replacement across roles. `roles` counts the role
// edits the pattern produced and `replacements` the individual matches; the
// nested ApplyResult carries the files that changed (or would change).
struct ReplaceResult {
  ApplyResult apply;
  size_t roles = 0;
  size_t replacements = 0;
  std::string diff;
};

// Health of the active role index. In ObjectBox mode `store_matches_mirror` is
// false when .tfe-code/db disagrees with the project.json recovery mirror; a
// read still serves the mirror, and the next write republishes the database.
struct IndexReport {
  std::string mode;
  std::string path;
  uint64_t roles = 0;
  uint64_t files = 0;
  uint64_t bytes = 0;
  bool store_present = false;
  bool store_matches_mirror = true;
};

struct CommandStats {
  uint64_t calls = 0;
  uint64_t baseline_bytes = 0;
  uint64_t emitted_bytes = 0;
  uint64_t saved_bytes = 0;
  uint64_t baseline_tokens = 0;
  uint64_t emitted_tokens = 0;
  uint64_t saved_tokens = 0;
};

struct TelemetryReport {
  uint64_t total_calls = 0;
  uint64_t baseline_bytes = 0;
  uint64_t emitted_bytes = 0;
  uint64_t saved_bytes = 0;
  uint64_t baseline_tokens = 0;
  uint64_t emitted_tokens = 0;
  uint64_t saved_tokens = 0;
  double savings_percent = 0.0;
  std::map<std::string, CommandStats> by_command;
};

// One flattened row of the `tui` dashboard: outline order per file, with the
// nesting depth, the full version hash and 1-based source lines.
struct TuiRoleRow {
  std::string id;
  int depth = 0;
  std::string version;
  size_t line_count = 0;
  size_t source_start_line = 0;
  size_t source_end_line = 0;
  std::string first_line;
};

struct TuiFileRow {
  std::string path;
  std::vector<TuiRoleRow> roles;
};

class Workspace {
 public:
  explicit Workspace(std::filesystem::path root);
  // The workspace root, for watchers that follow the managed sources.
  const std::filesystem::path& root() const { return root_; }

  void CreateIgnoreFile();
  ApplyResult Import(const std::vector<std::string>& paths);
  Project LoadProject() const;
  State LoadState() const;
  std::map<std::string, std::string> Render();
  // Renders the tree and writes every changed file, so a database-only workspace
  // can materialise its sources on demand.
  std::map<std::string, std::string> Materialize();
  std::string Outline(const std::string& target, int depth, bool relative = false);
  std::string Tree(const std::string& target);
  std::string Show(const std::vector<std::string>& ids);
  // `#@ role [v:HASH]` headers only. The 12-char prefix is enough for `apply`,
  // and the result is what an agent needs before an edit when the full body
  // (or `show --json`) would cost far more than the hash itself.
  std::string ShowHeaders(const std::vector<std::string>& ids);
  std::string FindRole(const std::string& file, const std::string& name);
  std::map<std::string, Node> ShowRoles(const std::vector<std::string>& ids);
  // With ids_only the result is one `id: matching line` per role, like
  // `grep -rn`, instead of each matching role's whole body. A wrong query then
  // costs a fraction of a wrong body-returning search.
  std::string Search(const std::vector<std::string>& terms, const std::string& prefix,
                     const std::string& file = "", bool ids_only = false,
                     bool use_regex = false);
  // Emits a ready-to-edit apply payload for the roles matching `terms`, limited to
  // `files` when given. With no terms, every role of `files` is returned: that is
  // the one-call equivalent of reading those files, and it removes the discovery
  // round trips that a query-by-query search needs.
  std::string PrepareBatch(const std::vector<std::string>& terms,
                           const std::vector<std::string>& files = {});
  // Compact plain-text slice across files/queries: includes enclosing `.file`
  // headers (imports/constants), full matched leaf roles with short unambiguous
  // aliases and 12-char version prefixes, and 1-line summaries of omitted siblings.
  // When `include_callers` is true, appends one-line calling references across
  // other roles in the project for matched symbols.
  // With `headings_only` the selection is identical but only the `#@` headers
  // are printed, which is the cheap way to collect patch targets.
  std::string Context(const std::vector<std::string>& terms,
                      const std::vector<std::string>& files = {},
                      bool include_callers = false, bool headings_only = false);

  // The cheap map a caller needs before any role command.
  // With no target it lists the managed file paths, one per line, like `find`.
  // With a file path or role id it lists that node's direct children by local
  // name, like `ls`: names only, no repeated id prefixes, no versions.
  std::string List(const std::string& target = "");
  // Read-only outline snapshot feeding the interactive `tui` dashboard: for
  // every managed file whose path starts with `path_prefix`, its role tree in
  // outline order. A pure read; no telemetry is recorded.
  std::vector<TuiFileRow> TuiSnapshot(const std::string& path_prefix = "");
  // With `dry_run` the batch goes through the same version, fragment and syntax
  // validation and is rendered, but nothing is written and no check command
  // runs. A non-null `diff` receives the unified diff of the files that would
  // change, for both previews and real batches.
  ApplyResult Apply(const std::vector<RoleEdit>& edits,
                    const std::optional<std::string>& check_command,
                    bool amend = false, bool dry_run = false,
                    std::string* diff = nullptr);
  // Mechanical RE2 replacement across the roles selected by any of `terms`
  // (literal substrings of an id or its text), `files`, `prefix`, or `all`.
  // Each match is widened to the smallest unique line window so it satisfies
  // apply's exactly-once contract; windows that overlap are merged. Matches
  // inside `{{child}}` references are never touched. The batch is applied
  // atomically with the usual version guards and optional check command.
  ReplaceResult Replace(const std::string& pattern, const std::string& rewrite,
                        const std::vector<std::string>& terms,
                        const std::vector<std::string>& files,
                        const std::string& prefix, bool all,
                        const std::optional<std::string>& check_command,
                        bool dry_run, bool want_diff);
  ApplyResult AddRole(const std::string& parent_target,
                      const std::string& name,
                      const std::string& text,
                      const std::string& after_role = "",
                      const std::optional<std::string>& check_command = std::nullopt,
                      const std::string& before_role = "");
  ApplyResult MoveRole(const std::string& role_target,
                       const std::string& new_name_or_id,
                       const std::string& to_parent = "",
                       const std::string& after_role = "",
                       const std::optional<std::string>& check_command = std::nullopt,
                       const std::string& before_role = "");
  ApplyResult DeleteRole(const std::string& role_target,
                         const std::optional<std::string>& check_command = std::nullopt);
  TelemetryReport GetStats(bool reset = false);
  std::string FormatStats(bool json = false, bool reset = false);
  // Active role index for this workspace: "objectbox" when the engine store is
  // authoritative, "json" for the project.json/state.json mirror path.
  std::string IndexMode() const { return use_objectbox_ ? "objectbox" : "json"; }
  // Nonempty when the mode was inferred rather than requested or recorded; the
  // CLI prints it to stderr once.
  std::string IndexNotice() const { return index_notice_; }
  Receipt Check(const std::string& command);
  // Index diagnostics: active mode, store path and size, role/file counts, and
  // whether the ObjectBox store still matches the project.json mirror.
  IndexReport InspectIndex();
  // Force a republish of the mirror into .tfe-code/db. A usage error in JSON
  // mode, where project.json is authoritative and there is nothing to rebuild.
  IndexReport RebuildIndex();
  ApplyResult Sync();
  ApplyResult Watch(int timeout_ms = 0, bool once = false);

 private:
  struct Snapshot {
    Project project;
    State state;
    std::string serialized_project;
    std::map<std::string, std::string> sources;
    std::set<std::string> deleted_sources;
  };

  std::filesystem::path StorePath(const std::string& name) const;
  std::filesystem::path ObjectBoxDir() const;
  void PersistIndexMode() const;
  void SyncObjectBoxIndex(const Project& project) const;
  void RecordTelemetry(const std::string& command, uint64_t baseline_bytes,
                       uint64_t emitted_bytes) const;
  void RecoverIfNeeded() const;
  Snapshot LoadConsistent(bool recover = true) const;
  Snapshot LoadForImport() const;
  ApplyResult Commit(Snapshot before, Project candidate,
                     const std::map<std::string, std::string>& rendered,
                     const std::optional<std::string>& check_command,
                     bool write_sources);
  std::filesystem::path root_;
  // When TFE_CODE_INDEX=objectbox the role tree is persisted in the engine's
  // ObjectBox store. .tfe-code/project.json remains the crash-recovery mirror,
  // so the existing journal guarantees are unchanged; the database is the
  // working index and is rebuilt from that mirror whenever they disagree.
  bool use_objectbox_ = false;
  // Set when the mode was inferred from an existing store instead of requested
  // or recorded; empty otherwise.
  std::string index_notice_;
};

}  // namespace tfe::code
