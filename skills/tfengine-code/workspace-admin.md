---
name: tfengine-code-workspace-admin
description: Setup, ignore rules, real-time file watch, external sync, structural role operations, token telemetry, JSON apply schema, and crash recovery for imported .tfe-code workspaces. Read only when needed.
---

# TFEngine Code — workspace setup, sync, JSON schema, and recovery

Read this file only when importing a workspace for the first time, configuring
`.tfe-codeignore`, running background real-time synchronization (`watch`),
reconciling edits made outside `tfe-code`, using structural role operations,
running a bulk/codemod replacement, recovering a degraded role, measuring token
economy via `stats`, inspecting the index, using raw JSON batches, or recovering
from an interrupted command.

## Supported Languages

`tfe-code` parses ASTs, tracks role versions, and verifies byte-identical render across:
- **Python:** `.py`
- **C / C++:** `.c`, `.cc`, `.cpp`, `.cxx`, `.h`, `.hpp`
- **TypeScript / JavaScript:** `.ts`, `.tsx`, `.js`, `.jsx`
- **QML:** `.qml`
- **XML:** `.xml`
- **Rust:** `.rs`
- **Go:** `.go`

## Importing and `.tfe-codeignore`

Import specific files with `tfe-code import FILE...` or recursively with
`tfe-code import .`. The receipt is a one-line summary of counts and degraded
paths; `--json` prints the full `changed`/`degraded`/`created`/`moved` object and
`--verbose` lists every path. When the workspace is a git repository whose
ignore rules do not cover `.tfe-code/`, `import` warns on stderr instead of
editing `.gitignore`. Recursive discovery always skips dot-directories — `.git/`,
`.tfe-code/`, `.worktrees/`, `.venv/`, `.cache/` — because they hold checkouts,
caches or state rather than managed sources, and no `.tfe-codeignore` rule can
re-include them. On top of that it excludes `venv/`, `env/`, `__pycache__/`,
`build/`, `dist/`, `target/`, and `node_modules/` by default. `tfe-code watch`
applies the same dot-directory rule.

Run `tfe-code ignore` to write those defaults to `.tfe-codeignore` without
overwriting an existing file. When `.tfe-codeignore` exists, its rules replace
the defaults while `.tfe-code` always stays protected. Supported patterns:
comments (`#`), `*`, `**`, relative paths, leading `/`, and trailing `/`.
Negation (`!`) is rejected; consumer `.gitignore` files are never read or
modified. Explicit file paths passed to `import` bypass `.tfe-codeignore`.

A C++ or TypeScript/JavaScript file whose tree-sitter parse contains ERROR
nodes does not fail the import: Qt macros (`Q_OBJECT`, `emit`, `Q_ARG(int, 2)`)
parse as errors without a preprocessor even though the compiler accepts the
file, and `.ts` collides with Qt Linguist XML translation files. QML and XML
follow the same rule, so a half-written `.qml` or `.xml` file still imports. Such
a file degrades to a single whole-file role (`.file`, holding the exact bytes) and its
path is listed in the `degraded` array of the `import --json`/`sync` result and in
the default import summary.
Degraded files stay editable through `apply` on the file role; `apply` still
rejects edits that would break the syntax of a structurally imported file.
Within a structurally imported file, a role whose lines sit at a smaller
indentation than the role itself (verbatim raw string or template literal
content, column-0 preprocessor guards) stays inside its parent verbatim so the
byte round trip stays exact.

## Real-Time Synchronization Daemon (`tfe-code watch`)

Instead of manually running `tfe-code sync` after external edits:
```bash
tfe-code watch [--timeout-ms N] [--once]
```
`tfe-code watch` uses a native cross-platform watcher (`efsw` on Linux `inotify`, macOS `kqueue`, and fallback) with debounced file events to automatically synchronize changed, created, moved, and deleted source files in the background without manual intervention.

## External Source Edits and `sync`

In default JSON mode, managed source files are authoritative:

