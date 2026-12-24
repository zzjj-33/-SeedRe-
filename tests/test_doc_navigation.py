"""Exercise the production documentation gate in isolated project fixtures."""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location("doc_gate", ROOT / "tools/check-docs.py")
gate = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(gate)


class NavigationTests(unittest.TestCase):
    def setUp(self):
        scratch = ROOT / "temp/scratch"
        scratch.mkdir(parents=True, exist_ok=True)
        self.tmp = tempfile.TemporaryDirectory(prefix="doc-navigation-", dir=scratch)
        self.root = Path(self.tmp.name)
        self.write("src/common/version.h", '#define SEEDRECOVER_VERSION "1.0.0.74"\n#define SEEDRECOVER_CONTRACT_VERSION 1\n')
        self.write("src/boot/task.cpp", '"action="\n')
        self.write("bootfiles/zjrestore-lite.sh", "ZJ_CONTRACT=1\nget_task action\n")
        self.write("bootfiles/alpine/init", "ZJ_CONTRACT=1\n")
        self.write("AGENTS.md", "contract_version=1\n[guide](docs/guide.md)\n### 13.1 Rules\n[coverage](docs/44-铁律与门禁覆盖.md)\nPIT-269\n### 13.2 History\n")
        self.write("docs/04-跨层契约.md", "contract_version=1\n")
        self.write("docs/25-PIT坑位册.md", "contract_version=1\n### PIT-269\n")
        self.write("docs/guide.md", "[source](../src/boot/task.cpp)\n")
        self.write("tests/example.cpp", "TEST(example) {}\n")
        self.write("docs/44-铁律与门禁覆盖.md", "| [PIT-269](25-PIT坑位册.md#pit-269) | 局部自动 | [test](../tests/example.cpp) | boundary |\n")
        self.write("docs/45-外部资产复核记录.md", "# Assets\n")
        self.index = "".join("| [%s](%s) | 当前资料 | explanation |\n" % (p.name, p.name)
                             for p in sorted((self.root / "docs").glob("*.md")))
        self.write("docs/README.md", self.index)
        self.saved = (gate.ROOT, gate.VERSION_H, gate.TASK_CPP, gate.RESCUE, gate.DOCS_CONTRACT)
        gate.ROOT = self.root
        gate.VERSION_H = self.root / "src/common/version.h"
        gate.TASK_CPP = self.root / "src/boot/task.cpp"
        gate.RESCUE = [self.root / "bootfiles/zjrestore-lite.sh", self.root / "bootfiles/alpine/init"]
        gate.DOCS_CONTRACT = [self.root / "AGENTS.md", self.root / "docs/04-跨层契约.md", self.root / "docs/25-PIT坑位册.md"]

    def tearDown(self):
        gate.ROOT, gate.VERSION_H, gate.TASK_CPP, gate.RESCUE, gate.DOCS_CONTRACT = self.saved
        gate.fails.clear()
        self.tmp.cleanup()

    def write(self, rel, text):
        p = self.root / rel
        p.parent.mkdir(parents=True, exist_ok=True)
        p.write_text(text, encoding="utf-8")

    def run_gate(self):
        gate.fails.clear()
        with contextlib.redirect_stdout(io.StringIO()):
            return gate.main()

    def test_valid_navigation_does_not_change_contract_gate(self):
        self.assertEqual(self.run_gate(), 0)

    def test_missing_root_link_is_rejected(self):
        with (self.root / "AGENTS.md").open("a", encoding="utf-8") as f:
            f.write("[lost](docs/lost.md)\n")
        self.assertEqual(self.run_gate(), 1)

    def test_unlisted_document_is_rejected(self):
        self.write("docs/unlisted.md", "new undocumented topic\n")
        self.assertEqual(self.run_gate(), 1)

    def test_current_topic_missing_source_is_rejected(self):
        self.write("docs/guide.md", "[lost source](../tests/lost.cpp)\n")
        self.assertEqual(self.run_gate(), 1)

    def test_rule_without_mapping_is_rejected(self):
        self.write("docs/44-铁律与门禁覆盖.md", "# No rules\n")
        self.assertEqual(self.run_gate(), 1)

    def test_missing_regression_reference_is_rejected(self):
        (self.root / "tests/example.cpp").unlink()
        self.assertEqual(self.run_gate(), 1)

    def test_history_links_do_not_force_old_artifacts_to_exist(self):
        self.write("docs/old.md", "[old artifact](../removed-old.exe)\n")
        self.write("docs/README.md", self.index + "| [old.md](old.md) | 历史证据 | old version only |\n")
        self.assertEqual(self.run_gate(), 0)

    def test_existing_document_outside_workspace_is_rejected(self):
        target = Path(os.path.relpath(ROOT / "AGENTS.md", self.root / "docs")).as_posix()
        self.assertTrue((self.root / "docs" / target).is_file())
        self.write("docs/guide.md", "[outside](%s)\n" % target)
        self.assertEqual(self.run_gate(), 1)

    def test_unknown_category_cannot_bypass_current_link_checks(self):
        self.write("docs/README.md", self.index.replace("当前资料", "unknown-category"))
        self.assertEqual(self.run_gate(), 1)

    def test_mapping_cannot_point_to_a_different_pit_anchor(self):
        p = self.root / "docs/44-铁律与门禁覆盖.md"
        p.write_text(p.read_text(encoding="utf-8").replace("#pit-269", "#pit-999"), encoding="utf-8")
        self.assertEqual(self.run_gate(), 1)

    def test_rule_size_limit_is_measured_in_bytes(self):
        p = self.root / "AGENTS.md"
        # Keep all valid navigation/contract text so only the size changes.
        # 35,000 字节硬上限：写满 60KB 必须被拒绝。
        p.write_text(p.read_text(encoding="utf-8") + "\n" + "字" * 20000, encoding="utf-8")
        self.assertEqual(self.run_gate(), 1)


if __name__ == "__main__":
    unittest.main()
