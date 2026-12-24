"""Check all 25 original affordances in the new toolbox and task pages."""
import re
import unittest
from pathlib import Path
from xml.etree import ElementTree as ET

ROOT=Path(__file__).resolve().parents[1]
GUI=ROOT/'src/gui'
NODES={c.get('name'):c for c in ET.parse(ROOT/'skin/main.xml').iter() if c.get('name')}

class ToolboxTextTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.menu_text=(GUI/'main_form_bootmenu.cpp').read_text(encoding='utf-8')
        cls.tools_text=(GUI/'main_form_tools.cpp').read_text(encoding='utf-8')
        cls.view=(GUI/'wizard_view.cpp').read_text(encoding='utf-8')
        cls.notice=(GUI/'main_form_notice.cpp').read_text(encoding='utf-8')

    def test_toolbox_commands_have_labels_and_explanations(self):
        labels={
            1:'打包诊断日志',2:'修复 Windows 启动',7:'导出硬盘驱动',
            8:'把本程序打包成单文件',9:'把本程序解压到文件夹',12:'查看待执行任务',
            13:'返回上一个系统',14:'查看旧系统文件',15:'整理启动菜单',
            16:'删除本程序',17:'删除旧日志',18:'从 ISO 提取安装文件',
            21:'删除保留的旧系统',24:'设置开机快捷键',25:'检查更新',
            101:'镜像与驱动',102:'开机与修复',103:'旧系统与待办任务',104:'程序与诊断',
            105:'清理与卸载',1040:'检查镜像是否完整'
        }
        for cmd,label in labels.items():
            with self.subTest(cmd=cmd):
                items=re.findall(r'\{'+str(cmd)+r',L"\w+",Tr\(L"([^"]+)"\),([^}]+)\}',self.view)
                self.assertEqual(len(items),1)
                self.assertEqual(items[0][0],label)
                self.assertIn('Tr(L"',items[0][1])
                self.assertNotIn('...',items[0][0])
                if cmd<100:
                    self.assertRegex(self.menu_text, r'cmd\s*==\s*'+str(cmd)+r'\b')
        # Commands 3/23 are mutually exclusive. Inspection uses a dedicated read-only page.
        self.assertIn('v.installed?3:1030',self.view)
        self.assertIn('Tr(L"移除开机恢复入口"):Tr(L"添加开机恢复入口")',self.view)
        self.assertIn('wizard::Task::Boot : wizard::Task::Verify',self.menu_text)
        self.assertIn('!m_bootUi.valid || !m_bootUi.installed',self.menu_text)
        self.assertIn('!m_bootUi.valid || m_bootUi.installed',self.menu_text)
        self.assertIn('RunToolCommand(23)',self.notice)
        self.assertIn('!v.portable}',self.view)
        self.assertIn(',v.portable}',self.view)
        self.assertIn(',v.retained,true}',self.view)
        self.assertIn(',v.canReturn}',self.view)
        self.assertIn('v.bootKnown}',self.view)
        self.assertEqual({i for i in labels if i<100}|{3,4,5,6,10,11,19,20,22,23},set(range(1,26)))

    def test_task_specific_choices_and_execution_guards(self):
        for cmd,control in ((4,'VerifyBtn'),(5,'MethodBox'),(6,'EncryptBtn'),
                            (10,'VerifyCheck'),(11,'UsbCheck'),(19,'MethodBox'),
                            (20,'MethodBox'),(22,'Universal'),(23,'BootCheck')):
            with self.subTest(cmd=cmd):
                self.assertEqual(NODES[control].get('visible'),'false')
                self.assertIn('L"'+control+'"',self.notice)
                if cmd in (4,5,6,11,20,23):
                    self.assertIn('RunToolCommand('+str(cmd)+')',self.notice)
        self.assertIn('m_backupCold=method==1 || method==4',self.notice)
        self.assertIn('m_restoreVerifyImage=wizard::checked',self.notice)
        self.assertIn('v.append()',self.notice)
        self.assertIn('v.reboot()',self.notice)
        methods=[c.get('text') for c in NODES['MethodBox'].findall('TextItem')]
        self.assertEqual(methods,['正常备份（系统快照）','离线备份（PE 或未使用的分区）',
            '重启后备份当前系统','向已有备份追加时间点','向已有备份追加时间点（离线）'])
        self.assertIn('开始前完整检查镜像',NODES['VerifyCheck'].get('text'))
        self.assertIn('Windows 10/11',NODES['Universal'].get('text'))
        self.assertIn('USB',NODES['UsbCheck'].get('text'))
        self.assertIn('只添加开机恢复入口',NODES['BootCheck'].get('text'))

    def test_single_file_driver_export_requires_extraction(self):
        # 只检查"单文件分支"那段：必须提示 Drivers / 解压 / 运行解压后的程序。
        start = self.tools_text.find("void CMainForm::ExportDriversFlow()")
        self.assertGreaterEqual(start, 0)
        end = self.tools_text.find("const std::wstring root", start)
        self.assertGreater(end, start)
        branch = self.tools_text[start:end]
        self.assertIn("IsPortableRuntime()", branch)
        self.assertIn("Drivers", branch)
        self.assertIn("把本程序解压到文件夹", branch)
        self.assertIn("SeedRecoverUI.exe", branch)
        self.assertIn("把本程序打包成单文件", branch)
        self.assertIn("Ask2", branch)
        # 旧的"导出后重打包成 <用户名>加驱动.exe"路径已经移除。
        self.assertNotIn("ExportDriversPortableFlow", self.tools_text)
        self.assertNotIn("加驱动", self.menu_text)


if __name__ == "__main__":
    unittest.main(verbosity=2)