- After editing, deleting, or byte-identically renaming a managed file outside
  `tfe-code`, run `tfe-code sync` (or run `watch`) and read fresh role versions before `apply`.
- `sync` removes deleted file roles and reconciles 1:1 content-preserving
  renames. Ambiguous duplicate-content matches fail without writing; resolve
  them to 1:1 first.
- Unrelated new files and edited renames require an explicit
  `tfe-code import PATH...`.
- Simultaneous source and index changes fail as a conflict for user resolution.

Rule of thumb: **external edit → `sync`; new file → `import`; then read the
receipt's `degraded` list.** `sync` always prints a JSON receipt;
`tfe-code import PATH --json` is its machine form, and the default import
summary also prints up to five degraded paths.

### Degraded roles: cause, risk, recovery

A file degrades to exactly one `<stem>.file` role holding its exact bytes when
its tree-sitter parse contains ERROR nodes. Common causes: Qt macros without a
preprocessor (`Q_OBJECT`, `emit`, `Q_ARG(int, 2)`), a half-written `.qml`/`.xml`
file, and `.ts` colliding with Qt Linguist XML. This is a parse fact, not a flag:
there is no `--force`, and re-importing the same broken bytes degrades again.

Risk: `context`/`show` for that role print the whole file, so the token saving
disappears; `apply` still works on the `.file` role as plain text, but the
syntax guard that protects structurally imported files does not apply (the file
is already degraded).

Diagnose with the `degraded` array of `import --json`/`sync`, with
`tfe-code outline FILE` (a single role means the file was not cut), or with
`tfe-code ls FILE` (a degraded file has no child roles). Recover the fine
structure by making the file parse and syncing it:

```bash
# after fixing the syntax (or the .ts extension) on disk
tfe-code sync
tfe-code outline path/to/file.cpp  # expect class/function roles again
```

`sync` re-imports every changed file (the lossless byte check still applies) and
its receipt's `degraded` array shrinks to `[]` when the file parses. Importing a
managed path with *unchanged* bytes re-cuts it, which matters only after a
grammar/tool update; after an on-disk edit, `import` refuses with "Source
changed; run sync". A file that must keep Qt macros will stay degraded by design
— edit its `.file` role, or exclude it from the managed tree.

In `TFE_CODE_INDEX=objectbox` mode, the role tree lives in `.tfe-code/db` and
source files are rendered output (`tfe-code render --write` materialises any
unwritten files on disk; `apply` materialises changed files automatically).
The mode is recorded in `.tfe-code/index-mode` on the first successful write, so
a command run without the variable keeps using the same store; `TFE_CODE_INDEX`
overrides the record, and `stats` prints the active mode.

## Structural Role Operations

To manipulate code structure without manual string surgery or copy-pasting:
- `tfe-code add-role PARENT_ROLE NEW_ROLE_NAME [TARGET_CHILD_ROLE] [--before|--after]`
- `tfe-code move-role SOURCE_ROLE DEST_PARENT_ROLE [TARGET_CHILD_ROLE] [--before|--after]`
- `tfe-code delete-role ROLE_ID`

Structural operations update AST role relations, adjust indentation and container templates, and re-render the affected source files atomically.

## Token Economy Telemetry (`tfe-code stats`)

To inspect token savings achieved by role-based operations vs raw whole-file baselines:
```bash
tfe-code stats [--json] [--reset]
```
Outputs total calls, baseline bytes/tokens, emitted bytes/tokens, and overall savings percentage broken down by command (`apply`, `context`).

## JSON `apply` Alternative and `prepare-batch`

Besides the compact `#@ role [v:HASH]` patch format shown in `SKILL.md`,
`tfe-code apply` accepts JSON on stdin (`tfe-code apply --help` prints the full
schema):

```json
{
  "edits": [
    {
      "role": "service.OrderService.create",
      "expected_version": "a1b2c3d4e5f6",
      "replace": [
        {"old": "timeout: int = 10", "new": "timeout: int = 30"}
      ]
    }
  ]
}
```

