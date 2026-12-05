// Mechanical replacement across roles: a colour-literal codemod is the case that
// made hand-built apply fragments impractical. The suite pins down unique
// fragments for repeated tokens, placeholder safety, dry runs that write nothing,
// cheap header reads, and index diagnostics.
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#include "workspace.h"

namespace fs = std::filesystem;

void Write(const fs::path& path, const std::string& text) {
  fs::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary) << text;
}

std::string Read(const fs::path& path) {
  std::ifstream stream(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(stream), {}};
}

void Expect(bool condition, const std::string& message) {
  if (!condition) throw std::runtime_error(message);
}

int main() {
  const fs::path root = fs::temp_directory_path() / "tfe-code-codemod-test";
  fs::remove_all(root);
  Write(root / "app.py",
        "BACKGROUND = \"#101820\"\n"
        "FOREGROUND = \"#F2AA4C\"\n\n\n"
        "def paint():\n"
        "    return \"#101820\"\n\n\n"
        "def repaint():\n"
        "    return \"#101820\"\n");

  tfe::code::Workspace workspace(root);
  workspace.Import({"app.py"});
  const std::string source_before = Read(root / "app.py");
  const std::string version_before = workspace.LoadProject().blocks.at("app.paint").version;

  // Cheap headers: a version without a body, for both exact ids and suffixes.
  const std::string headers = workspace.ShowHeaders({"app.paint"});
  Expect(headers.find("#@ app.paint [v:") != std::string::npos, "show headers lacks the header");
  Expect(headers.find(version_before.substr(0, 12)) != std::string::npos,
         "show headers lacks the version prefix");
  Expect(headers.find("return") == std::string::npos, "show headers leaked a role body");

  const std::string headings = workspace.Context({"paint"}, {}, false, true);
  Expect(headings.find("#@") != std::string::npos, "headings-only context is empty");
  Expect(headings.find("return \"#101820\"") == std::string::npos,
         "headings-only context leaked a role body");

  // Dry run: same validation, no writes, and a reviewable diff.
  tfe::code::RoleEdit preview_edit;
  preview_edit.role = "app.paint";
  preview_edit.expected_version = version_before;
  preview_edit.old = "return \"#101820\"";
  preview_edit.new_text = "return \"#000000\"";
  std::string preview_diff;
  const auto preview =
      workspace.Apply({preview_edit}, std::nullopt, false, true, &preview_diff);
  Expect(preview.dry_run, "preview is not marked as a dry run");
  Expect(preview.changed == std::vector<std::string>{"app.py"}, "preview changed set is wrong");
  Expect(preview_diff.find("-    return \"#101820\"") != std::string::npos,
         "preview diff lost the removed line");
  Expect(preview_diff.find("+    return \"#000000\"") != std::string::npos,
         "preview diff lost the added line");
  Expect(Read(root / "app.py") == source_before, "dry run modified the source");
  Expect(workspace.LoadProject().blocks.at("app.paint").version == version_before,
         "dry run modified the role tree");

  // The codemod itself: three occurrences in three roles, replaced atomically.
  const auto replaced =
      workspace.Replace("#101820", "THEME", {}, {}, "", true, std::nullopt, false, true);
  Expect(replaced.roles == 3, "expected three edited roles, got " +
                                 std::to_string(replaced.roles));
  Expect(replaced.replacements == 3, "expected three replacements, got " +
                                         std::to_string(replaced.replacements));
  Expect(replaced.apply.changed == std::vector<std::string>{"app.py"},
         "codemod did not report the changed file");
  const std::string source_after = Read(root / "app.py");
  Expect(source_after.find("#101820") == std::string::npos, "codemod left the old literal");
  Expect(source_after.find("BACKGROUND = \"THEME\"") != std::string::npos,
         "codemod missed the module constant");
  Expect(source_after.find("return \"THEME\"") != std::string::npos,
         "codemod missed a function body");
  Expect(replaced.diff.find("-#101820") == std::string::npos, "diff kept whole-line removals");
  Expect(replaced.diff.find("-BACKGROUND = \"#101820\"") != std::string::npos,
         "diff lacks the removed constant line");

  // Two matches on separate lines of one role: windows must stay unique and both
  // must land, which a plain old/new pair could not express.
  Write(root / "twice.py", "def twin():\n    a = \"#101820\"\n    b = \"#101820\"\n");
  workspace.Import({"twice.py"});
  const auto twins =
      workspace.Replace("#101820", "THEME", {"twice.twin"}, {}, "", false, std::nullopt, false,
                        false);
  Expect(twins.roles == 1 && twins.replacements == 2, "repeated literals were not both replaced");
  const std::string twice_after = Read(root / "twice.py");
  Expect(twice_after.find("\"THEME\"") != std::string::npos, "repeated replacement is missing");
  Expect(twice_after.find("#101820") == std::string::npos, "repeated replacement left a match");

  // Two matches on the same line merge into one fragment and both change.
  Write(root / "pair.py", "def pair():\n    return \"#101820\" + \"#101820\"\n");
  workspace.Import({"pair.py"});
  const auto pair = workspace.Replace("#101820", "THEME", {"pair.pair"}, {}, "", false,
                                      std::nullopt, false, false);
  Expect(pair.replacements == 2, "same-line matches were not both replaced");
  Expect(Read(root / "pair.py").find("\"THEME\" + \"THEME\"") != std::string::npos,
         "same-line replacement is wrong");

  // Role references are the tree, not source: rewriting one is refused.
  Write(root / "outer.py",
        "def outer():\n    def helper():\n        return 1\n    return helper()\n");
  workspace.Import({"outer.py"});
  bool reference_rejected = false;
  try {
    (void)workspace.Replace("outer\\.helper", "renamed", {"outer.outer"}, {}, "", false,
                            std::nullopt, false, false);
  } catch (const std::exception& error) {
    reference_rejected = std::string(error.what()).find("matched no roles") != std::string::npos;
  }
  Expect(reference_rejected, "a match inside a role reference must not produce an edit");

  // A pipeline in the check command must not hide a failing stage behind the
  // status of `tail`. bash's pipefail makes `false | tail -1` exit 1; the sh
  // fallback cannot, so the assertion is limited to systems with bash.
  // Import the extra file on every platform so the index count below stays
  // stable; only the pipefail assertion is POSIX/bash specific.
  Write(root / "checked.py", "def value():\n    return 1\n");
  workspace.Import({"checked.py"});
  if (fs::exists("/bin/bash")) {
    tfe::code::RoleEdit checked_edit;
    checked_edit.role = "checked.value";
    checked_edit.expected_version = workspace.LoadProject().blocks.at("checked.value").version;
    checked_edit.old = "return 1";
    checked_edit.new_text = "return 2";
    bool check_failed = false;
    try {
      (void)workspace.Apply({checked_edit}, std::string("false | tail -1"));
    } catch (const std::exception& error) {
      check_failed = std::string(error.what()).find("Check failed") != std::string::npos;
    }
    Expect(check_failed, "a piped check hid a failing stage");
    Expect(Read(root / "checked.py").find("return 1") != std::string::npos,
           "a failed piped check did not roll the batch back");
  }

  // Index diagnostics: JSON mode is authoritative and has nothing to rebuild.
  const auto index = workspace.InspectIndex();
  Expect(index.mode == "json", "index mode is not json in a default workspace");
  Expect(index.files == 5, "index counted the wrong number of files");
  Expect(index.roles > index.files, "index counted no roles");
  Expect(index.store_present && index.store_matches_mirror, "json index reported unhealthy");
  bool rebuild_rejected = false;
  try {
    (void)workspace.RebuildIndex();
  } catch (const std::exception& error) {
    rebuild_rejected = std::string(error.what()).find("nothing to rebuild") != std::string::npos;
  }
  Expect(rebuild_rejected, "rebuilding a json index must be a usage error");

  fs::remove_all(root);
  std::cout << "codemod_core tests passed\n";
  return 0;
}
