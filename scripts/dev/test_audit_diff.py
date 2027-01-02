"""Self-tests for scripts/dev/audit_diff.py using planted violations and clean controls."""

from __future__ import annotations

import contextlib
import io
import json
import pathlib
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(pathlib.Path(__file__).parent))
import audit_diff  # noqa: E402


class AuditDiffTests(unittest.TestCase):
    def test_planted_hard_fails(self) -> None:
        cases = [
            (
                "modules/World/src/Bad.cpp",
                "int m_count = 0;\n",
                "DD-STYLE-M-PREFIX",
                False,
            ),
            (
                "modules/World/include/world/Bad.hpp",
                "#pragma once\n#ifndef X\n#define X\n#include <nlohmann/json.hpp>\n#endif // !X\n",
                "DD-HDR-THIRD-PARTY",
                True,
            ),
            (
                "modules/Verity/cc/src/BadHost.cpp",
                "#include \"stb_image.h\"\n",
                "DD-HOST-UNTRUSTED-DECODE",
                False,
            ),
            (
                "modules/Verity/cc/include/verity/cook/BadKind.hpp",
                "struct BadParams { bool SimulateCrash{ false }; };\n",
                "DD-SCHEMA-TEST-SWITCH",
                False,
            ),
            (
                "modules/World/src/Bad.cpp",
                "auto x = result.value();\n",
                "DD-NO-EXCEPTIONS",
                False,
            ),
            (
                "modules/World/src/Bad.cpp",
                "std::expected<void, WorldError> Save();\n",
                "DD-NO-EXPECTED-VOID",
                False,
            ),
            (
                "applications/Svarog/src/Bad.cpp",
                "info.Renderer = ImGuiRenderer::OfficialVulkan;\n",
                "DD-COLORPIPE-BYPASS",
                False,
            ),
            (
                "applications/Svarog/src/Bad.cpp",
                "__m128 v = _mm_setzero_ps();\n",
                "DD-RAW-SIMD",
                False,
            ),
            (
                "modules/World/src/Bad.cpp",
                "// See docs/svarog-plan.md for details.\nint ok = 1;\n",
                "DD-COMMENT-DOCS-LINK",
                False,
            ),
            (
                "modules/World/include/world/MissingGuard.hpp",
                "#pragma once\nint x = 0;\n",
                "DD-HEADER-GUARD",
                True,
            ),
        ]

        for path, code, expected_rule, check_guard in cases:
            with self.subTest(rule=expected_rule):
                findings = audit_diff.audit_file_text(path, code, changed_lines=None, check_guard=check_guard)
                rule_ids = {f.rule_id for f in findings if f.severity == "FAIL"}
                self.assertIn(expected_rule, rule_ids, f"Expected {expected_rule} in {findings}")

    def test_planted_review_flags(self) -> None:
        cases = [
            ("modules/World/src/Flag.cpp", "std::mutex lock;\n", "DD-LOCK-APPROVAL"),
            ("modules/World/src/Flag.cpp", "std::shared_ptr<int> p = std::make_shared<int>(1);\n", "DD-SHARED-PTR"),
            ("modules/World/src/Flag.cpp", "std::function<void()> cb;\n", "DD-STD-FUNCTION"),
            ("modules/World/src/Flag.cpp", "std::unordered_map<int, int> table;\n", "DD-STD-MAP"),
            ("modules/World/src/Flag.cpp", "bool IsFiniteVec(float x) { return std::isfinite(x); }\n", "DD-HAND-ISFINITE"),
            ("applications/Svarog/src/Flag.cpp", "float len = std::sqrt(dx * dx + dy * dy + dz * dz);\n", "DD-SCALAR-MATH"),
            ("applications/Svarog/src/Flag.cpp", "ImGui::GetIO().MousePos;\n", "DD-IMGUI-BYPASS"),
            ("modules/Verity/assets/src/Flag.cpp", "spec.SchemaHash = 0x123456789abcdef0ULL;\n", "DD-LITERAL-SCHEMA-HASH"),
            ("modules/Verity/cc/src/AssetCookRules.cpp", "int x = data.value(\"MaxResolution\", 4096);\n", "DD-SCHEMA-MANUAL-JSON"),
            ("modules/Verity/cc/src/CanonicalMesh.cpp", "if ((part.VertexOffset + part.VertexCount) > vertexCount) {}\n", "DD-BINARY-BOUNDS-OVERFLOW"),
        ]

        for path, code, expected_rule in cases:
            with self.subTest(rule=expected_rule):
                findings = audit_diff.audit_file_text(path, code, changed_lines=None, check_guard=False)
                rule_ids = {f.rule_id for f in findings if f.severity == "FLAG"}
                self.assertIn(expected_rule, rule_ids, f"Expected {expected_rule} in {findings}")

    def test_cc_kind_contract_and_enum_ladder_flags(self) -> None:
        bad_kind_hdr = (
            "#pragma once\n"
            "#ifndef DD_BAD_KIND_HPP\n"
            "#define DD_BAD_KIND_HPP\n"
            "struct MeshBadKind\n"
            "{\n"
            "    static constexpr std::array Slots { cc::Slot{} };\n"
            "    static constexpr std::array Outputs { cc::Output{} };\n"
            "    static Task Run();\n"
            "};\n"
            "#endif // !DD_BAD_KIND_HPP\n"
        )
        hdr_findings = audit_diff.audit_file_text(
            "modules/Verity/cc/include/verity/cook/MeshBadKind.hpp",
            bad_kind_hdr,
            changed_lines=None,
            check_guard=True,
        )
        hdr_rules = {f.rule_id for f in hdr_findings}
        self.assertIn("DD-CC-DISK-CACHE", hdr_rules)
        self.assertNotIn("DD-CC-PARAMS-SCHEMA", hdr_rules)
        self.assertIn("DD-CC-RAM-BYTES", hdr_rules)

        sync_run_cpp = (
            "Task MeshBadKind::Run(const Params&, cc::Inputs, cc::Context&)\n"
            "{\n"
            + ("    int step = 0;\n" * 40)
            + "    co_return cc::KindResult{};\n"
            "}\n"
        )
        run_findings = audit_diff.audit_file_text(
            "modules/Verity/cc/src/MeshBadKind.cpp",
            sync_run_cpp,
            changed_lines=None,
            check_guard=False,
        )
        self.assertIn("DD-CC-WORKER-OFFLOAD", {f.rule_id for f in run_findings})

        enum_ladder_cpp = (
            "MyEnum ParseMyEnum(std::string_view text)\n"
            "{\n"
            "    if (text == \"A\") { return MyEnum::A; }\n"
            "    if (text == \"B\") { return MyEnum::B; }\n"
            "    if (text == \"C\") { return MyEnum::C; }\n"
            "    if (text == \"D\") { return MyEnum::D; }\n"
            "    return MyEnum::Invalid;\n"
            "}\n"
        )
        enum_findings = audit_diff.audit_file_text(
            "modules/Verity/cc/src/BadEnums.cpp",
            enum_ladder_cpp,
            changed_lines=None,
            check_guard=False,
        )
        self.assertIn("DD-HAND-ENUM-LADDER", {f.rule_id for f in enum_findings})

    def test_cc_kind_contracts_ignore_comments_and_strings(self) -> None:
        comment_only_kind_hdr = (
            "#pragma once\n"
            "#ifndef DD_COMMENT_KIND_HPP\n"
            "#define DD_COMMENT_KIND_HPP\n"
            "struct MeshCommentKind\n"
            "{\n"
            "    static constexpr std::array Slots { cc::Slot{} };\n"
            "    static constexpr std::array Outputs { cc::Output{} };\n"
            "    // StoreUse::Disk is not actually set here.\n"
            "    /* ParamsSchema RamBytes() */\n"
            "    static constexpr const char* k_Note = \"StoreUse::Disk ParamsSchema RamBytes()\";\n"
            "    static Task Run();\n"
            "};\n"
            "#endif // !DD_COMMENT_KIND_HPP\n"
        )
        hdr_findings = audit_diff.audit_file_text(
            "modules/Verity/cc/include/verity/cook/MeshCommentKind.hpp",
            comment_only_kind_hdr,
            changed_lines=None,
            check_guard=True,
        )
        hdr_rules = {f.rule_id for f in hdr_findings}
        self.assertIn("DD-CC-DISK-CACHE", hdr_rules)
        self.assertNotIn("DD-CC-PARAMS-SCHEMA", hdr_rules)
        self.assertIn("DD-CC-RAM-BYTES", hdr_rules)

        comment_only_run_cpp = (
            "Task MeshCommentKind::Run(const Params&, cc::Inputs, cc::Context&)\n"
            "{\n"
            "    // TODO: offload to Workers() or RunTool() later.\n"
            + ("    int step = 0;\n" * 40)
            + "    co_return cc::KindResult{};\n"
            "}\n"
        )
        run_findings = audit_diff.audit_file_text(
            "modules/Verity/cc/src/MeshCommentKind.cpp",
            comment_only_run_cpp,
            changed_lines=None,
            check_guard=False,
        )
        self.assertIn("DD-CC-WORKER-OFFLOAD", {f.rule_id for f in run_findings})

    def test_ir_clone_clustering_detects_renamed_clones_and_skips_stl(self) -> None:
        sample_body = (
            "  %1 = load i32, ptr %a\n"
            "  %2 = lshr i32 %1, 8\n"
            "  %3 = trunc i32 %2 to i8\n"
            "  store i8 %3, ptr %b\n"
            "  %4 = lshr i32 %1, 16\n"
            "  %5 = trunc i32 %4 to i8\n"
            "  store i8 %5, ptr %c\n"
            "  %6 = lshr i32 %1, 24\n"
            "  %7 = trunc i32 %6 to i8\n"
            "  store i8 %7, ptr %d\n"
            "  %8 = add i32 %1, 4\n"
            "  ret i32 %8\n"
        )
        ll_a = (
            'define internal fastcc i32 @"?AppendU32@?A0x11111111@@YAHPEAEI@Z"(ptr %a) {\n'
            + sample_body
            + "}\n"
            'define linkonce_odr void @"?IgnoredTemplate@std@@YAXXZ"() {\n'
            + sample_body
            + "}\n"
        )
        ll_b = (
            'define internal fastcc i32 @"?WriteWord@?A0x22222222@@YAHPEAEI@Z"(ptr %x) {\n'
            + sample_body
            + "}\n"
        )
        fps = {
            "modules/Verity/cc/src/FileA.cpp": [
                {"name": n, "instrs": c, "shingles": sorted(s)}
                for n, c, s in audit_diff.extract_ir_function_shingles(ll_a)
            ],
            "modules/Verity/cc/src/FileB.cpp": [
                {"name": n, "instrs": c, "shingles": sorted(s)}
                for n, c, s in audit_diff.extract_ir_function_shingles(ll_b)
            ],
        }
        self.assertEqual(len(fps["modules/Verity/cc/src/FileA.cpp"]), 1)
        clones = audit_diff.find_ir_clones(fps)
        self.assertEqual(len(clones), 1)
        self.assertEqual(clones[0].rule_id, "DD-IR-CLONE")
        self.assertIn("AppendU32", clones[0].message)
        self.assertIn("WriteWord", clones[0].message)

    def test_clean_code_and_comments_do_not_false_positive(self) -> None:
        clean_header = (
            "#pragma once\n"
            "#ifndef DD_WORLD_CLEAN_HPP\n"
            "#define DD_WORLD_CLEAN_HPP\n"
            "// Do not use m_count, std::shared_ptr, std::mutex, or .value() here.\n"
            "constexpr const char* k_Msg = \"m_fake std::mutex throw try { catch (\";\n"
            "int count = jsonObj.value(\"count\", 0);\n"
            "int ok = *expectedResult;\n"
            "#endif // !DD_WORLD_CLEAN_HPP\n"
        )
        findings = audit_diff.audit_file_text(
            "modules/World/include/world/Clean.hpp",
            clean_header,
            changed_lines=None,
            check_guard=True,
        )
        self.assertEqual(findings, [])

        # Child-process tools under /tools/ are allowed to include stb_image.h and ufbx.h.
        tool_cpp = "#include \"ufbx.h\"\nbool SimulateCrash = false;\n"
        tool_findings = audit_diff.audit_file_text(
            "modules/Verity/cc/tools/VerityMeshImporter.cpp",
            tool_cpp,
            changed_lines=None,
            check_guard=False,
        )
        self.assertEqual(tool_findings, [])

    def test_digit_separator_and_raw_strings(self) -> None:
        digit_sep_code = "int n = 65'536; std::mutex lock;\n"
        findings = audit_diff.audit_file_text(
            "modules/World/src/DigitSep.cpp",
            digit_sep_code,
            changed_lines=None,
            check_guard=False,
        )
        self.assertIn("DD-LOCK-APPROVAL", {f.rule_id for f in findings})

        raw_str_line = (
            'const char* k_Raw = R"delim(// not a comment std::mutex fake;)delim"; '
            "int ok = 1; // real comment\n"
        )
        split = audit_diff.split_code_and_comment(raw_str_line)
        self.assertEqual(len(split), 1)
        code_part, comment_part = split[0]
        self.assertIn("int ok = 1;", code_part)
        self.assertNotIn("std::mutex", code_part)
        self.assertEqual(comment_part, "// real comment")
        raw_findings = audit_diff.audit_file_text(
            "modules/World/src/RawStr.cpp",
            raw_str_line,
            changed_lines=None,
            check_guard=False,
        )
        self.assertEqual(raw_findings, [])

        multiline_raw = (
            'const char* k_Multi = R"tag(\n'
            "// not a comment\n"
            "std::mutex fake;\n"
            ')tag"; std::mutex real;\n'
        )
        multi_findings = audit_diff.audit_file_text(
            "modules/World/src/MultiRaw.cpp",
            multiline_raw,
            changed_lines=None,
            check_guard=False,
        )
        self.assertEqual(
            [(f.rule_id, f.line) for f in multi_findings],
            [("DD-LOCK-APPROVAL", 4)],
        )

    def test_diff_hunk_filtering_ignores_untouched_legacy_lines(self) -> None:
        text = "int m_legacy = 0;\nint clean = 1;\n"
        findings = audit_diff.audit_file_text(
            "modules/World/src/Legacy.cpp",
            text,
            changed_lines={2},
            check_guard=False,
        )
        self.assertEqual(findings, [])

    def test_missing_compile_commands_fails_loudly_with_last_line_summary(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            src_file = tmp_path / "Sample.cpp"
            src_file.write_text("int clean = 1;\n", encoding="utf-8")
            missing_build = tmp_path / "missing_build"

            buf = io.StringIO()
            err_buf = io.StringIO()
            with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(err_buf):
                code = audit_diff.main(
                    [str(src_file), "--no-tidy", "--ir-clones", "--build-dir", str(missing_build)]
                )

            self.assertNotEqual(code, 0)
            lines = [ln for ln in buf.getvalue().splitlines() if ln.strip()]
            self.assertTrue(lines, "Expected stdout output")
            last_line = lines[-1]
            self.assertIn("compile_commands.json", last_line)

    def test_failed_ir_compile_fails_loudly_with_last_line_summary(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            src_file = tmp_path / "Broken.cpp"
            src_file.write_text("int broken = 1;\n", encoding="utf-8")
            fake_compiler = tmp_path / "fake_fail_cc.py"
            fake_compiler.write_text(
                "import sys\nsys.stderr.write('simulated ir compile error\\n')\nsys.exit(1)\n",
                encoding="utf-8",
            )
            build_dir = tmp_path / "build"
            build_dir.mkdir()
            cmd = f'"{sys.executable}" "{fake_compiler}" /c "{src_file}"'
            (build_dir / "compile_commands.json").write_text(
                json.dumps(
                    [
                        {
                            "directory": str(tmp_path),
                            "command": cmd,
                            "file": str(src_file),
                        }
                    ]
                ),
                encoding="utf-8",
            )

            buf = io.StringIO()
            err_buf = io.StringIO()
            with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(err_buf):
                code = audit_diff.main(
                    [str(src_file), "--no-tidy", "--ir-clones", "--build-dir", str(build_dir)]
                )

            self.assertNotEqual(code, 0)
            output = buf.getvalue()
            self.assertIn("Broken.cpp", output)
            lines = [ln for ln in output.splitlines() if ln.strip()]
            self.assertTrue(lines, "Expected stdout output")
            last_line = lines[-1]
            self.assertIn("Broken.cpp", last_line)
            self.assertIn("IR", last_line)

    def test_ir_cache_invalidates_on_header_command_and_version(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            header_file = tmp_path / "dep.hpp"
            header_file.write_text("HEADER_V1\n", encoding="utf-8")
            src_file = tmp_path / "Unit.cpp"
            src_file.write_text('#include "dep.hpp"\nint unit = 1;\n', encoding="utf-8")
            count_file = tmp_path / "compile_count.txt"
            count_file.write_text("0", encoding="utf-8")

            fake_cc = tmp_path / "fake_cc.py"
            fake_cc.write_text(
                "import pathlib, sys\n"
                "args = sys.argv[1:]\n"
                "src = pathlib.Path(args[-1])\n"
                "hdr = src.parent / 'dep.hpp'\n"
                "hdr_text = hdr.read_text(encoding='utf-8').strip()\n"
                "mode = 'FLAG1' if '-DMY_FLAG=1' in args else 'FLAG0'\n"
                "if '-clang:-E' in args:\n"
                "    sys.stdout.write(hdr_text + '\\n' + src.read_text(encoding='utf-8'))\n"
                "    sys.exit(0)\n"
                "out_arg = [a for a in args if a.startswith('-clang:-o')][0]\n"
                "out_ll = pathlib.Path(out_arg[len('-clang:-o'):])\n"
                f"cnt_path = pathlib.Path(r'{count_file}')\n"
                "cnt = int(cnt_path.read_text(encoding='utf-8')) + 1\n"
                "cnt_path.write_text(str(cnt), encoding='utf-8')\n"
                "sym = f'?Fn_{hdr_text}_{mode}_R{cnt}@Demo@@YAXXZ'\n"
                "body = '  %1 = load i32, ptr %a\\n' * 12 + '  ret void\\n'\n"
                "out_ll.write_text(f'define internal void @\"{sym}\"(ptr %a) {{\\n{body}}}\\n', encoding='utf-8')\n",
                encoding="utf-8",
            )

            db_dir = tmp_path / "db"
            db_dir.mkdir()

            def write_db(extra_flag: str = "") -> None:
                flag_part = f" {extra_flag}" if extra_flag else ""
                cmd = f'"{sys.executable}" "{fake_cc}"{flag_part} /c "{src_file}"'
                (db_dir / "compile_commands.json").write_text(
                    json.dumps(
                        [
                            {
                                "directory": str(tmp_path),
                                "command": cmd,
                                "file": str(src_file),
                            }
                        ]
                    ),
                    encoding="utf-8",
                )

            def first_func_name(fps: dict[str, list[dict[str, object]]]) -> str:
                rel = audit_diff.normalize_rel_path(src_file, tmp_path)
                return str(fps[rel][0]["name"])

            write_db()
            fps1, fails1 = audit_diff.compute_ir_fingerprints_for_sources([str(src_file)], db_dir, tmp_path)
            self.assertEqual(fails1, [])
            self.assertEqual(int(count_file.read_text(encoding="utf-8")), 1)
            self.assertIn("HEADER_V1", first_func_name(fps1))

            # Unchanged inputs must hit cache.
            fps2, fails2 = audit_diff.compute_ir_fingerprints_for_sources([str(src_file)], db_dir, tmp_path)
            self.assertEqual(fails2, [])
            self.assertEqual(int(count_file.read_text(encoding="utf-8")), 1)
            self.assertEqual(first_func_name(fps2), first_func_name(fps1))

            # 1. Modifying an included header must invalidate the cache.
            header_file.write_text("HEADER_V2\n", encoding="utf-8")
            fps3, fails3 = audit_diff.compute_ir_fingerprints_for_sources([str(src_file)], db_dir, tmp_path)
            self.assertEqual(fails3, [])
            self.assertEqual(int(count_file.read_text(encoding="utf-8")), 2)
            self.assertIn("HEADER_V2", first_func_name(fps3))

            # 2. Changing the compile command must invalidate the cache.
            write_db("-DMY_FLAG=1")
            fps4, fails4 = audit_diff.compute_ir_fingerprints_for_sources([str(src_file)], db_dir, tmp_path)
            self.assertEqual(fails4, [])
            self.assertEqual(int(count_file.read_text(encoding="utf-8")), 3)
            self.assertIn("FLAG1", first_func_name(fps4))

            # 3. Bumping IR_EXTRACTOR_VERSION must invalidate the cache.
            with mock.patch.object(audit_diff, "IR_EXTRACTOR_VERSION", audit_diff.IR_EXTRACTOR_VERSION + 1):
                fps5, fails5 = audit_diff.compute_ir_fingerprints_for_sources([str(src_file)], db_dir, tmp_path)
            self.assertEqual(fails5, [])
            self.assertEqual(int(count_file.read_text(encoding="utf-8")), 4)
            self.assertIn("R4", first_func_name(fps5))

    def test_source_clone_detects_renamed_copy_and_respects_exclusions(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            orig_dir = tmp_path / "modules" / "Alpha" / "src"
            new_dir = tmp_path / "modules" / "Beta" / "src"
            test_dir = tmp_path / "modules" / "Beta" / "tests"
            plat_dir = tmp_path / "foundation" / "src" / "io"
            for d in (orig_dir, new_dir, test_dir, plat_dir):
                d.mkdir(parents=True, exist_ok=True)

            # Original helper (>= 20 tokens).
            (orig_dir / "Bytes.cpp").write_text(
                "void AppendU32(std::vector<uint8_t>& out, uint32_t value)\n"
                "{\n"
                "    out.push_back(static_cast<uint8_t>(value & 0xFFu));\n"
                "    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));\n"
                "    out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));\n"
                "    out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));\n"
                "}\n",
                encoding="utf-8",
            )
            # Renamed copy with renamed parameters and comment differences.
            (new_dir / "Writer.cpp").write_text(
                "void WriteWord32(std::vector<uint8_t>& dst, uint32_t word)\n"
                "{\n"
                "    // different comment\n"
                "    dst.push_back(static_cast<uint8_t>(word & 0xFFu));\n"
                "    dst.push_back(static_cast<uint8_t>((word >> 8) & 0xFFu));\n"
                "    dst.push_back(static_cast<uint8_t>((word >> 16) & 0xFFu));\n"
                "    dst.push_back(static_cast<uint8_t>((word >> 24) & 0xFFu));\n"
                "}\n",
                encoding="utf-8",
            )
            # Copy inside tests/ must be excluded.
            (test_dir / "test_writer.cpp").write_text(
                "void TestWriteWord32(std::vector<uint8_t>& dst, uint32_t word)\n"
                "{\n"
                "    dst.push_back(static_cast<uint8_t>(word & 0xFFu));\n"
                "    dst.push_back(static_cast<uint8_t>((word >> 8) & 0xFFu));\n"
                "    dst.push_back(static_cast<uint8_t>((word >> 16) & 0xFFu));\n"
                "    dst.push_back(static_cast<uint8_t>((word >> 24) & 0xFFu));\n"
                "}\n",
                encoding="utf-8",
            )
            # Overload set inside one class must be excluded (distinct body from AppendU32).
            (new_dir / "Overloads.cpp").write_text(
                "struct Converter\n"
                "{\n"
                "    void Pack(std::vector<uint8_t>& out, uint32_t value)\n"
                "    {\n"
                "        out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));\n"
                "        out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));\n"
                "        out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));\n"
                "        out.push_back(static_cast<uint8_t>(value & 0xFFu));\n"
                "    }\n"
                "    void Pack(std::vector<uint8_t>& out, int32_t value)\n"
                "    {\n"
                "        out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));\n"
                "        out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));\n"
                "        out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));\n"
                "        out.push_back(static_cast<uint8_t>(value & 0xFFu));\n"
                "    }\n"
                "};\n",
                encoding="utf-8",
            )
            # Platform twin switch table must be excluded.
            twin_body = (
                "int MapMode(int mode)\n"
                "{\n"
                "    switch (mode)\n"
                "    {\n"
                "    case 1: return 10;\n"
                "    case 2: return 20;\n"
                "    case 3: return 30;\n"
                "    case 4: return 40;\n"
                "    default: return 0;\n"
                "    }\n"
                "}\n"
            )
            (plat_dir / "FileModeWin32.cpp").write_text(twin_body, encoding="utf-8")
            (plat_dir / "FileModePosix.cpp").write_text(twin_body, encoding="utf-8")

            findings = audit_diff.find_source_clones(
                tmp_path,
                targets={"modules/Beta/src/Writer.cpp": None},
            )
            self.assertEqual(len(findings), 1, f"Expected 1 finding, got {findings}")
            self.assertEqual(findings[0].rule_id, "DD-SOURCE-CLONE")
            self.assertIn("already exists at modules/Alpha/src/Bytes.cpp:1", findings[0].message)
            self.assertIn("WriteWord32", findings[0].message)

            # Overload set within one class should not flag against itself.
            overload_findings = audit_diff.find_source_clones(
                tmp_path,
                targets={"modules/Beta/src/Overloads.cpp": None},
            )
            # It may match Bytes.cpp/Writer.cpp, but must NOT report Converter::Pack vs Converter::Pack.
            self.assertFalse(
                any("Overloads.cpp" in f.message for f in overload_findings),
                f"Overload set flagged against itself: {overload_findings}",
            )

            # Platform twin switch tables should not flag each other.
            twin_findings = audit_diff.find_source_clones(
                tmp_path,
                targets={"foundation/src/io/FileModeWin32.cpp": None},
            )
            self.assertEqual(twin_findings, [], f"Platform twins flagged: {twin_findings}")

    def test_char_literal_prefixes_do_not_swallow_line(self) -> None:
        cases = [
            "wchar_t c = L'x'; std::mutex lock;\n",
            "char8_t c = u8'a'; std::mutex lock;\n",
            "char16_t c = u'x'; std::mutex lock;\n",
            "char32_t c = U'x'; std::mutex lock;\n",
            "int hex = 0xDEAD'BEEF; int bin = 0b1010'0101; std::mutex lock;\n",
        ]
        for code in cases:
            with self.subTest(code=code.strip()):
                findings = audit_diff.audit_file_text(
                    "modules/World/src/CharPrefix.cpp",
                    code,
                    changed_lines=None,
                    check_guard=False,
                )
                self.assertIn("DD-LOCK-APPROVAL", {f.rule_id for f in findings})

    def test_pch_producer_flags_inherited_when_stripping_yu(self) -> None:
        pch_hdr = "D:/DiamondDogs/build/foundation/Debug/cmake_pch.hxx"
        db_map = {
            "d:\\diamonddogs\\build\\foundation\\cmake_pch.cxx": {
                "directory": "D:/DiamondDogs/build",
                "file": "D:/DiamondDogs/build/foundation/cmake_pch.cxx",
                "command": (
                    '"clang-cl.exe" -DFROM_PCH=1 -ID:/Shared -IC:/VulkanSDK/include '
                    f'/Yc{pch_hdr} /Fp{pch_hdr}.pch /FI{pch_hdr} /c -- cmake_pch.cxx'
                ),
            },
            "d:\\diamonddogs\\modules\\verity\\verityassets.cpp": {
                "directory": "D:/DiamondDogs/build",
                "file": "D:/DiamondDogs/modules/Verity/VerityAssets.cpp",
                "command": (
                    '"clang-cl.exe" -ID:/Shared '
                    f'/Yu{pch_hdr} /Fp{pch_hdr}.pch /FI{pch_hdr} /c -- VerityAssets.cpp'
                ),
            },
        }
        producers = audit_diff.build_pch_producer_flags(db_map)
        filtered, src = audit_diff.strip_compile_flags(
            db_map["d:\\diamonddogs\\modules\\verity\\verityassets.cpp"],
            producers,
        )
        self.assertEqual(src, "VerityAssets.cpp")
        self.assertIn("-IC:/VulkanSDK/include", filtered)
        self.assertIn("-DFROM_PCH=1", filtered)
        self.assertEqual(filtered.count("-ID:/Shared"), 1)
        self.assertTrue(any(f.startswith("/FI") for f in filtered))
        self.assertFalse(any(f.startswith(("/Yu", "/Fp", "/Yc")) for f in filtered))

    def test_resolve_tidy_sources_ninja_deps_and_unmapped_reporting(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            hdr = tmp_path / "modules" / "Foo" / "include" / "foo" / "HeaderOnly.hpp"
            unmapped_hdr = tmp_path / "modules" / "Foo" / "include" / "foo" / "Orphan.hpp"
            unmapped_cpp = tmp_path / "modules" / "Foo" / "src" / "Orphan.cpp"
            tu_prod = tmp_path / "modules" / "Foo" / "src" / "Consumer.cpp"
            tu_test = tmp_path / "tests" / "unit_tests" / "test_foo.cpp"
            for p in (hdr, unmapped_hdr, unmapped_cpp, tu_prod, tu_test):
                p.parent.mkdir(parents=True, exist_ok=True)
                p.write_text("// clean\n", encoding="utf-8")

            build_dir = tmp_path / "build"
            build_dir.mkdir()
            (build_dir / "compile_commands.json").write_text(
                json.dumps(
                    [
                        {"directory": str(build_dir), "command": f'clang-cl /c "{tu_prod}"', "file": str(tu_prod)},
                        {"directory": str(build_dir), "command": f'clang-cl /c "{tu_test}"', "file": str(tu_test)},
                    ]
                ),
                encoding="utf-8",
            )
            debug_db_dir = audit_diff.ensure_debug_compile_commands(build_dir)
            assert debug_db_dir is not None

            fake_deps_stdout = (
                "tests/test_foo.cpp.obj: #deps 2, deps mtime 1 (VALID)\n"
                f"    {tu_test}\n"
                f"    {hdr}\n"
                "\n"
                "modules/Consumer.cpp.obj: #deps 2, deps mtime 1 (VALID)\n"
                f"    {tu_prod}\n"
                f"    {hdr}\n"
            )
            fake_proc = mock.Mock(returncode=0, stdout=fake_deps_stdout, stderr="")
            with mock.patch.object(audit_diff.shutil, "which", return_value="ninja"), mock.patch.object(
                audit_diff.subprocess, "run", return_value=fake_proc
            ):
                selected, unmapped = audit_diff.resolve_tidy_sources(
                    [
                        "modules/Foo/include/foo/HeaderOnly.hpp",
                        "modules/Foo/include/foo/Orphan.hpp",
                        "modules/Foo/src/Orphan.cpp",
                    ],
                    tmp_path,
                    debug_db_dir,
                    build_dir=build_dir,
                )

            # HeaderOnly.hpp should map to non-test Consumer.cpp rather than test_foo.cpp.
            self.assertEqual(selected, [str(tu_prod)])
            self.assertEqual(
                unmapped,
                ["modules/Foo/include/foo/Orphan.hpp", "modules/Foo/src/Orphan.cpp"],
            )

            # End-to-end main(): unmapped engine .cpp -> FAIL, unmapped header -> FLAG, both in not run.
            buf = io.StringIO()
            with mock.patch.object(audit_diff, "REPO_ROOT", tmp_path), mock.patch.object(
                audit_diff, "resolve_tidy_sources", return_value=([], unmapped)
            ), mock.patch.object(
                audit_diff, "run_clang_tidy", return_value=(0, [], 0, "")
            ), contextlib.redirect_stdout(buf):
                code = audit_diff.main(
                    [
                        str(unmapped_hdr),
                        str(unmapped_cpp),
                        "--no-source-clones",
                        "--build-dir",
                        str(build_dir),
                    ]
                )
            output = buf.getvalue()
            self.assertEqual(code, 1)
            self.assertIn("FAIL [DD-TIDY-UNMAPPED-TU]", output)
            self.assertIn("FLAG [DD-TIDY-UNMAPPED-HEADER]", output)
            self.assertIn("unmapped TU: modules/Foo/src/Orphan.cpp", output.splitlines()[-1])

    def test_clang_tidy_nonzero_exit_with_zero_diagnostics_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            src_file = tmp_path / "modules" / "Foo" / "src" / "Ok.cpp"
            src_file.parent.mkdir(parents=True, exist_ok=True)
            src_file.write_text("int ok = 1;\n", encoding="utf-8")
            build_dir = tmp_path / "build"
            build_dir.mkdir()
            (build_dir / "compile_commands.json").write_text(
                json.dumps(
                    [{"directory": str(build_dir), "command": f'clang-cl /c "{src_file}"', "file": str(src_file)}]
                ),
                encoding="utf-8",
            )

            buf = io.StringIO()
            with mock.patch.object(audit_diff, "REPO_ROOT", tmp_path), mock.patch.object(
                audit_diff, "run_clang_tidy", return_value=(0, [], 2, "YAML error in config")
            ), contextlib.redirect_stdout(buf):
                code = audit_diff.main(
                    [str(src_file), "--no-source-clones", "--build-dir", str(build_dir)]
                )
            output = buf.getvalue()
            self.assertEqual(code, 1)
            self.assertIn("FAIL [DD-TIDY-FAILED]", output)
            self.assertIn("clang-tidy failed (exit 2)", output.splitlines()[-1])

    def test_source_clone_overload_same_file_and_backend_twins(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = pathlib.Path(tmp)
            dir_a = tmp_path / "modules" / "Alpha" / "src"
            dir_b = tmp_path / "modules" / "Beta" / "src"
            vk_dir = tmp_path / "modules" / "Rhi" / "src" / "vulkan"
            wgpu_dir = tmp_path / "modules" / "Rhi" / "src" / "webgpu"
            math_dir = tmp_path / "foundation" / "include" / "math"
            for d in (dir_a, dir_b, vk_dir, wgpu_dir, math_dir):
                d.mkdir(parents=True, exist_ok=True)

            # Same class + method name in TWO DIFFERENT files MUST flag (F13).
            shared_method = (
                "struct Helper\n"
                "{\n"
                "    void Pack(std::vector<uint8_t>& out, uint32_t value)\n"
                "    {\n"
                "        out.push_back(static_cast<uint8_t>((value >> 24) & 0xFFu));\n"
                "        out.push_back(static_cast<uint8_t>((value >> 16) & 0xFFu));\n"
                "        out.push_back(static_cast<uint8_t>((value >> 8) & 0xFFu));\n"
                "        out.push_back(static_cast<uint8_t>(value & 0xFFu));\n"
                "    }\n"
                "};\n"
            )
            (dir_a / "HelperA.cpp").write_text(shared_method, encoding="utf-8")
            (dir_b / "HelperB.cpp").write_text(shared_method, encoding="utf-8")

            cross_file = audit_diff.find_source_clones(
                tmp_path,
                targets={"modules/Beta/src/HelperB.cpp": None},
            )
            self.assertEqual(len(cross_file), 1, f"Cross-file same-scope clone missed: {cross_file}")
            self.assertIn("HelperA.cpp", cross_file[0].message)

            # /vulkan/ vs /webgpu/ twin files MUST be excluded.
            rhi_body = (
                "int MapFormat(int fmt)\n"
                "{\n"
                "    switch (fmt)\n"
                "    {\n"
                "    case 1: return 11;\n"
                "    case 2: return 22;\n"
                "    case 3: return 33;\n"
                "    case 4: return 44;\n"
                "    default: return 0;\n"
                "    }\n"
                "}\n"
            )
            (vk_dir / "FormatMap.cpp").write_text(rhi_body, encoding="utf-8")
            (wgpu_dir / "FormatMap.cpp").write_text(rhi_body, encoding="utf-8")
            self.assertEqual(
                audit_diff.find_source_clones(tmp_path, targets={"modules/Rhi/src/vulkan/FormatMap.cpp": None}),
                [],
            )

            # MathBackend* / QuaternionBackend* / MathDouble* twins MUST be excluded.
            math_body = (
                "float DotProduct(float ax, float ay, float az, float bx, float by, float bz)\n"
                "{\n"
                "    float sx = ax * bx;\n"
                "    float sy = ay * by;\n"
                "    float sz = az * bz;\n"
                "    float sum = (sx + sy) + sz;\n"
                "    return sum;\n"
                "}\n"
            )
            (math_dir / "MathBackendAvx2.hpp").write_text(math_body, encoding="utf-8")
            (math_dir / "MathBackendScalar.hpp").write_text(math_body, encoding="utf-8")
            (math_dir / "QuaternionBackendAvx2.hpp").write_text(math_body, encoding="utf-8")
            (math_dir / "QuaternionBackendScalar.hpp").write_text(math_body, encoding="utf-8")
            (math_dir / "MathDoubleAvx2.hpp").write_text(math_body, encoding="utf-8")
            (math_dir / "MathDoubleScalar.hpp").write_text(math_body, encoding="utf-8")
            for target_rel in (
                "foundation/include/math/MathBackendAvx2.hpp",
                "foundation/include/math/QuaternionBackendAvx2.hpp",
                "foundation/include/math/MathDoubleAvx2.hpp",
            ):
                # Note: identical bodies across DIFFERENT families (e.g. MathBackend vs MathDouble) would still match
                # if we used the same body, so verify within each family by checking no same-family match.
                found = audit_diff.find_source_clones(tmp_path, targets={target_rel: None})
                family_prefix = pathlib.PurePosixPath(target_rel).stem.replace("Avx2", "")
                same_family = [f for f in found if family_prefix in f.message]
                self.assertEqual(same_family, [], f"Math twin family {family_prefix} flagged: {same_family}")


if __name__ == "__main__":
    unittest.main()