Each entry uses either `"old"`/`"new"` or `"replace": [{"old": ..., "new": ...}]`
(mutually exclusive), or `"drop": true` with `apply --amend`. `expected_version`
accepts the full 64-hex SHA-256 or a unique `>=8`-hex prefix; `role` accepts the
full role ID or a unique dotted suffix. `tfe-code prepare-batch [QUERY...] [--file FILE]...`
emits a pre-populated JSON batch template when programmatic JSON editing is needed.

## Bulk Refactors and Codemods

For a mechanical edit repeated across many roles (colour literals, a renamed
constant, a changed call shape), do not hand-build one `#@` fragment per site.
`replace` does the mechanical part, then hands the batch to the same atomic
`apply` path:

```bash
# 1. Review: no writes; the unified diff goes to stderr and the JSON receipt
#    (roles, replacements, changed, dry_run) to stdout.
tfe-code replace '"#[0-9A-Fa-f]{6}"' --with 'Theme.panelBackground' \
  --file src/Panel.qml --dry-run --diff

# 2. Land it, with the check inside the same lock.
tfe-code replace '"#[0-9A-Fa-f]{6}"' --with 'Theme.panelBackground' \
  --file src/Panel.qml --check 'bash check.sh'
```

`PATTERN` is a RE2 expression and `--with` is an RE2 rewrite (`\1` inserts a
capture group). Select roles with literal `QUERY` terms (id or text), repeatable
`--file`, `--prefix`, or `--all` (exclusive with the filters). The filters are
intersected.

How it stays safe:

- each match is widened to the smallest unique line window, so a repeated token
  inside one role still satisfies apply's exactly-once contract; overlapping
  windows are merged into one fragment;
- matches inside `{{child}}` role references are skipped, and a rewrite that
  would add or remove such a token is rejected;
- the whole batch is version-guarded and atomic: one stale role rolls back every
  file, and `--check` runs while the lock is held;
- `--diff` also works on a real run, printing the reviewed diff before the
  batch lands.

