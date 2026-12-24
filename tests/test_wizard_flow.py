"""The actual review gate and interactive control layout must ship together."""
from pathlib import Path
from xml.etree import ElementTree as ET
import unittest

ROOT = Path(__file__).resolve().parents[1]


class WizardFlow(unittest.TestCase):
    def test_separate_tasks_and_review(self):
        skin = ET.parse(ROOT/'skin/main.xml')
        nodes = {n.get('name'): n for n in skin.iter() if n.get('name')}
        for key in ('InstallTask', 'RestoreTask', 'BackupTask', 'BackBtn', 'NextBtn',
                    'Acknowledge', 'MainAction', 'MoreBtn', 'AdvancedBtn'):
            self.assertIn(key, nodes.keys())
        for key in ('MainAction','Silent','Acknowledge','PartitionBox','ImagePath','NoteInput'):
            self.assertEqual(nodes[key].get('visible'), 'false')
        self.assertIsNone(nodes['MainAction'].get('shortcut'))
        self.assertEqual(nodes['MainAction'].get('enabled'), 'false')
        self.assertNotIn('ModeRestore', nodes)

    def test_isolated_pack_and_no_system_maintenance_during_pack(self):
        cli=(ROOT/'src/cli/main.cpp').read_text(encoding='utf-8')
        begin=cli.index('if (args[0] == "version") return CmdVersion();')
        start=cli.index('if (args[0] == "pack-self"',begin)
        self.assertLess(start,cli.index('seedrecover::LogBaseDir()',begin))
        self.assertLess(start,cli.index('seedrecover::EnsureTempDir()',begin))

    def test_no_protection_bypass_and_prompt_before_retry(self):
        for f in ('main_form_bootmenu.cpp','main_form.cpp'):
            code=(ROOT/'src/gui'/f).read_text(encoding='utf-8')
            self.assertFalse(any(x in code for x in ('请退出该防护','退出安全软件后重试')))
            self.assertIn('请保持安全防护开启',code)
            self.assertNotIn('StartRepairBoot(/*confirm=*/false)',code)

    def test_verify_has_its_own_main_button(self):
        skin = ET.parse(ROOT/'skin/main.xml')
        nodes = {n.get('name'): n for n in skin.iter() if n.get('name')}
        self.assertIn('CheckOnlyBtn', nodes.keys())
        self.assertEqual(nodes['CheckOnlyBtn'].get('role'),'primary')
        self.assertEqual(nodes['CheckOnlyBtn'].get('visible'),'false')
        self.assertEqual(nodes['CheckOnlyBtn'].get('pos'),nodes['NextBtn'].get('pos'))

    def test_execute_requires_revalidation(self):
        cpp = (ROOT/'src/gui/main_form_notice.cpp').read_text(encoding='utf-8')
        notify = cpp[cpp.index('void CMainForm::Notify('):]
        self.assertIn('canRun()', notify)
        self.assertLess(notify.index('canRun()'), notify.index('StartRestore();'))
        self.assertIn('IsVisible()', notify)
        self.assertIn('IsEnabled()', notify)
        self.assertIn('SyncWizardState()', notify)

    def test_final_confirmations_include_the_complete_binding(self):
        source = (ROOT/'src/gui/main_form_restore.cpp').read_text(encoding='utf-8')
        for method in ('AskRebootRestoreConfirm', 'AskInPlaceRestoreConfirm'):
            start=source.index('bool CMainForm::'+method+'(')
            body=source[start:source.index('\n}',start)]
            self.assertIn('WizardView().details(m_flow.task)',body)
            self.assertIn('wizard::Task::Install',body)
            self.assertIn('取消',body)
        ui = (ROOT/'src/gui/wizard_view.cpp').read_text(encoding='utf-8')
        info=ui[ui.index('std::wstring View::details('):ui.index('Item row(')]
        for field in ('partDetail','part','path','image','note','settings(t)'):
            self.assertIn(field,info)

    def test_no_stale_drop_or_hidden_edits(self):
        image = (ROOT/'src/gui/main_form_image.cpp').read_text(encoding='utf-8')
        self.assertIn('acceptDrop()', image)
        ui = (ROOT/'src/gui/main_form_ui.cpp').read_text(encoding='utf-8')
        self.assertIn('Page::File', ui[ui.index('void CMainForm::SyncImagePathFromUi()'):])
        self.assertIn('m_lastLoadedWim == m_wimPath', ui)
        self.assertIn('SelectedImageDesc()', ui)
        self.assertIn('BackupSourceRoot', ui)


if __name__ == "__main__":
    unittest.main()
