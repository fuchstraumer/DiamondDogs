"""Self-tests for scripts/dev/audit_diff.py using planted violations and clean controls."""

from __future__ import annotations

import pathlib
import sys
import unittest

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
        ]

        for path, code, expected_rule in cases:
            with self.subTest(rule=expected_rule):
                findings = audit_diff.audit_file_text(path, code, changed_lines=None, check_guard=False)
                rule_ids = {f.rule_id for f in findings if f.severity == "FLAG"}
                self.assertIn(expected_rule, rule_ids, f"Expected {expected_rule} in {findings}")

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

    def test_diff_hunk_filtering_ignores_untouched_legacy_lines(self) -> None:
        text = "int m_legacy = 0;\nint clean = 1;\n"
        findings = audit_diff.audit_file_text(
            "modules/World/src/Legacy.cpp",
            text,
            changed_lines={2},
            check_guard=False,
        )
        self.assertEqual(findings, [])


if __name__ == "__main__":
    unittest.main()