For a rename, first see the call sites: `tfe-code context OLD_NAME --callers`
appends one-line references from other roles, and `tfe-code search OLD_NAME
--ids --regex` is the compact list. Pass the same query to `replace` so only
those roles are edited. Renaming a *role id* is structural, not textual: use
`tfe-code move-role ROLE NEW_NAME` (it updates the parent's `{{...}}` reference);
`replace` deliberately never rewrites those tokens.

When the replacement needs real logic (look a value up, generate a name), use
`prepare-batch` as the escape hatch. It emits the current role, version and full
dedented text; fill `new` in that JSON and pipe it to `apply`:

```bash
tfe-code prepare-batch 'QColor(' --file src/Panel.qml > batch.json
python3 - batch.json > patched.json <<'PY'
import json, re, sys
payload = json.load(open(sys.argv[1]))
pattern = re.compile(r'QColor\("#[0-9A-Fa-f]{6}"\)')
edits = []
for edit in payload["edits"]:
    new = pattern.sub("Theme.panel", edit["old"])
    if new != edit["old"]:
        edit["new"] = new
        edits.append(edit)
print(json.dumps({"edits": edits}))
PY
tfe-code apply --check 'bash check.sh' < patched.json
```

Do not bypass the CLI by rewriting a managed file directly: the source hash no
longer matches the index, and the next `show`/`apply` stops with "run sync".
If you must edit outside, run `tfe-code sync` and read the roles again.

## Cheap Role Versions

An edit header needs a version, not a body. Use the cheapest call that returns
one:

```bash
tfe-code show src/Panel.qml.panelBackground --ids   # #@ role [v:HASH] only
tfe-code context panelBackground --headings-only    # same headers for a selection
tfe-code show ROLE --json                           # full 64-hex + text, when needed
tfe-code prepare-batch QUERY --file FILE            # role + version + text per match
```

`context` prints 12-char prefixes and `show --json` the full hash; `apply`
accepts either (any unique `>=8`-hex prefix). `context --file FILE` with no
query returns the whole role tree of that file, which is the one-call way to
assemble a patch for it; add `--headings-only` to get just the targets.

## Dry Runs, Diffs and Check Commands

`apply --dry-run` and `replace --dry-run` run the same version, fragment and
syntax validation as the real batch, render the files, and stop before writing.
The receipt contains `"dry_run": true`; `--diff` prints a unified diff
(`--- a/path`, `@@`, `-`/`+`) on stderr and works with or without `--dry-run`.
A dry run pairs with a real run: versions do not change when nothing is written.
`--dry-run` cannot be combined with `--check`, because the check would inspect
the unmodified sources.

Checks run under `bash -o pipefail` when bash is available, falling back to
`sh -c`, so a failing stage in a pipeline fails the check instead of being
hidden by `tail`. Still avoid `|| true`, `; true` and a swallowed stderr: the
portable and explicit form is a script with `set -euo pipefail` (on Windows,
check `errorlevel`). Never check with `build | tail -5`.

## QML Literals to a C++ Singleton

QML roles are property-level, so a literal replacement leaves each property
intact; the missing half is making the value available to QML.

1. Add the C++ type in its own role (or a header/class role), with a `Q_PROPERTY`
   per token:
   ```cpp
   class Theme : public QObject {
     Q_OBJECT
     QML_ELEMENT
     QML_SINGLETON
     Q_PROPERTY(QColor panelBackground READ panelBackground CONSTANT)
    public:
     QColor panelBackground() const { return QColor(0x10, 0x18, 0x20); }
   };
   ```
   With `qt_add_qml_module` the `QML_ELEMENT`/`QML_SINGLETON` macros are enough.
   Without a QML module, register procedurally instead:
   ```cpp
   // allocate before the engine so the singleton outlives it
   Theme theme;
   QQmlEngine engine;
   qmlRegisterSingletonInstance("Theme", 1, 0, "Theme", &theme);
   ```
   `qmlRegisterSingletonInstance` requires that the instance outlive the QML
   engine and share its thread affinity; it cannot be mixed with a module whose
   other types are registered by `qt_add_qml_module`.
2. Replace the literals in the QML roles with `Theme.panelBackground`. Match the
   surrounding quotes in PATTERN (`'"#[0-9A-Fa-f]{6}"'`) so the result is a
   binding, not a string; then add `import Theme 1.0` to the QML
   file role (the `.file` role holds the imports; `context --file src/Panel.qml
   --headings-only` shows its target).
3. Verify with the real build (`apply --check 'cmake --build build'`) and, when
   available, the QML test runner. Read the QML files back with
   `tfe-code context --file src/Panel.qml` to assemble the final patch.

## ObjectBox Index Diagnostics

The ObjectBox store at `.tfe-code/db` is the working index; `.tfe-code/project.json`
is its recovery mirror. Inspect the mode, the store size, role/file counts and
whether the database still matches the mirror:

```bash
tfe-code index          # human summary
tfe-code index --json   # {mode,path,roles,files,bytes,store_present,store_matches_mirror}
tfe-code index --rebuild
```

A stale or unreadable store is not fatal: reads serve the mirror and the next
write republishes the database, so `store_matches_mirror: false` usually just
means "the next write will fix it". `--rebuild` does it immediately; in JSON
mode (`mode: "json"`) `project.json` is authoritative, so `--rebuild` is a usage
error. `stats` reports the active mode with the token telemetry; `index` reports
health. Interruption recovery rebuilds the store from the mirror; it is not a
byte-level restore of the database.

## Interruption Recovery

If a process is interrupted mid-commit, `.tfe-code/transaction.json` restores
the pre-batch managed files automatically on the next valid `tfe-code` command
under `.tfe-code/lock`. Check commands must not invoke `tfe-code` (they would
contend for the workspace lock). Recovery covers process interruption, not OS
crash/power loss or external side effects of check commands; in ObjectBox mode,
interruption recovery rebuilds the store from the `project.json` mirror.
