"""Design-space geometry checks for the 1500x903 main skin (runtime scales by DPI)."""
import unittest
import struct
import itertools
import xml.etree.ElementTree as ET
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SKIN = ET.parse(ROOT / 'skin' / 'main.xml').getroot()
NODES = {node.get('name'): node for node in SKIN.iter() if node.get('name')}


def rect(name):
    return tuple(map(int, NODES[name].attrib['pos'].split(',')))


def contains(outer, inner):
    l, t, r, b = outer
    x, y, z, w = inner
    return l <= x < z <= r and t <= y < w <= b


class MainSkinGeometry(unittest.TestCase):
    def test_gui_layout_pixels_are_not_virtualized(self):
        manifest = ET.parse(ROOT / 'src' / 'gui' / 'SeedRecoverUI.manifest').getroot()
        legacy = '{http://schemas.microsoft.com/SMI/2005/WindowsSettings}dpiAware'
        modern = '{http://schemas.microsoft.com/SMI/2016/WindowsSettings}dpiAwareness'
        self.assertEqual(manifest.findtext(f'.//{legacy}'), 'true/pm')
        self.assertEqual(manifest.findtext(f'.//{modern}'), 'PerMonitorV2, PerMonitor')
        level = manifest.find('.//{urn:schemas-microsoft-com:asm.v3}requestedExecutionLevel')
        self.assertEqual(level.get('level'), 'requireAdministrator')

    def test_main_layout_and_navigation(self):
        self.assertEqual(SKIN.get('size'), '1500,903')
        self.assertEqual(SKIN.get('mininfo'), '1500,903')
        bounds=(0,0,1500,903)
        controls=[c for c in SKIN.iter() if c.get('name') and c.get('pos')]
        self.assertEqual(len(controls),len({c.get('name') for c in controls}))
        for c in controls:
            self.assertTrue(contains(bounds,rect(c.get('name'))),c.get('name'))
        for id in ('InstallTask','RestoreTask','BackupTask','HomeBtn','MoreBtn','HelpBtn'):
            self.assertEqual(NODES[id].tag,'WizardRow')
            self.assertNotEqual(NODES[id].get('visible'),'false')
        tasks=[rect(id) for id in ('InstallTask','RestoreTask','BackupTask')]
        self.assertEqual(len({(l,r,b-t) for l,t,r,b in tasks}),1)
        self.assertEqual([b[1]-a[3] for a,b in zip(tasks,tasks[1:])],[18,18])
        self.assertEqual(len({rect(f'Step{i}')[0] for i in (1,2,3)}),1)
        self.assertGreater(rect('PageTitle')[0],rect('TaskName')[2])
        self.assertEqual(NODES['HomeBtn'].get('shortcut'),'H')
        self.assertEqual(NODES['MainAction'].get('enabled'),'false')
        self.assertIsNone(NODES['MainAction'].get('shortcut'))
        self.assertEqual(NODES['MainAction'].get('role'),'primary')

    def test_controls_have_room_in_every_step(self):
        # Only simultaneously visible controls participate. All coordinates are design pixels.
        pages=[
            'InstallTask RestoreTask BackupTask',
            'Row1 Row2 Row3 Row4 Row5',
            'Row1 Row2 Row3 Row4 BackBtn SiteLink',
            'FileLabel ImagePath BrowseBtn NoteLabel NoteInput FormatBox FormatLabel BackBtn NextBtn',
            'FileLabel ImagePath BrowseBtn NoteLabel ImageIndexBox SearchBtn IsoBtn VerifyBtn NextBtn',
            'FileLabel ImagePath BrowseBtn NoteLabel ImageIndexBox SearchBtn IsoBtn CheckOnlyBtn',
            'DriveLabel PartitionBox PartDetails UsbCheck RefreshBtn DriveHint BackBtn NextBtn',
            'ReviewPanel AdvancedBtn DetailsBtn Acknowledge BackBtn MainAction',
            'VerifyCheck Universal BootCheck Silent AdvancedHint DoneBtn',
            'MethodLabel MethodBox CpuLabel CpuCapBox EspChk EncryptBtn Silent AdvancedHint DoneBtn',
            'RunningTitle CpuLabel CpuCapBox Progress PostProgress PercentText RunningPath RunningHint',
        ]
        for page in pages:
            live=page.split()+['PageTitle','PageHint','StatusText','InfoIcon','MinBtn','CloseBtn']
            for x,y in itertools.combinations(live,2):
                a,b=rect(x),rect(y)
                self.assertTrue(a[2]<=b[0] or b[2]<=a[0] or a[3]<=b[1] or b[3]<=a[1],(x,y))
        for line in ('First','Second','Third','Fourth'):
            a,b=rect(line+'Label'),rect(line+'Value')
            self.assertTrue(contains(rect('ReviewPanel'),a))
            self.assertTrue(contains(rect('ReviewPanel'),b))
            self.assertLess(a[2],b[0])
        self.assertEqual(rect('NoteInput'),rect('ImageIndexBox'))
        self.assertEqual(rect('Progress')[0],rect('PostProgress')[0])
        self.assertGreaterEqual(rect('StatusText')[2]-rect('StatusText')[0],950)

    def test_supplementary_options_stay_collapsed(self):
        for key in ('Silent','BootCheck','BootMenuBtn','Universal','EspChk','CpuCapBox',
                    'MethodBox','VerifyCheck','EncryptBtn','Acknowledge','MainAction','UsbCheck'):
            self.assertEqual(NODES[key].get('visible'),'false',key)
        for key,count in (('FormatBox',3),('MethodBox',5),('CpuCapBox',4)):
            self.assertEqual(NODES[key].tag,'WizardCombo')
            items=NODES[key].findall('TextItem')
            self.assertEqual(len(items),count)
            self.assertTrue(all(int(c.get('fontsize'))>=22 for c in items))

    def test_custom_dialogs_scale_with_monitor_dpi(self):
        # 主界面已按 DPI 缩放；确认框/密码框/单实例框/原生进度窗和分区窗
        # 也必须使用同一显示器 DPI，不能停在 96-DPI 固定字号。
        gui = ROOT / 'src' / 'gui'
        for name in ('confirm_dlg.cpp', 'passwd_dlg.cpp', 'instance_dlg.cpp'):
            src = (gui / name).read_text(encoding='utf-8')
            self.assertIn('m_scale', src, name)
            self.assertIn('ScaleDialogControlTree', src, name)
        iso = (gui / 'iso_progress_dlg.cpp').read_text(encoding='utf-8')
        self.assertIn('DialogScale(owner)', iso)
        self.assertIn('state->scale', iso)
        self.assertIn('S(st, 428)', iso)
        initdisk = (gui / 'initdisk_dlg.cpp').read_text(encoding='utf-8')
        self.assertIn('DialogScale(owner)', initdisk)
        self.assertIn('ScaleNativeDialog(hwnd, scale, ctx.font)', initdisk)
        self.assertIn('S(&ctx, 360)', initdisk)
        main = (gui / 'main_win.cpp').read_text(encoding='utf-8')
        self.assertIn('DialogScale(owner)', main)
        self.assertIn('g_delScale', main)
        self.assertIn('native_style::centered(owner,DS(480),DS(220)', main)
        self.assertIn('native_style::button',main)
        self.assertIn('native_style::button',iso)
        self.assertIn('&scale', main)
        self.assertIn('ScaleNativeDialog', (gui / 'ui_skin.h').read_text(encoding='utf-8'))

    def test_dist_skin_matches_source_when_present(self):
        # dist\x64\SeedRecoverUI.exe 的 AppDir() 是 dist，运行时读 dist\skin；
        # 只 build 不 package 时很容易留下旧皮肤（2026-12-02 用户现场）。
        dist_dir = ROOT / 'dist' / 'skin'
        if not dist_dir.is_dir():
            self.skipTest('dist/skin absent (not packaged)')
        for src in sorted((ROOT / 'skin').iterdir()):
            if not src.is_file():
                continue
            dst = dist_dir / src.name
            if not dst.exists():
                continue
            self.assertEqual(dst.read_bytes(), src.read_bytes(), src.name)

    def test_legacy_assets_intact_but_not_loaded_in_the_wizard(self):
        expected = {
            'main-chrome.png': (1500, 906),
            'top-100.png': (876, 70),
            'top-200.png': (1500, 110),
            'top-fixed-100.png': (874, 79),
            'top-fixed-200.png': (1500, 128),
            'bottom-band.png': (1496, 30),
            'top-band.png': (1496, 30),
        }
        for name, size in expected.items():
            with (ROOT / 'skin' / name).open('rb') as image:
                header = image.read(24)
            self.assertEqual(header[:8], b'\x89PNG\r\n\x1a\n')
            self.assertEqual(struct.unpack('>II', header[16:24]), size)
        for tag in ('TopArt','TopBand','BottomArt','SegHost','ReferenceFallback'):
            self.assertIsNone(SKIN.find('.//'+tag))
        for key in ('ModeBackup','ModeRestore'):
            self.assertNotIn(key,NODES)
        self.assertEqual(SKIN.find('ReferenceFrame').get('inset'),'1,1,1,1')
        self.assertEqual(NODES['Brand'].tag,'WizardIcon')
        self.assertEqual(NODES['VersionLabel'].tag,'SkinLabel')

    def test_partition_is_a_live_combo_and_selection_does_not_overlap_hints(self):
        row=rect('PartitionBox')
        self.assertEqual(NODES['PartitionBox'].tag,'PartitionCombo')
        self.assertGreaterEqual(row[3]-row[1],125)
        self.assertGreaterEqual(row[1]-rect('DriveLabel')[3],10)
        self.assertGreaterEqual(rect('PartDetails')[1]-row[3],10)
        self.assertGreaterEqual(row[2]-row[0],1000)
        self.assertEqual(NODES['ImageIndexBox'].tag,'WizardCombo')

    def test_demo_uses_as_invoker_and_no_recovery_components(self):
        manifest=ET.parse(ROOT/'tests/wizard_preview.manifest').getroot()
        level=manifest.find('.//{urn:schemas-microsoft-com:asm.v3}requestedExecutionLevel')
        self.assertEqual(level.get('level'),'asInvoker')
        make=(ROOT/'Makefile').read_text(encoding='utf-8')
        demo=make[make.index('.PHONY: wizard-demo'):make.index('.PHONY: wizard-test')]
        for obj in ('APP_LIB','GUI_OBJS','main_form','-l:libwim','src/boot/','src/disk/'):
            self.assertNotIn(obj,demo)
        for obj in ('wizard_paint.o','wizard_view.o','ui_skin.o','preview_rc.o'):
            self.assertIn(obj,demo)


if __name__ == '__main__':
    unittest.main()
