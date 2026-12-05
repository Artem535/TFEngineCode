---
name: tfengine-code
description: Read and edit named roles with tfe-code. Use for multi-language workspaces (Python, C/C++, TypeScript, JavaScript, QML, XML, Rust, Go) with .tfe-code, explicit-template workspaces with .roles/store.json, or when the user requests this workflow.
---

# TFEngine Code

- `.tfe-code/` present → follow **Imported workspace** below (use native MCP tools `tfe_context`, `tfe_apply`, `tfe_search`, `tfe_outline`, `tfe_show`, `tfe_ls`, `tfe_prepare_batch`, `tfe_import`, `tfe_sync`, and the structural `tfe_add_role` / `tfe_move_role` / `tfe_delete_role` / `tfe_stats` if connected via `tfe-code serve --mcp`, or the `tfe-code` CLI).
- When a command's flags are unclear, run `tfe-code help COMMAND` (or `tfe-code COMMAND --help`). It prints usage, arguments, option defaults, examples and exit codes, so do not guess flags or maintain a private option list.
- Supported languages: **Python** (`.py`), **C/C++** (`.cc`, `.cpp`, `.cxx`, `.c`, `.h`, `.hpp`), **TypeScript/JavaScript** (`.ts`, `.tsx`, `.js`, `.jsx`), **QML** (`.qml`), **XML** (`.xml`), **Rust** (`.rs`), and **Go** (`.go`).
- `.roles/store.json` present → read `legacy-templates.md` in this folder instead.
- First-time `import`/`.tfe-codeignore`, real-time `watch`, external `sync`, JSON `apply` schema, telemetry `stats`, or crash recovery → read `workspace-admin.md` in this folder.

## Imported workspace (`.tfe-code`)

Use the `tfe-code` launcher from the workspace root. If `tfe-code` is not installed:
```bash
curl -fsSL https://raw.githubusercontent.com/Artem535/TFEngineCode/main/install.sh | sh
export PATH="$HOME/.local/bin:$PATH"
```
Never store state in `/tmp` across commands; pipe via heredocs or keep files inside the workspace.

1. **Read selective context in one call.** Queries are case-sensitive literal substrings of role IDs or code. Fetch all relevant roles at once with `context` (or MCP tool `tfe_context`):
   ```bash
   tfe-code context 'class Order' 'def create_order' [--file src/pkg/orders.py] [--references]
   ```
   If paths or symbol names are unknown, run `tfe-code ls [PATH_OR_PREFIX]` or `tfe-code search TERM --ids` (or MCP tool `tfe_search` with `ids_only: true`) first, then `context`. Use `--references` (or `--callers`) to append one-line calling references across the project for matched symbols without an extra search step. Do not read one file per turn or run `outline` across the whole project.
   Before an edit, get only the hashes with `tfe-code show ROLE... --ids` or `tfe-code context QUERY --headings-only` (both print `#@ role [v:HASH]` without bodies). `show ROLE --json` still returns the full 64-hex version plus text when the body is needed.

2. **Apply all edits and verify in one compact batch.** `context` prints `#@ role [v:HASH]` headers and **dedented** role text. Copy `old` lines verbatim from `context` — send short unique fragments, never whole role bodies. Edit leaf roles for functions/methods, class roles only for class headers/fields, and `.file` roles only for module imports/constants/includes. Repeat `<<< ... === ... >>>` under one `#@` header when one role needs multiple replacements (never repeat the same `#@` role twice), via `tfe-code apply` or MCP tool `tfe_apply`:
   ```bash
   tfe-code apply --check 'bash check.sh' <<'PATCH'
   #@ orders.file [v:a1b2c3d4e5f6]
   <<<
   from dataclasses import dataclass
   ===
   from dataclasses import dataclass
   from typing import Literal
   >>>

   #@ service.OrderService.create [v:9f8e7d6c5b4a]
   <<<
   def create(self, item: str) -> Order:
   ===
   def create(self, item: str, priority: str = "normal") -> Order:
   >>>
   <<<
       return Order(item=item)
   ===
       return Order(item=item, priority=priority)
   >>>
   PATCH
   ```
   To perform structural modifications without manual file editing, use native structural operations (MCP equivalents take the same anchors as `target_child_role` plus `before` / `after_role`):
   - `tfe-code add-role PARENT_ROLE NEW_ROLE_NAME [TARGET_CHILD_ROLE] [--before|--after]`
   - `tfe-code move-role SOURCE_ROLE DEST_PARENT_ROLE [TARGET_CHILD_ROLE] [--before|--after]`
   - `tfe-code delete-role ROLE_ID`
   To add a brand-new source file, write it in the workspace and run `tfe-code import PATH` (or MCP tool `tfe_import`). The default receipt is a short summary; add `--json` only when you need the machine `changed`/`degraded` lists.
   For a mechanical edit across many roles (colour literals, renames, a repeated token), use `tfe-code replace PATTERN --with REWRITE` instead of hand-building fragments: it builds the unique fragments itself, is atomic and version-guarded, and `--dry-run --diff` shows the change first. See `workspace-admin.md` (Bulk refactors). Before a risky batch, `apply --dry-run --diff` writes nothing and prints the diff on stderr.

3. **Amend on failure; stop once verified.** A failed `apply` rolls back managed files, reports all role errors with target aliases and `[v:...]` hashes, and saves the draft in `.tfe-code/last_failed_batch.json`. Fix only the broken role(s) with `tfe-code apply --amend --check 'bash check.sh' <<'PATCH'` (use `#@ role [drop]` to drop a staged role) instead of re-sending unchanged roles. A passing `apply --check` has already run the check — report immediately without re-running it. Checks run under `bash -o pipefail` when available (fallback `sh`), but `|| true` and `;` still hide a failure: put the check in a script with `set -euo pipefail`, never `build | tail`. After external edits run `tfe-code sync`; after adding files run `tfe-code import`; then inspect the `degraded` list. Inspect token savings with `tfe-code stats` and index health with `tfe-code index`. Do not modify tools or verification scripts.
