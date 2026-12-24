"""冷备份救援脚本契约：排除项走 --config，目标覆盖需显式同意。

2026-12-01 现场发现 `zjrestore-lite.sh` 使用 wimlib-imagex 不支持的
`--exclude=`，冷备份会在采集第一步失败；同时目标同名镜像需要在任务里
带 `backup_overwrite=1` 才能替换。这里锁住脚本与任务字段，不执行真实采集。

2026-12-05 补充：冷备每 20 秒心跳从 wimlib 输出取最后一个 `(NN%)`；还原
流程在长操作前要有中文里程碑（用户要求每不超过 50 行/长停顿有中文）。
"""
import re
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
LITE = ROOT / 'bootfiles' / 'zjrestore-lite.sh'
TASK = ROOT / 'src' / 'boot' / 'task.cpp'
OPS = ROOT / 'src' / 'app' / 'ops_staged.cpp'

# 还原流程的中文里程碑：顺序与脚本里的实际长操作对应（不按行号硬编码）。
RESTORE_MILESTONES = [
    ('正在扫描镜像, 请稍候...', '\nscan_image\n'),
    ('正在处理镜像, 请稍候...', '\nunlock_image\n'),
    ('正在扫描系统文件, 请稍候...', '"$WIMLIB" extract'),
    ('正在保存启动菜单, 请稍候...', 'zj_boot_stash /tmp/zj_pre'),
    ('正在恢复启动菜单, 请稍候...', 'MENU: payload restored to new root'),
    ('正在清除目标分区, 请稍候...', 'keep existing NTFS'),
    ('正在处理目标分区', 'timeout 300 mkntfs'),
    ('正在写入系统文件', 'run_apply "$APPLY_TGT"'),
    ('正在处理系统文件, 请稍候...', 'boot cleanup: deployed'),
    ('正在修复启动', 'BFM=/tmp/zj_bf'),
    ('正在修复系统启动, 请稍候...', 'zj_repair_boot_region "$TARGET_DEV"'),
    ('正在扫描启动分区, 请稍候...', '\ndisable_staged_entry\n'),
    ('正在恢复启动分区, 请稍候...', 'restore esp fix (copy)'),
    ('正在恢复系统文件, 请稍候...', 'ea fix: copy'),
]
# 完成提示出现在长操作之后，不参与“先有文案再有动作”的顺序断言。
RESTORE_COMPLETIONS = ['启动文件已处理']


def last_percent(output):
    """与脚本里的 tail/tr/sed/tail 同口径：取最后一个 (NN%)。"""
    ms = re.findall(r'\(([0-9][0-9]*)%\)', output.replace('\r', '\n'))
    return ms[-1] if ms else ''


class ColdBackupScript(unittest.TestCase):
    def test_capture_uses_supported_config_file(self):
        text = LITE.read_text(encoding='utf-8')
        self.assertIn('--config="$BK_CFG"', text)
        self.assertNotIn('--exclude=', text)
        self.assertIn('[ExclusionList]', text)
        self.assertIn('\\Windows\\servicing\\Sessions\\Sessions.back.xml', text)
        self.assertIn('backup_overwrite', text)
        self.assertIn('backup-target-exists', text)

    def test_capture_uses_ntfs_volume_mode_not_mounted_directory(self):
        """冷备必须从块设备采集，目录模式会丢 ACL/ADS/重解析点。"""
        text = LITE.read_text(encoding='utf-8')
        self.assertIn('"$WIMLIB" capture "$TARGET_DEV" "$BK_TMP"', text)
        self.assertNotIn('"$WIMLIB" capture "$BK_SRC/"', text)
        self.assertIn('backup-source-busy', text)
        self.assertIn('mode=ntfs-volume', text)
        self.assertIn('ACL/reparse/named streams preserved', text)
        # 源卷挂载目录变量不应再被创建/使用
        self.assertNotIn('BK_SRC=/tmp/zj_bk_src', text)

    def test_task_carries_overwrite_consent(self):
        task = TASK.read_text(encoding='utf-8')
        ops = OPS.read_text(encoding='utf-8')
        self.assertIn('backup_overwrite=', task)
        self.assertIn('backupOverwrite', task)
        self.assertIn('t.backupOverwrite = req.overwrite', ops)

    def test_cold_backup_heartbeat_reports_last_percentage(self):
        text = LITE.read_text(encoding='utf-8')
        self.assertIn('tail -c 65536 /tmp/zj_bk_capture.out', text)
        self.assertIn("tr '\\r' '\\n'", text)
        self.assertIn("sed -n 's/.*(\\([0-9][0-9]*\\)%).*/\\1/p'", text)
        self.assertIn('say2 "正在写入镜像 ${_bkpct}%, 请稍候..."', text)
        self.assertIn('say2 "正在写入镜像, 请稍候..."', text)
        # 取最后一个百分比：CR 原地刷新里前面的旧值不能盖住新值。
        self.assertEqual(last_percent('7% (12%) ... (45%) done'), '45')
        self.assertEqual(
            last_percent('Extracting file data:\r1% (3%)\r2% (87%)'), '87')
        self.assertEqual(last_percent('scanning files (no percent yet)'), '')
        self.assertEqual(last_percent(''), '')

    def test_restore_flow_has_chinese_milestones_before_long_steps(self):
        text = LITE.read_text(encoding='utf-8')
        for message, anchor in RESTORE_MILESTONES:
            self.assertIn(message, text)
            message_at = text.index(message)
            anchor_at = text.index(anchor)
            # 文案可能写在函数定义里、在调用之前执行；同段内只要求先后。
            self.assertLess(message_at, anchor_at,
                            f'{message!r} should precede {anchor!r}')
        for message in RESTORE_COMPLETIONS:
            self.assertIn(message, text)


if __name__ == '__main__':
    unittest.main()
