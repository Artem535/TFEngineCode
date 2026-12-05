import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "src"))
from tfengine_code import cli


class Documents(unittest.TestCase):
    def test_multiple_sections_and_indentation(self):
        roles, files = cli.parse_doc("#@ sample.file [file: sample.py]\n    {{sample.body}}\n#@ sample.body\nreturn 1\n")
        self.assertEqual(files, {"sample.py": "sample.file"})
        self.assertIn("    {{sample.body}}", roles["sample.file"])

    def test_no_task_specific_search_hint(self):
        self.assertNotIn("# Hint", (ROOT / "src/tfengine_code/cli.py").read_text())

    def test_output_paths(self):
        for name in ["../escape.py", "/tmp/escape.py", "a/../../x.py"]:
            with self.subTest(name=name), self.assertRaises(ValueError):
                cli.validate_path(name)
        cli.validate_path("package/module.py")

    def test_homebrew_formula_generator(self):
        script = ROOT / "scripts/generate_homebrew_formula.py"
        if not script.exists():
            self.skipTest("scripts/ not copied into isolated test workspace")
        with tempfile.TemporaryDirectory() as tmp:
            out_rb = Path(tmp) / "tfe-code.rb"
            sha_a = "a" * 64
            sha_b = "b" * 64
            sha_c = "c" * 64
            res = subprocess.run(
                [
                    sys.executable,
                    str(script),
                    "--version",
                    "v0.2.2",
                    "--sha-linux-x86-64",
                    sha_a,
                    "--sha-linux-aarch64",
                    sha_b,
                    "--sha-macos-aarch64",
                    sha_c,
                    "--output",
                    str(out_rb),
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, res.stderr)
            content = out_rb.read_text(encoding="utf-8")
            self.assertIn("class TfeCode < Formula", content)
            self.assertIn('version "0.2.2"', content)
            self.assertIn(sha_a, content)
            self.assertIn(sha_b, content)
            self.assertIn(sha_c, content)
            self.assertIn('bin.install_symlink libexec/"tfe-code"', content)


class Workspace(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.cwd = Path(self.temp.name)
        self.env = dict(os.environ, PYTHONPATH=str(ROOT / "src"))
        self.call("init")

    def tearDown(self):
        self.temp.cleanup()

    def call(self, *args, text=None):
        return subprocess.run([sys.executable, "-m", "tfengine_code", *args], input=text,
                              text=True, capture_output=True, cwd=self.cwd, env=self.env)

    @unittest.skipUnless(os.environ.get("TFE_CODE_RENDERER"), "native renderer not configured")
    def test_double_brace_literal(self):
        result = self.call("apply", text='#@ literal.file [file: literal.py]\ns = "{{1, 2}}"\n')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('{{1, 2}}', (self.cwd / "out/literal.py").read_text())

    @unittest.skipUnless(os.environ.get("TFE_CODE_RENDERER"), "native renderer not configured")
    def test_parent_preserves_non_role_braces(self):
        result = self.call("apply", text='#@ a.file [file: a.py]\ns = "{{value}}"\n{{a.body}}\n#@ a.body\nx = 1\n')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('{{value}}', (self.cwd / "out/a.py").read_text())

    @unittest.skipUnless(os.environ.get("TFE_CODE_RENDERER"), "native renderer not configured")
    def test_nested_scope_and_indentation(self):
        result = self.call("apply", text='#@ nested.file [file: nested.py]\ndef outer():\n    {{nested.body}}\n#@ nested.body\nx = 7\ndef inner():\n    return x\nreturn inner()\n')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        run = subprocess.check_output([sys.executable, '-c', 'exec(open("out/nested.py").read()); print(outer())'], cwd=self.cwd, text=True)
        self.assertEqual(run.strip(), '7')

    @unittest.skipUnless(os.environ.get("TFE_CODE_RENDERER"), "native renderer not configured")
    def test_missing_role_returns_error(self):
        result = self.call("apply", text='#@ missing.file [file: missing.py]\n{{missing.body}}\n')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('missing roles', result.stdout)

    def test_init_does_not_overwrite(self):
        before = (self.cwd / ".roles/store.json").read_bytes()
        self.assertNotEqual(self.call("init").returncode, 0)
        self.assertEqual(before, (self.cwd / ".roles/store.json").read_bytes())

    def test_invalid_mapping_is_not_saved(self):
        before = (self.cwd / ".roles/store.json").read_bytes()
        result = self.call("apply", text="#@ a.file [file: ../escape.py]\nx = 1\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(before, (self.cwd / ".roles/store.json").read_bytes())

    def test_put_parses_multiline_document(self):
        result = self.call("put", "demo.file", text="#@ demo.file [file: demo.py]\n{{demo.body}}\n#@ demo.body\\nx = 1\\n".replace("\\n", "\n"))
        store = json.loads((self.cwd / ".roles/store.json").read_text())
        self.assertEqual(set(store["blocks"]), {"demo.file", "demo.body"})
        self.assertNotIn("#@", store["blocks"]["demo.file"]["text"])

    @unittest.skipUnless(os.environ.get("TFE_CODE_RENDERER"), "native renderer not configured")
    def test_native_example_and_patch(self):
        result = self.call("apply", text=(ROOT / "examples/hello/roles.txt").read_text())
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        out = self.cwd / "out/hello.py"
        self.assertEqual(subprocess.check_output([sys.executable, str(out)], text=True).strip(), "Hello, world!")
        result = self.call("apply", text='#@ hello.greet\ndef greet(name):\n    return f"Welcome, {name}!"\n')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(subprocess.check_output([sys.executable, str(out)], text=True).strip(), "Welcome, world!")
        self.assertNotIn("# Hint", self.call("who", "hello.", "greet").stdout)

    @unittest.skipUnless(os.environ.get("TFE_CODE_RENDERER"), "native renderer not configured")
    def test_syntax_failure_returns_error(self):
        result = self.call("apply", text="#@ bad.file [file: bad.py]\ndef broken(\n")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("DOES NOT COMPILE", result.stdout)


@unittest.skipUnless(os.environ.get("TFE_CODE_NATIVE"), "native workspace CLI not configured")
class NativeImportedWorkspace(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.cwd = Path(self.temp.name)
        self.binary = Path(os.environ["TFE_CODE_NATIVE"]).resolve()

    def tearDown(self):
        self.temp.cleanup()

    def call(self, *args, text=None, cwd=None):
        return subprocess.run([self.binary, *args], input=text, text=True,
                              capture_output=True, cwd=cwd or self.cwd)

    def show(self, role, cwd=None):
        result = self.call("show", role, "--json", cwd=cwd)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return json.loads(result.stdout)[role]

    def apply(self, role, old, new, *extra, cwd=None):
        current = self.show(role, cwd=cwd)
        payload = json.dumps({"edits": [{"role": role, "expected_version": current["version"],
                                        "old": old, "new": new}]})
        return self.call("apply", *extra, text=payload, cwd=cwd)

    def test_real_package_fresh_process_apply_check_and_sync(self):
        shutil.copytree(ROOT / "src", self.cwd / "src")
        shutil.copytree(ROOT / "tests", self.cwd / "tests")
        files = [str(path.relative_to(self.cwd)) for path in (self.cwd / "src").rglob("*.py")]
        result = self.call("import", *files)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        outline = self.call("outline", "src/tfengine_code/cli.py", "--depth", "1")
        self.assertIn("src.tfengine_code.cli.main", outline.stdout)
        command = ("env -u TFE_CODE_NATIVE -u TFE_CODE_RENDERER PYTHONPATH=src "
                   f"{sys.executable} -m unittest discover -s tests -v")
        first = self.apply("src.tfengine_code.cli.validate_path", "file paths must stay inside out/",
                           "managed paths stay inside workspace", "--check", command)
        self.assertEqual(first.returncode, 0, first.stdout + first.stderr)
        second = self.apply("src.tfengine_code.cli.normalize_prefix", "p = raw_prefix.strip().rstrip('.')",
                            "p = raw_prefix.strip()\n    p = p.rstrip('.')", "--check", command)
        self.assertEqual(second.returncode, 0, second.stdout + second.stderr)
        source = self.cwd / "src/tfengine_code/cli.py"
        source.write_text(source.read_text() + "\n\ndef external_sync():\n    return 42\n")
        stale = self.call("show", "src.tfengine_code.cli.external_sync", "--json")
        self.assertNotEqual(stale.returncode, 0)
        self.assertIn("sync", stale.stderr)
        self.assertEqual(self.call("sync").returncode, 0)
        self.assertIn("return 42", self.show("src.tfengine_code.cli.external_sync")["text"])
        changed = self.apply("src.tfengine_code.cli.external_sync", "return 42", "return 43",
                             "--check", command)
        self.assertEqual(changed.returncode, 0, changed.stdout + changed.stderr)

    def test_failed_unittest_rolls_back_every_file(self):
        (self.cwd / "sample.py").write_text("def value():\n    return 1\n")
        (self.cwd / "test_sample.py").write_text(
            "import unittest\nfrom sample import value\n"
            "class Sample(unittest.TestCase):\n    def test_value(self):\n        self.assertEqual(value(), 1)\n")
        self.assertEqual(self.call("import", "sample.py", "test_sample.py").returncode, 0)
        managed = [self.cwd / "sample.py", self.cwd / "test_sample.py",
                   self.cwd / ".tfe-code/project.json", self.cwd / ".tfe-code/state.json"]
        before = {path: path.read_bytes() for path in managed}
        result = self.apply("sample.value", "return 1", "return 2", "--check",
                            f"{sys.executable} -m unittest -v")
        self.assertNotEqual(result.returncode, 0)
        after = {path: path.read_bytes() for path in managed}
        self.assertEqual(after, before)
        checked = self.apply("sample.value", "return 1", "return 1", "--check", "printf check-noise")
        self.assertEqual(checked.returncode, 0, checked.stdout + checked.stderr)
        self.assertTrue(json.loads(checked.stdout)["checked"])
        self.assertIn("check-noise", checked.stderr)

    def test_sync_deleted_managed_file(self):
        (self.cwd / "keep.py").write_text("def kept():\n    return 1\n")
        (self.cwd / "deleted.py").write_text("def gone():\n    return 2\n")
        imported = self.call("import", "keep.py", "deleted.py")
        self.assertEqual(imported.returncode, 0, imported.stdout + imported.stderr)
        (self.cwd / "deleted.py").unlink()
        stale = self.call("show", "deleted.gone", "--json")
        self.assertNotEqual(stale.returncode, 0)
        self.assertIn("run sync", stale.stderr)
        synced = self.call("sync")
        self.assertEqual(synced.returncode, 0, synced.stdout + synced.stderr)
        self.assertEqual(json.loads(synced.stdout)["changed"], ["deleted.py"])
        rendered = json.loads(self.call("render").stdout)
        self.assertEqual(set(rendered), {"keep.py"})
        self.assertNotIn("deleted.gone", self.call("outline").stdout)
        repeated = self.call("sync")
        self.assertEqual(repeated.returncode, 0, repeated.stdout + repeated.stderr)
        self.assertEqual(json.loads(repeated.stdout)["changed"], [])

    def test_sync_deleted_source_index_conflict(self):
        (self.cwd / "deleted.py").write_text("def gone():\n    return 2\n")
        self.assertEqual(self.call("import", "deleted.py").returncode, 0)
        project = self.cwd / ".tfe-code/project.json"
        project.write_bytes(project.read_bytes() + b"\n")
        before = project.read_bytes()
        (self.cwd / "deleted.py").unlink()
        conflict = self.call("sync")
        self.assertNotEqual(conflict.returncode, 0)
        self.assertIn("Both project and source changed", conflict.stderr)
        self.assertEqual(project.read_bytes(), before)

    def test_sync_exact_rename(self):
        source = "def moved():\n    return 'same bytes'\n"
        (self.cwd / "old.py").write_text(source)
        self.assertEqual(self.call("import", "old.py").returncode, 0)
        (self.cwd / "old.py").rename(self.cwd / "new.py")
        synced = self.call("sync")
        self.assertEqual(synced.returncode, 0, synced.stdout + synced.stderr)
        self.assertEqual(json.loads(synced.stdout)["changed"], ["new.py", "old.py"])
        self.assertEqual(self.show("new.moved")["text"], "def moved():\n    return 'same bytes'")
        old = self.call("show", "old.moved", "--json")
        self.assertNotEqual(old.returncode, 0)
        self.assertIn("new.moved", self.call("outline").stdout)
        self.assertNotIn("old.moved", self.call("outline").stdout)
        rendered = self.call("render")
        self.assertEqual(rendered.returncode, 0, rendered.stdout + rendered.stderr)
        self.assertEqual(json.loads(rendered.stdout), {"new.py": source})
        self.assertEqual((self.cwd / "new.py").read_text(), source)

    def test_sync_ambiguous_rename_recovery(self):
        source = "def moved():\n    return 'same bytes'\n"
        (self.cwd / "old.py").write_text(source)
        self.assertEqual(self.call("import", "old.py").returncode, 0)
        (self.cwd / "old.py").rename(self.cwd / "new.py")
        shutil.copy2(self.cwd / "new.py", self.cwd / "duplicate.py")
        ambiguous = self.call("sync")
        self.assertNotEqual(ambiguous.returncode, 0)
        self.assertIn("Ambiguous rename", ambiguous.stderr)
        (self.cwd / "duplicate.py").rename(self.cwd / "duplicate.txt")
        recovered = self.call("sync")
        self.assertEqual(recovered.returncode, 0, recovered.stdout + recovered.stderr)
        self.assertEqual(json.loads(recovered.stdout)["changed"], ["new.py", "old.py"])
        self.assertEqual(json.loads(self.call("render").stdout), {"new.py": source})

    def test_interrupted_apply_recovers_on_next_command(self):
        source_a = "def one():\n    return 1\n"
        source_b = "def two():\n    return 2\n"
        (self.cwd / "a.py").write_text(source_a)
        (self.cwd / "b.py").write_text(source_b)
        imported = self.call("import", "a.py", "b.py")
        self.assertEqual(imported.returncode, 0, imported.stdout + imported.stderr)
        first = self.show("a.one")
        second = self.show("b.two")
        payload = json.dumps({"edits": [
            {"role": "a.one", "expected_version": first["version"],
             "old": "return 1", "new": "return 10"},
            {"role": "b.two", "expected_version": second["version"],
             "old": "return 2", "new": "return 20"}]})
        env = dict(os.environ, TFE_CODE_TEST_CRASH_AFTER=str(self.cwd / "a.py"))
        crashed = subprocess.run([self.binary, "apply"], input=payload, text=True,
                                 capture_output=True, cwd=self.cwd, env=env)
        self.assertEqual(crashed.returncode, 90, crashed.stdout + crashed.stderr)
        journal = self.cwd / ".tfe-code/transaction.json"
        self.assertTrue(journal.exists())
        self.assertIn("return 10", (self.cwd / "a.py").read_text())
        recovered = self.show("a.one")
        self.assertEqual((recovered["version"], recovered["text"]),
                         (first["version"], first["text"]))
        self.assertEqual((self.cwd / "a.py").read_text(), source_a)
        self.assertEqual((self.cwd / "b.py").read_text(), source_b)
        self.assertFalse(journal.exists())
        retried = self.call("apply", text=payload)
        self.assertEqual(retried.returncode, 0, retried.stdout + retried.stderr)
        self.assertEqual(json.loads(retried.stdout)["changed"], ["a.py", "b.py"])

    def test_source_line_ranges_follow_apply_and_sync(self):
        (self.cwd / "sample.py").write_text(
            "def first():\n    return 1\n\ndef second():\n    return 2\n")
        imported = self.call("import", "sample.py")
        self.assertEqual(imported.returncode, 0, imported.stdout + imported.stderr)
        outline = self.call("outline", "sample.py", "--depth", "1")
        self.assertIn("sample.first (2 lines; source 1-2)", outline.stdout)
        self.assertIn("sample.second (2 lines; source 4-5)", outline.stdout)
        first = self.show("sample.first")
        self.assertEqual(first["source_start_line"], 1)
        self.assertEqual(first["source_end_line"], 2)
        self.assertIn("[lines: 1-2]", self.call("show", "sample.first").stdout)
        applied = self.apply("sample.first", "return 1", "if True:\n        return 2",
                             "--check", f"{sys.executable} -m py_compile sample.py")
        self.assertEqual(applied.returncode, 0, applied.stdout + applied.stderr)
        self.assertEqual(self.show("sample.first")["source_end_line"], 3)
        second = self.show("sample.second")
        self.assertEqual((second["source_start_line"], second["source_end_line"]), (5, 6))
        source = self.cwd / "sample.py"
        source.write_text(source.read_text().replace("def second():", "\n\ndef second():"))
        synced = self.call("sync")
        self.assertEqual(synced.returncode, 0, synced.stdout + synced.stderr)
        self.assertEqual(self.show("sample.first")["source_end_line"], 3)
        second = self.show("sample.second")
        self.assertEqual((second["source_start_line"], second["source_end_line"]), (7, 8))

    def test_recursive_directory_import(self):
        (self.cwd / "pkg").mkdir()
        (self.cwd / "pkg/a.py").write_text("def first():\n    return 'first needle'\n")
        (self.cwd / "pkg/b.py").write_text("def second():\n    return 'second needle'\n")
        (self.cwd / "pkg/notes.txt").write_text("not Python\n")
        for directory in (".venv", "build"):
            (self.cwd / directory).mkdir()
            (self.cwd / directory / "skipped.py").write_text("def skipped():\n    pass\n")
        (self.cwd / "empty").mkdir()
        result = self.call("import", ".", "--json")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(json.loads(result.stdout)["changed"], ["pkg/a.py", "pkg/b.py"])
        outline = self.call("outline")
        self.assertIn("pkg.a.first", outline.stdout)
        self.assertIn("pkg.b.second", outline.stdout)
        self.assertNotIn("skipped", outline.stdout)
        duplicate = self.call("import", "pkg/a.py", "pkg/a.py", "--json")
        self.assertEqual(duplicate.returncode, 0, duplicate.stdout + duplicate.stderr)
        self.assertEqual(json.loads(duplicate.stdout)["changed"], [])
        self.assertNotEqual(self.call("import", "empty").returncode, 0)
        self.assertNotEqual(self.call("import", "../outside.py").returncode, 0)

    def test_qt_macro_header_imports_as_degraded_file_role(self):
        header = (
            "#pragma once\n"
            "#include <QDialog>\n"
            "\n"
            "class AppLockDialog final : public QDialog {\n"
            "  Q_OBJECT\n"
            "\n"
            "public:\n"
            "  explicit AppLockDialog(QWidget *parent = nullptr);\n"
            "\n"
            "private slots:\n"
            "  void unlock() { emit unlockRequested(Q_ARG(int, 2)); }\n"
            "}\n"
        )
        plain = "#pragma once\n\nvoid draw(int scale) {\n  (void)scale;\n}\n"
        (self.cwd / "src").mkdir()
        (self.cwd / "src/app_lock_dialog.h").write_text(header)
        (self.cwd / "src/plain.h").write_text(plain)
        imported = self.call("import", ".", "--json")
        self.assertEqual(imported.returncode, 0, imported.stdout + imported.stderr)
        payload = json.loads(imported.stdout)
        self.assertEqual(payload["changed"], ["src/app_lock_dialog.h", "src/plain.h"])
        self.assertEqual(payload["degraded"], ["src/app_lock_dialog.h"])
        self.assertEqual(json.loads(self.call("render").stdout)["src/app_lock_dialog.h"], header)
        show = self.show("src.app_lock_dialog_h.file")
        self.assertEqual(show["text"], header)
        patched = self.apply("src.app_lock_dialog_h.file", "Q_ARG(int, 2)", "Q_ARG(int, 3)")
        self.assertEqual(patched.returncode, 0, patched.stdout + patched.stderr)
        self.assertIn("Q_ARG(int, 3)", (self.cwd / "src/app_lock_dialog.h").read_text())
        outline = self.call("outline")
        self.assertIn("app_lock_dialog_h.file", outline.stdout)
        self.assertIn("plain_h.draw", outline.stdout)

    def test_import_summary_guarded_header_and_gitignore_warning(self):
        (self.cwd / "pkg").mkdir()
        (self.cwd / "pkg/a.py").write_text("def first():\n    return 1\n")
        guarded = (
            "#ifndef REGISTRY_H\n"
            "#define REGISTRY_H\n"
            "\n"
            "class Registry {\n"
            " public:\n"
            "  int Add(int value) { return value; }\n"
            "};\n"
            "\n"
            "#endif  // REGISTRY_H\n"
        )
        (self.cwd / "pkg/registry.h").write_text(guarded)

        summary = self.call("import", ".")
        self.assertEqual(summary.returncode, 0, summary.stdout + summary.stderr)
        self.assertTrue(summary.stdout.startswith("Imported 2 files: 2 changed"),
                        summary.stdout)
        self.assertNotIn('{"changed"', summary.stdout)

        # A header wrapped in an include guard keeps its class and method roles.
        outline = self.call("outline", "pkg/registry.h")
        self.assertEqual(outline.returncode, 0, outline.stderr)
        self.assertIn("pkg.registry_h.Registry.Add", outline.stdout)

        # --json keeps the machine receipt; a no-op import says so in one line.
        receipt = self.call("import", ".", "--json")
        self.assertEqual(receipt.returncode, 0, receipt.stderr)
        self.assertEqual(json.loads(receipt.stdout)["changed"], [])
        self.assertIn("No changes", self.call("import", ".").stdout)

        git = shutil.which("git")
        if git is None:
            return
        subprocess.run([git, "init", "-q"], cwd=self.cwd, check=True)
        (self.cwd / "extra.py").write_text("def extra():\n    return 3\n")
        warned = self.call("import", "extra.py", "--verbose")
        self.assertEqual(warned.returncode, 0, warned.stdout + warned.stderr)
        self.assertIn("Changed:", warned.stdout)
        self.assertIn("extra.py", warned.stdout)
        self.assertIn(".gitignore", warned.stderr)
        (self.cwd / ".gitignore").write_text(".tfe-code/\n")
        (self.cwd / "quiet.py").write_text("def quiet():\n    return 4\n")
        quiet = self.call("import", "quiet.py")
        self.assertEqual(quiet.returncode, 0, quiet.stdout + quiet.stderr)
        self.assertEqual(quiet.stderr, "")

    def test_ignore_generates_defaults_without_overwriting(self):
        created = self.call("ignore")
        self.assertEqual(created.returncode, 0, created.stdout + created.stderr)
        ignore_file = self.cwd / ".tfe-codeignore"
        self.assertIn(".venv/", ignore_file.read_text())
        self.assertIn("build/", ignore_file.read_text())
        before = ignore_file.read_bytes()
        repeated = self.call("ignore")
        self.assertEqual(repeated.returncode, 1, repeated.stdout + repeated.stderr)
        self.assertEqual(ignore_file.read_bytes(), before)
        self.assertEqual(self.call("ignore", "extra").returncode, 2)
        (self.cwd / "pkg").mkdir()
        (self.cwd / "pkg/a.py").write_text("def included():\n    return 1\n")
        for directory in (".venv", "build"):
            (self.cwd / directory).mkdir()
            (self.cwd / directory / "skipped.py").write_text("def skipped():\n    pass\n")
        imported = self.call("import", ".", "--json")
        self.assertEqual(imported.returncode, 0, imported.stdout + imported.stderr)
        self.assertEqual(json.loads(imported.stdout)["changed"], ["pkg/a.py"])

    def test_custom_ignore_rejects_negation_and_bypasses_for_explicit_files(self):
        (self.cwd / "pkg").mkdir()
        (self.cwd / "pkg/a.py").write_text("def included():\n    return 1\n")
        (self.cwd / "pkg/b.py").write_text("def excluded():\n    return 2\n")
        ignore_file = self.cwd / ".tfe-codeignore"
        ignore_file.write_text("pkg/b.py\n")
        imported = self.call("import", ".", "--json")
        self.assertEqual(imported.returncode, 0, imported.stdout + imported.stderr)
        self.assertEqual(json.loads(imported.stdout)["changed"], ["pkg/a.py"])
        explicit = self.call("import", "pkg/b.py")
        self.assertEqual(explicit.returncode, 0, explicit.stdout + explicit.stderr)
        ignore_file.write_text("!important.py\n")
        negated = self.call("import", ".")
        self.assertNotEqual(negated.returncode, 0)
        self.assertIn("ignore negation is unsupported", negated.stderr)

    def test_search_who_and_checked_apply(self):
        (self.cwd / "pkg").mkdir()
        (self.cwd / "pkg/a.py").write_text("def first():\n    return 'first needle'\n")
        (self.cwd / "pkg/b.py").write_text("def second():\n    return 'second needle'\n")
        self.assertEqual(self.call("import", ".").returncode, 0)
        found = self.call("search", "needle")
        self.assertEqual(found.returncode, 0, found.stdout + found.stderr)
        self.assertIn("#@ pkg.a.first [version: ", found.stdout)
        self.assertIn("#@ pkg.b.second [version: ", found.stdout)
        self.assertIn("return 'first needle'", found.stdout)
        prefixed = self.call("search", "first", "second", "--prefix", "pkg.a")
        self.assertIn("pkg.a.first", prefixed.stdout)
        self.assertNotIn("pkg.b.second", prefixed.stdout)
        regex_found = self.call("search", r"def\s+first", "--regex")
        self.assertEqual(regex_found.returncode, 0, regex_found.stderr)
        self.assertIn("pkg.a.first", regex_found.stdout)
        self.assertNotIn("pkg.b.second", regex_found.stdout)

        regex_ids = self.call("search", r"return\s+'second", "--ids", "--regex")
        self.assertEqual(regex_ids.returncode, 0, regex_ids.stderr)
        self.assertIn("pkg.b.second:     return 'second needle'", regex_ids.stdout)

        bad_regex = self.call("search", r"[invalid(", "--regex")
        self.assertNotEqual(bad_regex.returncode, 0)
        self.assertIn("Invalid regular expression", bad_regex.stderr)

        compatible = self.call("who", "pkg.", "second")
        self.assertEqual(compatible.returncode, 0, compatible.stdout + compatible.stderr)
        self.assertIn("pkg.b.second", compatible.stdout)
        self.assertNotIn("pkg.a.first", compatible.stdout)
        self.assertEqual(self.call("search", "absent").stdout.strip(), "no matching roles")
        self.assertNotEqual(self.call("search").returncode, 0)
        self.assertNotEqual(self.call("search", "needle", "--prefix").returncode, 0)
        checked = self.apply("pkg.a.first", "'first needle'", "'changed'", "--check",
                             f"{sys.executable} -c \"from pkg.a import first; assert first() == 'changed'\"")
        self.assertEqual(checked.returncode, 0, checked.stdout + checked.stderr)

    def test_codemod_dry_run_headers_and_index(self):
        (self.cwd / "app.py").write_text(
            'BACKGROUND = "#101820"\n\n\ndef paint():\n    return "#101820"\n')
        self.assertEqual(self.call("import", "app.py").returncode, 0)

        headers = self.call("show", "app.paint", "--ids")
        self.assertEqual(headers.returncode, 0, headers.stdout + headers.stderr)
        self.assertIn("#@ app.paint [v:", headers.stdout)
        self.assertNotIn("return", headers.stdout)
        self.assertNotEqual(self.call("show", "app.paint", "--ids", "--json").returncode, 0)

        headings = self.call("context", "--file", "app.py", "--headings-only")
        self.assertEqual(headings.returncode, 0, headings.stdout + headings.stderr)
        self.assertIn("#@ app.file", headings.stdout)
        self.assertNotIn("BACKGROUND =", headings.stdout)

        before = (self.cwd / "app.py").read_bytes()
        dry = self.call("replace", "#101820", "--with", "THEME", "--file", "app.py",
                        "--dry-run", "--diff")
        self.assertEqual(dry.returncode, 0, dry.stdout + dry.stderr)
        receipt = json.loads(dry.stdout)
        self.assertTrue(receipt["dry_run"])
        self.assertEqual(receipt["replacements"], 2)
        self.assertEqual(receipt["changed"], ["app.py"])
        self.assertIn('-BACKGROUND = "#101820"', dry.stderr)
        self.assertEqual((self.cwd / "app.py").read_bytes(), before)

        applied = self.call("replace", "#101820", "--with", "THEME", "--file", "app.py")
        self.assertEqual(applied.returncode, 0, applied.stdout + applied.stderr)
        self.assertEqual(json.loads(applied.stdout)["replacements"], 2)
        self.assertIn('BACKGROUND = "THEME"', (self.cwd / "app.py").read_text())
        after = (self.cwd / "app.py").read_bytes()

        current = self.show("app.paint")
        payload = json.dumps({"edits": [{"role": "app.paint",
                                         "expected_version": current["version"],
                                         "old": 'return "THEME"', "new": 'return "OTHER"'}]})
        preview = self.call("apply", "--dry-run", "--diff", text=payload)
        self.assertEqual(preview.returncode, 0, preview.stdout + preview.stderr)
        self.assertTrue(json.loads(preview.stdout)["dry_run"])
        self.assertIn('+    return "OTHER"', preview.stderr)
        self.assertEqual((self.cwd / "app.py").read_bytes(), after)

        index = self.call("index", "--json")
        self.assertEqual(index.returncode, 0, index.stderr)
        report = json.loads(index.stdout)
        self.assertEqual(report["mode"], "json")
        self.assertEqual(report["files"], 1)
        self.assertTrue(report["store_matches_mirror"])
        self.assertNotEqual(self.call("index", "--rebuild").returncode, 0)

        stale = self.show("app.paint")
        failing = json.dumps({"edits": [{"role": "app.paint",
                                         "expected_version": stale["version"],
                                         "old": 'return "THEME"', "new": 'return "NOPE"'}]})
        piped = self.call("apply", "--check", "false | tail -1", text=failing)
        if Path("/bin/bash").exists():
            self.assertNotEqual(piped.returncode, 0)
            self.assertIn("Check failed", piped.stderr)
            self.assertEqual((self.cwd / "app.py").read_bytes(), after)

    def test_search_file_returns_editable_role_without_other_files(self):
        (self.cwd / "pkg").mkdir()
        (self.cwd / "pkg/a.py").write_text("def target():\n    return 'needle'\n")
        (self.cwd / "pkg/b.py").write_text("def target():\n    return 'needle'\n")
        self.assertEqual(self.call("import", ".").returncode, 0)
        found = self.call("search", "target", "--file", "pkg/a.py")
        self.assertEqual(found.returncode, 0, found.stderr)
        self.assertIn("#@ pkg.a.target [version: ", found.stdout)
        self.assertIn("return 'needle'", found.stdout)
        self.assertNotIn("pkg.b", found.stdout)
        version = found.stdout.split("#@ pkg.a.target [version: ", 1)[1].split("]", 1)[0]
        payload = json.dumps({"edits": [{"role": "pkg.a.target", "expected_version": version,
                                         "old": "'needle'", "new": "'changed'"}]})
        applied = self.call("apply", text=payload)
        self.assertEqual(applied.returncode, 0, applied.stderr)
        self.assertIn("'changed'", (self.cwd / "pkg/a.py").read_text())
        self.assertIn("'needle'", (self.cwd / "pkg/b.py").read_text())
        self.assertNotEqual(self.call("search", "target", "--file", "missing.py").returncode, 0)
        self.assertNotEqual(self.call("search", "target", "--file").returncode, 0)

    def test_role_lookup_exact_name_and_ambiguity(self):
        (self.cwd / "sample.py").write_text(
            "class A:\n    def target(self):\n        return 1\n\n"
            "class B:\n    def target(self):\n        return 2\n\n"
            "def target_extra():\n    return 3\n")
        self.assertEqual(self.call("import", "sample.py").returncode, 0)
        result = self.call("role", "sample.py", "A.target")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("#@ sample.A.target [version: ", result.stdout)
        self.assertIn("return 1", result.stdout)
        self.assertNotIn("sample.B.target", result.stdout)
        ambiguous = self.call("role", "sample.py", "target")
        self.assertNotEqual(ambiguous.returncode, 0)
        self.assertIn("sample.A.target", ambiguous.stderr)
        self.assertIn("sample.B.target", ambiguous.stderr)
        self.assertNotIn("target_extra", ambiguous.stderr)
        self.assertNotEqual(self.call("role", "sample.py", "missing").returncode, 0)
        self.assertNotEqual(self.call("role", "missing.py", "target").returncode, 0)
        self.assertNotEqual(self.call("role", "sample.py", "").returncode, 0)
        version = result.stdout.split("#@ sample.A.target [version: ", 1)[1].split("]", 1)[0]
        payload = json.dumps({"edits": [{"role": "sample.A.target", "expected_version": version,
                                         "old": "return 1", "new": "return 4"}]})
        applied = self.call("apply", text=payload)
        self.assertEqual(applied.returncode, 0, applied.stderr)
        self.assertIn("return 4", (self.cwd / "sample.py").read_text())

    def test_unknown_role_points_to_outline(self):
        (self.cwd / "sample.py").write_text("def value():\n    return 1\n")
        self.assertEqual(self.call("import", "sample.py").returncode, 0)
        result = self.call("show", "sample/value", "--json")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("use outline to list exact role IDs", result.stderr)

    def test_apply_mismatch_reports_count_and_show_contract(self):
        (self.cwd / "sample.py").write_text("def value():\n    return 1\n    return 2\n")
        self.assertEqual(self.call("import", "sample.py").returncode, 0)
        missing = self.apply("sample.value", "        return 1", "        return 3")
        self.assertNotEqual(missing.returncode, 0)
        self.assertIn("old matched 0 times", missing.stderr)
        self.assertIn("show sample.value --json", missing.stderr)
        self.assertIn("dedented", missing.stderr)
        ambiguous = self.apply("sample.value", "return", "result")
        self.assertNotEqual(ambiguous.returncode, 0)
        self.assertIn("old matched 2 times", ambiguous.stderr)

    def test_context_compact_patch_and_amend(self):
        (self.cwd / "src/app").mkdir(parents=True)
        (self.cwd / "src/app/events.py").write_text(
            "from dataclasses import dataclass\n\n\n"
            "@dataclass\nclass Event:\n    kind: str = 'click'\n\n"
            "    def label(self) -> str:\n        return self.kind\n")
        (self.cwd / "src/app/bus.py").write_text(
            "from app.events import Event\n\n\n"
            "class Bus:\n"
            "    def publish(self, kind: str) -> Event:\n"
            "        ev = Event(kind=kind)\n"
            "        return ev\n\n"
            "    def close(self) -> str:\n"
            "        return 'unused sibling'\n")
        self.assertEqual(self.call("import", "src").returncode, 0)
        ctx = self.call("context", "class Event", "def publish")
        self.assertEqual(ctx.returncode, 0, ctx.stderr)
        self.assertIn("#@ events.file [v:", ctx.stdout)
        self.assertIn("#@ events.Event [v:", ctx.stdout)
        self.assertIn("#@ bus.Bus.publish [v:", ctx.stdout)
        self.assertIn("omitted 1 unchanged role: close", ctx.stdout)
        self.assertNotIn("unused sibling", ctx.stdout)

        ctx_callers = self.call("context", "Event", "--file", "src/app/events.py", "--callers")
        self.assertEqual(ctx_callers.returncode, 0, ctx_callers.stderr)
        self.assertIn("# Callers:", ctx_callers.stdout)
        self.assertIn("bus.Bus.publish: def publish(self, kind: str) -> Event:", ctx_callers.stdout)

        def ver_for(alias):
            marker = f"#@ {alias} [v:"
            return ctx.stdout.split(marker, 1)[1].split("]", 1)[0]

        patch = (
            f"#@ events.Event [v:{ver_for('events.Event')}]\n"
            "<<<\n"
            "    kind: str = 'click'\n"
            "===\n"
            "    kind: str = 'click'\n"
            "    level: str = 'wrong'\n"
            ">>>\n\n"
            f"#@ bus.Bus.publish [v:{ver_for('bus.Bus.publish')}]\n"
            "<<<\n"
            "def publish(self, kind: str) -> Event:\n"
            "===\n"
            "def publish(self, kind: str, level: str = 'info') -> Event:\n"
            ">>>\n"
            "<<<\n"
            "    ev = Event(kind=kind)\n"
            "===\n"
            "    ev = Event(kind=kind, level=level)\n"
            ">>>\n"
        )
        check_cmd = (
            f"PYTHONPATH=src {sys.executable} -c \""
            "from app.events import Event; from app.bus import Bus; "
            "assert Event().level == 'info'; "
            "assert Bus().publish('x', 'warn').level == 'warn'\""
        )
        failed = self.call("apply", "--check", check_cmd, text=patch)
        self.assertEqual(failed.returncode, 1)
        self.assertIn("Check failed", failed.stderr)
        self.assertTrue((self.cwd / ".tfe-code/last_failed_batch.json").exists())

        amend = (
            f"#@ events.Event [v:{ver_for('events.Event')}]\n"
            "<<<\n"
            "    kind: str = 'click'\n"
            "===\n"
            "    kind: str = 'click'\n"
            "    level: str = 'info'\n"
            ">>>\n"
        )
        passed = self.call("apply", "--amend", "--check", check_cmd, text=amend)
        self.assertEqual(passed.returncode, 0, passed.stderr)
        self.assertEqual(json.loads(passed.stdout)["changed"],
                         ["src/app/bus.py", "src/app/events.py"])
        self.assertFalse((self.cwd / ".tfe-code/last_failed_batch.json").exists())

    def test_mcp_serve_stdio(self):
        (self.cwd / "app.py").write_text("def compute() -> int:\n    return 10\n")
        proc = subprocess.Popen(
            [self.binary, "serve", "--mcp"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            cwd=self.cwd,
        )
        try:
            def send_and_read(payload):
                proc.stdin.write(json.dumps(payload) + "\n")
                proc.stdin.flush()
                return json.loads(proc.stdout.readline())

            init_resp = send_and_read({
                "jsonrpc": "2.0",
                "id": 1,
                "method": "initialize",
                "params": {
                    "protocolVersion": "2025-06-18",
                    "capabilities": {},
                    "clientInfo": {"name": "pytest-mcp", "version": "1.0.0"},
                },
            })
            self.assertEqual(init_resp["result"]["serverInfo"]["name"], "tfe-code")

            proc.stdin.write(json.dumps({"jsonrpc": "2.0", "method": "notifications/initialized"}) + "\n")
            proc.stdin.flush()

            list_resp = send_and_read({"jsonrpc": "2.0", "id": 2, "method": "tools/list", "params": {}})
            tool_names = {t["name"] for t in list_resp["result"]["tools"]}
            self.assertTrue({"tfe_import", "tfe_context", "tfe_outline", "tfe_search",
                             "tfe_show", "tfe_apply", "tfe_sync"}.issubset(tool_names))

            call_resp = send_and_read({
                "jsonrpc": "2.0",
                "id": 3,
                "method": "tools/call",
                "params": {"name": "tfe_import", "arguments": {"paths": ["app.py"]}},
            })
            self.assertFalse(call_resp["result"]["isError"])
        finally:
            proc.stdin.close()
            proc.stdout.close()
            proc.stderr.close()
            proc.wait(timeout=5)
        self.assertEqual(proc.returncode, 0)

    def test_typescript_and_tsx_workflow(self):
        ts_file = self.cwd / "service.ts"
        ts_file.write_text(
            "export class Counter {\n"
            "  private value: number = 0;\n"
            "\n"
            "  increment(step: number): number {\n"
            "    this.value += step;\n"
            "    return this.value;\n"
            "  }\n"
            "}\n",
            encoding="utf-8",
        )
        tsx_file = self.cwd / "CounterView.tsx"
        tsx_file.write_text(
            "export const CounterView = ({ count }: { count: number }) => {\n"
            "  return <div>{count}</div>;\n"
            "};\n",
            encoding="utf-8",
        )
        imp = self.call("import", "service.ts", "CounterView.tsx")
        self.assertEqual(imp.returncode, 0, imp.stderr)

        outline = self.call("outline")
        self.assertEqual(outline.returncode, 0, outline.stderr)
        self.assertIn("service.Counter.increment", outline.stdout)
        self.assertIn("CounterView_tsx.CounterView", outline.stdout)

        shown = json.loads(self.call("show", "service.Counter.increment", "--json").stdout)
        ver = shown["service.Counter.increment"]["version"]

        batch = json.dumps({
            "edits": [{
                "role": "service.Counter.increment",
                "expected_version": ver,
                "old": "this.value += step;",
                "new": "this.value += step * 2;",
            }]
        })
        applied = self.call("apply", text=batch)
        self.assertEqual(applied.returncode, 0, applied.stderr)
        self.assertIn("this.value += step * 2;", ts_file.read_text(encoding="utf-8"))

    def test_rust_and_go_workflow(self):
        rs_file = self.cwd / "rust_counter.rs"
        rs_file.write_text(
            "pub struct Counter {\n"
            "    pub value: i64,\n"
            "}\n"
            "\n"
            "impl Counter {\n"
            "    pub fn add(&mut self, step: i64) -> i64 {\n"
            "        self.value += step;\n"
            "        self.value\n"
            "    }\n"
            "}\n",
            encoding="utf-8",
        )
        go_file = self.cwd / "go_counter.go"
        go_file.write_text(
            "package main\n"
            "\n"
            "type Counter struct {\n"
            "\tValue int\n"
            "}\n"
            "\n"
            "func (c *Counter) Add(step int) int {\n"
            "\tc.Value += step\n"
            "\treturn c.Value\n"
            "}\n",
            encoding="utf-8",
        )
        imp = self.call("import", "rust_counter.rs", "go_counter.go")
        self.assertEqual(imp.returncode, 0, imp.stderr)

        outline_rs = self.call("outline", "rust_counter.rs", "--depth", "3")
        self.assertEqual(outline_rs.returncode, 0, outline_rs.stderr)
        self.assertIn("rust_counter.Counter.add", outline_rs.stdout)

        outline_go = self.call("outline", "go_counter.go", "--depth", "3")
        self.assertEqual(outline_go.returncode, 0, outline_go.stderr)
        self.assertIn("go_counter.Counter.Add", outline_go.stdout)

        res_rs = self.apply("rust_counter.Counter.add", "self.value += step;", "self.value += step * 2;")
        self.assertEqual(res_rs.returncode, 0, res_rs.stderr)
        self.assertIn("self.value += step * 2;", rs_file.read_text(encoding="utf-8"))

        res_go = self.apply("go_counter.Counter.Add", "c.Value += step", "c.Value += step * 3")
        self.assertEqual(res_go.returncode, 0, res_go.stderr)
        self.assertIn("c.Value += step * 3", go_file.read_text(encoding="utf-8"))

    def test_structural_operations_and_stats_cli(self):
        py_file = self.cwd / "ops.py"
        py_file.write_text(
            "class Box:\n"
            "    def get(self):\n"
            "        return 1\n",
            encoding="utf-8",
        )
        imp = self.call("import", "ops.py")
        self.assertEqual(imp.returncode, 0, imp.stderr)

        add_res = self.call(
            "add-role", "ops.Box", "set_val", "--after", "get",
            text="def set_val(self, v):\n    self.v = v\n",
        )
        self.assertEqual(add_res.returncode, 0, add_res.stderr)
        self.assertIn("def set_val(self, v):", py_file.read_text(encoding="utf-8"))

        move_res = self.call("move-role", "ops.Box.set_val", "assign_val")
        self.assertEqual(move_res.returncode, 0, move_res.stderr)
        outline = self.call("outline")
        self.assertIn("ops.Box.assign_val", outline.stdout)

        del_res = self.call("delete-role", "ops.Box.assign_val")
        self.assertEqual(del_res.returncode, 0, del_res.stderr)
        self.assertNotIn("def set_val", py_file.read_text(encoding="utf-8"))

        _ = self.call("context", "get")
        stats_json = json.loads(self.call("stats", "--json").stdout)
        self.assertGreaterEqual(stats_json["total_calls"], 1)
        self.assertGreater(stats_json["baseline_bytes"], 0)

        reset_json = json.loads(self.call("stats", "--json", "--reset").stdout)
        self.assertEqual(reset_json["total_calls"], 0)

    def test_watch_once_and_references_cli(self):
        import threading
        import time

        f1 = self.cwd / "mod_a.py"
        f2 = self.cwd / "mod_b.py"
        f1.write_text("def target_fn(x):\n    return x + 1\n", encoding="utf-8")
        f2.write_text("from mod_a import target_fn\n\ndef caller_fn():\n    return target_fn(10)\n", encoding="utf-8")
        self.assertEqual(self.call("import", "mod_a.py", "mod_b.py").returncode, 0)

        ctx_ref = self.call("context", "target_fn", "--file", "mod_a.py", "--references")
        self.assertEqual(ctx_ref.returncode, 0, ctx_ref.stderr)
        self.assertIn("# Callers:", ctx_ref.stdout)
        self.assertIn("mod_b.caller_fn: return target_fn(10)", ctx_ref.stdout)

        def modify_after_delay():
            time.sleep(0.15)
            f1.write_text("def target_fn(x):\n    return x + 99\n", encoding="utf-8")

        t = threading.Thread(target=modify_after_delay)
        t.start()
        watched = self.call("watch", "--once", "--timeout-ms", "3000")
        t.join()
        self.assertEqual(watched.returncode, 0, watched.stderr)
        self.assertEqual(json.loads(watched.stdout)["changed"], ["mod_a.py"])
        self.assertIn("return x + 99", self.show("mod_a.target_fn")["text"])

    def test_conflict_and_experiment_differential(self):
        original = (ROOT.parent / "TextFoundryEngine/experiments/code-fragments-spike/"
                    "role_tree_doc/original.py")
        if not original.exists():
            original = (ROOT / "TextFoundryEngine/experiments/code-fragments-spike/"
                        "role_tree_doc/original.py")
        if not original.exists():
            self.skipTest("TextFoundryEngine spike fixture not found")
        shutil.copy2(original, self.cwd / "critic_node.py")
        result = self.call("import", "critic_node.py")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        native = json.loads(self.call("render").stdout)["critic_node.py"].encode()
        self.assertEqual(native, original.read_bytes())
        renderer = os.environ.get("TFE_CODE_RENDERER")
        if renderer:
            rendered = subprocess.run([renderer, ".tfe-code/project.json", "render-all", "0"],
                                      cwd=self.cwd, text=True, capture_output=True, check=True)
            self.assertEqual(json.loads(rendered.stdout)["critic_node.py"].encode(), original.read_bytes())
        project_path = self.cwd / ".tfe-code/project.json"
        project_path.write_text(project_path.read_text() + "\n")
        source_path = self.cwd / "critic_node.py"
        source_path.write_bytes(source_path.read_bytes() + b"\n")
        before = source_path.read_bytes()
        conflict = self.call("sync")
        self.assertNotEqual(conflict.returncode, 0)
        self.assertIn("Both project and source changed", conflict.stderr)
        self.assertEqual(source_path.read_bytes(), before)
