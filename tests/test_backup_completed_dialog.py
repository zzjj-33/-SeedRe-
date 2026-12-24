"""备份完成弹窗的定稿：只保留「确定 / 打开镜像位置」。

用户 2026-12-01 明确否决「用于还原」：刚备份完马上又还原是多此一举。
本回归直接扫描生产源码，防止按钮、三选对话框或死译文键被重新加回来。
"""
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
NOTICE = ROOT / 'src' / 'gui' / 'main_form_notice.cpp'
I18N = ROOT / 'tools' / 'i18n-en.py'


def function_body(source, signature):
    start = source.index(signature)
    end = source.index('\n}\n', start)
    return source[start:end]


class BackupCompletedDialog(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = NOTICE.read_text(encoding='utf-8')
        cls.body = function_body(cls.source, 'void CMainForm::ShowBackupCompleted(')

    def test_only_confirm_and_open_location(self):
        self.assertIn('Ask2(', self.body)
        self.assertNotIn('Ask3(', self.body)
        self.assertIn('打开镜像位置', self.body)
        self.assertIn('ShellExecuteW', self.body)

    def test_use_for_restore_is_gone(self):
        self.assertNotIn('用于还原', self.body)
        self.assertNotIn('用于还原', self.source)
        self.assertNotIn('用于还原', I18N.read_text(encoding='utf-8'))


if __name__ == '__main__':
    unittest.main()
