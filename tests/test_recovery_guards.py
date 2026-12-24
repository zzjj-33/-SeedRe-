"""静态守卫：复审后补的安全边界，避免回退到“整目录/晚到结果/强杀残留”。"""
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


class RecoveryGuards(unittest.TestCase):
    def test_self_delete_keeps_user_files_and_reports_spawn_failure(self):
        src = (ROOT / 'src/gui/main_win.cpp').read_text(encoding='utf-8')
        self.assertIn('kOwnedFiles', src)
        self.assertIn('api-ms-win-*.dll', src)
        self.assertIn('user files kept', src)
        self.assertNotIn('rmdir /s /q \\" + dir +', src)
        self.assertIn('bool SeedRecoverSelfDeleteScoped', src)
        gui = (ROOT / 'src/gui/main_form_bootmenu.cpp').read_text(encoding='utf-8')
        self.assertIn('if (!SeedRecoverSelfDeleteScoped', gui)
        self.assertIn('DirOnlyHasOwnedEntries', src)
        self.assertIn('程序文件将在退出后删除；含其他文件的子目录会保留', gui)
        self.assertNotIn('L"Drivers", L"bootfiles"', src)

    def test_cold_backup_cancel_only_removes_own_task(self):
        ops = (ROOT / 'src/app/ops_staged.cpp').read_text(encoding='utf-8')
        boot = (ROOT / 'src/boot/task.cpp').read_text(encoding='utf-8')
        self.assertIn('RemoveColdTaskArtifacts', ops)
        self.assertIn('onlyTaskId', boot)
        self.assertIn('CleanupStrayContracts(rootLog, taskId)', ops)
        cold = ops.split('int StageColdBackup', 1)[1]
        # 取消路径只清本次任务；用户明确选择「强行继续」的旧契约清理在
        # 另一个分支，不能把两者混为一谈。
        cancel = cold.split('const auto cancelBeforeArm', 1)[1].split('};', 1)[0]
        self.assertNotIn('CleanupStrayContracts(clog);', cancel)
        self.assertIn('forceStrayContracts', cold)

    def test_partition_plan_requires_a_second_explicit_confirmation(self):
        source=(ROOT/'src/gui/main_form_image.cpp').read_text(encoding='utf-8')
        flow=source[source.index('void CMainForm::ContinueInitDiskWizard'):source.index('void CMainForm::StartRepairBoot')]
        self.assertLess(flow.index('const seedrecover::PartInitPlan plan'),flow.index('确认清空硬盘'))
        self.assertLess(flow.index('确认清空硬盘'),flow.index('m_busy = true'))
        self.assertIn('Tr(L"清空并创建分区"),false)!=1) return;',flow)
        for field in ('plan.diskIndex','diskName','plan.diskSizeBytes','plan.systemGb','plan.scheme','plan.createData'):
            self.assertIn(field,flow)

    def test_cold_backup_overwrite_keeps_old_until_commit(self):
        # Release sources omit the private VM staging directory. Always verify
        # the actual shipped script and the source, plus a VM copy when present.
        import runpy
        check=runpy.run_path(str(ROOT/'tools/check-shell.py'))
        contents=check['_cpio_members'](ROOT/check['INITRAMFS_PATH'])
        script_name=next(k for k,v in check['INITRAMFS_MEMBERS'].items()
                         if v=='bootfiles/zjrestore-lite.sh')
        sources=[(ROOT/'bootfiles/zjrestore-lite.sh').read_text(encoding='utf-8'),
                 contents[script_name].decode('utf-8')]
        self.assertEqual(sources[0],sources[1])
        vm=ROOT/'tools/vmtest/base/alpine-stage/zjrestore-lite.sh'
        if vm.exists():
            sources.append(vm.read_text(encoding='utf-8'))
        for script in sources:
            self.assertIn('BK_OLD="$BK_IMG.zjold.$$"', script)
            self.assertIn('old image restored', script)
            self.assertNotIn('rm -f "$BK_IMG"\n', script)

    def test_legacy_esp_rescue_payload_is_reclaimed(self):
        # 2026-12-06 现场：ESP 还有 EFI\ZJRESTORE 旧载荷（~29.6MB），新版本
        # 只认 EFI\SeedRecover，空间检查误报不足。迁移代码必须有明确识别条件，
        # 且先抄旧日志再删，第三方同名目录不能动。
        uefi = (ROOT / 'src/boot/uefi.cpp').read_text(encoding='utf-8')
        self.assertIn('ReclaimLegacyRescuePayloads', uefi)
        self.assertIn('LooksLikeLegacyRescuePayload', uefi)
        self.assertIn('ZJRESTORE', uefi)
        self.assertIn('legacy rescue payload reclaimed total', uefi)
        self.assertIn('legacy-esp', uefi)
        self.assertIn('CopyLegacyRescueLogs', uefi)
        self.assertIn('kernel && initrd', uefi)

    def test_cold_backup_stray_contracts_offer_force_continue(self):
        # 2026-12-06 用户定稿：C 盘有旧任务/旧契约时不再硬拒绝；确认框给
        # 「取消 / 强行继续」，只有用户明确选择才清旧任务并继续。
        ops = (ROOT / 'src/app/ops.h').read_text(encoding='utf-8')
        staged = (ROOT / 'src/app/ops_staged.cpp').read_text(encoding='utf-8')
        backup = (ROOT / 'src/gui/main_form_backup.cpp').read_text(encoding='utf-8')
        header = (ROOT / 'src/gui/main_form.h').read_text(encoding='utf-8')
        self.assertIn('bool forceStrayContracts = false;', ops)
        self.assertIn('cold backup force: cleaned', staged)
        self.assertIn('if (!req.forceStrayContracts)', staged)
        self.assertIn('HasStrayContracts(&stray)', backup)
        self.assertIn('强行继续', backup)
        self.assertIn('m_workerColdForceStray = forceStray', backup)
        self.assertIn('m_workerColdForceStray = false;', header)

    def test_rollback_removes_seedrecover_subdir_contracts(self):
        task = (ROOT / 'src/boot/task.cpp').read_text(encoding='utf-8')
        self.assertIn('DeleteTaskFilesInSeedRecoverDirs', task)
        self.assertIn('SeedRecover-logs', task)
        self.assertIn('if (onlyTaskId.empty())', task)
        self.assertIn('removed SeedRecover task file:', task)
        init = (ROOT / 'bootfiles/alpine/init').read_text(encoding='utf-8')
        # 没有主契约时，一次性 conf 不能复活。
        self.assertIn('_cmenu', init)
        self.assertIn('[ "$_cmenu" = "1" ] || return 1', init)

    def test_cold_backup_live_bcd_and_rollback(self):
        ops = (ROOT / 'src/app/ops_staged.cpp').read_text(encoding='utf-8')
        bcd = (ROOT / 'src/boot/bcd.cpp').read_text(encoding='utf-8')
        self.assertIn('BCD-before-cold-backup', ops)
        self.assertIn('BcdBackupStoreOrExport', ops)
        self.assertIn('AcquireEspRoot(espRoot, guidMatched, blog', ops)
        self.assertIn('live store as rollback backup', bcd)
        self.assertIn('BcdBootmgrTransaction bcdTxn', ops)
        self.assertIn('UefiBootTransaction uefiTxn', ops)
        self.assertIn('BcdDeleteActiveEntry', ops)
        self.assertIn('bool BcdDeleteActiveEntry', bcd)

    def test_old_system_delete_excludes_interrupted_fallback(self):
        menu = (ROOT / 'src/gui/main_form_bootmenu.cpp').read_text(encoding='utf-8')
        self.assertIn('!it.oldWindows || !it.rootIntact || it.siblingNew', menu)

    def test_uefi_hotkey_crc_and_delete_order_are_wired(self):
        uefi = (ROOT / 'src/boot/uefi.cpp').read_text(encoding='utf-8')
        # 重写 Boot#### 后必须刷新 Key#### 的 CRC，否则固件判热键无效。
        build = uefi.index('if (!BuildAndWrite(num, espSig')
        sync = uefi.index('SyncUefiHotkey(num, hlog)', build)
        self.assertLess(build, sync)
        # 安装去重：先把热键迁到保留项，再删旧 Boot####。
        repoint = uefi.index('RepointHotkeys((int)v, num, hlog)')
        remove = uefi.index('RemoveEntryNum((int)v', repoint)
        self.assertLess(repoint, remove)
        # 删除入口必须先摘 Key####（函数体内顺序）。
        remove_fn = uefi.index('bool RemoveEntryNum(')
        hotkeys = uefi.index('RemoveHotkeysForBootOption(num, hotlog)', remove_fn)
        order = uefi.index('ReadVar(L"BootOrder"', remove_fn)
        self.assertLess(hotkeys, order)

    def test_boot_menu_missing_image_does_not_start_old(self):
        init = (ROOT / 'bootfiles/alpine/init').read_text(encoding='utf-8')
        # 默认镜像先验证，再倒计时；用户改过名时不能把旧路径交给还原脚本。
        have = init.index('_me_have=0')
        countdown = init.index('read -t "$_me_wait" -r _me_ch', have)
        self.assertLess(have, countdown)
        self.assertIn('pick_other_image || return 1', init)
        self.assertIn('_po_check=$(conf_value image_rel_path)', init)
        self.assertIn('find_image "X:\\\\$_po_check"', init)

    def test_consolidate_no_loader_is_not_a_failure(self):
        ops = (ROOT / 'src/app/ops_boot.cpp').read_text(encoding='utf-8')
        self.assertIn('noLocalLoader', ops)
        self.assertIn('no local Windows loader matched', ops)
        self.assertIn('if (ok && !noLocalLoader)', ops)

    def test_bios_rescue_uses_framebuffer_for_chinese(self):
        grub = (ROOT / 'src/boot/grub.cpp').read_text(encoding='utf-8')
        # BIOS 下没有 fb0 时 zjlog 会按 PIT-247 走英文；用 VESA 帧缓冲让
        # fbcon 生效，中文才可用。升级旧 menu.lst 也要补上该参数。
        self.assertIn('vga=0x345 nvme_core.io_timeout=1 quiet loglevel=3', grub)
        self.assertIn('!FileHasUtf8(menu, "vga=0x345")', grub)

    def test_apply_progress_keeps_kernel_console_quiet(self):
        lite = (ROOT / 'bootfiles/zjrestore-lite.sh').read_text(encoding='utf-8')
        self.assertIn('_zj_printk_saved=$(cat /proc/sys/kernel/printk', lite)
        self.assertIn("printf '1 %s\\n' \"${_zj_printk_saved#* }\"", lite)
        lower = lite.index("printf '1 %s\\n' \"${_zj_printk_saved#* }\"")
        run = lite.index('run_apply "$APPLY_TGT"', lower)
        restore = lite.index('printf \'%s\\n\' "$_zj_printk_saved"', run)
        self.assertLess(lower, run)
        self.assertLess(run, restore)

    def test_empty_disk_picker_adapts_to_workarea(self):
        src = (ROOT / 'src/gui/initdisk_dlg.cpp').read_text(encoding='utf-8')
        self.assertIn('AdjustWindowRectEx(&adj', src)
        self.assertIn('native_style::workArea(owner)',src)
        style=(ROOT/'src/gui/native_style.h').read_text(encoding='utf-8')
        self.assertIn('GetMonitorInfoW',style)
        self.assertIn('SystemParametersInfoW(SPI_GETWORKAREA',style)
        self.assertIn('void LayoutPick(HWND hwnd, PickCtx* c)', src)
        self.assertIn('case WM_SIZE:', src)
        self.assertNotIn('const int w = 560, h = 368;', src)

    def test_cold_backup_uses_block_capture_and_keeps_wof_plugin(self):
        # 2026-12-06 现场：从 ntfs-3g 挂载目录采集会丢 ACL/ADS/重解析点，
        # 还原后回收站/开始菜单异常。冷备必须走 wimlib 的 NTFS 卷采集模式
        # （SOURCE=块设备）；WOF 文件按重解析点 + WofCompressedData 原样保存。
        # system-compression 插件仍随包保留，供其它只读挂载/检查使用。
        lite = (ROOT / 'bootfiles/zjrestore-lite.sh').read_text(encoding='utf-8')
        self.assertIn('backup source: block device (NTFS volume capture', lite)
        self.assertIn('"$WIMLIB" capture "$TARGET_DEV"', lite)
        self.assertNotIn('backup source mounted read-only', lite)
        self.assertNotIn('BK_SRC=/tmp/zj_bk_src', lite)
        self.assertTrue((ROOT / 'bootfiles/ntfs-plugin-80000017.so').is_file())
        build = (ROOT / 'tools/build-debian-rescue.py').read_text(encoding='utf-8')
        self.assertIn('ntfs-plugin-80000017.so', build)
        self.assertIn("usr/lib/ntfs-3g", build)

    def test_other_image_picker_scans_two_levels_and_keeps_default_candidate(self):
        # 2026-12-07 用户定稿：5/8 层太花时间，恢复盘根 + 两级目录（与
        # Windows 的 AppendSubdirs(root, 2) 对齐）；系统盘按内容识别后跳过，
        # 不能把离线 C: 或双系统 Windows 盘当镜像源全盘扫。默认镜像即使不在
        # 扫描结果里，也要能继续被选中。
        src = (ROOT / 'bootfiles/alpine/init').read_text(encoding='utf-8')
        self.assertIn('_si_depth=${1:-3}', src)
        self.assertIn('-maxdepth "$_si_depth"', src)
        self.assertNotIn('scan_images 8', src)
        self.assertNotIn('_si_depth=${1:-5}', src)
        self.assertIn('Windows/System32/config/SYSTEM', src)
        self.assertIn('skip Windows system partition', src)
        self.assertIn('-size +10240k', src)
        self.assertNotIn('-size +10M', src)
        self.assertIn('_po_def=$(conf_value image_path)', src)
        self.assertIn('_po_dfind=$(find_image "$_po_def"', src)

    def test_image_search_sees_hidden_seedrecover_backup_home(self):
        # 2026-12-06：冷备默认写到 D:\SeedRecover（目录被程序设为隐藏），
        # GUI「搜索」曾跳过隐藏目录，备份成功后仍显示没有镜像。
        src = (ROOT / 'src/gui/imgsearch.cpp').read_text(encoding='utf-8')
        self.assertIn('AppendDir(seedrecover::LogBaseDir()', src)
        self.assertIn('AppendSubdirs(seedrecover::LogBaseDir()', src)
        self.assertIn('_wcsicmp(fd.cFileName, L"SeedRecover")', src)
        self.assertIn('_wcsicmp(fd.cFileName, L"SeedRecover-logs")', src)
        self.assertNotIn(
            'if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))',
            src)

    def test_image_search_uses_two_levels_and_skips_system_volumes(self):
        # 2026-12-07 用户定稿：Windows 侧与救援层都恢复“盘根 + 两级目录”，
        # 且系统盘按内容识别后跳过（PE 下 GetWindowsDirectoryW 是 X:\Windows，
        # 不能因此把离线 C: 当数据盘全盘扫描）。
        src = (ROOT / 'src/gui/imgsearch.cpp').read_text(encoding='utf-8')
        self.assertIn('AppendSubdirs(root, 2, out, visited, progress)', src)
        self.assertNotIn('AppendSubdirs(root, 3, out, visited, progress)', src)
        self.assertIn('Windows\\\\System32\\\\config\\\\SYSTEM', src)
        self.assertIn('Windows\\\\System32\\\\winload.exe', src)
        self.assertIn('Windows\\\\System32\\\\winload.efi', src)
        self.assertIn('Windows\\\\System32\\\\ntoskrnl.exe', src)
        self.assertIn('if (DriveHasWindows(root))', src)
        self.assertIn('skip Windows system volume', src)

    def test_timeout_comes_from_target_bcd_and_blank_target_defaults_zero(self):
        # 2026-12-06 用户定稿：等待时间按目标系统原值；目标没有 BCD 才是 0。
        # 不能再用正在运行主机的 BcdGetBootmgrTimeout。
        src = (ROOT / 'src/app/ops_staged.cpp').read_text(encoding='utf-8')
        self.assertIn('BcdGetStoreBootmgrTimeout', src)
        self.assertIn('MenuTimeoutForUse', src)
        self.assertIn('target boot menu timeout before restore=', src)
        self.assertNotIn('oldMenuTimeout', src)
        self.assertNotIn('BcdGetBootmgrTimeout(tlog)', src)

    def test_support_bundle_does_not_offer_safe_mode_toggle(self):
        # 2026-12-06 用户要求取消「重启进安全模式再测」：旧实现会把用户锁在
        # 安全模式。日志结果框只保留完成/打开日志目录。
        src = (ROOT / 'src/gui/main_form_notice.cpp').read_text(encoding='utf-8')
        start = src.index('void CMainForm::OnSupportDone')
        end = src.index('\n// 启动检查', start)
        block = src[start:end]
        self.assertNotIn('BcdSetSafeBootOnce', block)
        self.assertNotIn('Tr(L"重启进安全模式再测")', block)
        self.assertNotIn('Tr(L"安全模式设置失败：")', block)
        self.assertIn('Tr(L"打开日志文件夹")', block)
        self.assertIn('请把这个文件发给技术支持，并说明', block)
        self.assertIn('压缩包内有系统日志和转储', block)

    def test_confirm_close_x_is_cancel_equivalent(self):
        src = (ROOT / 'src/gui/confirm_dlg.cpp').read_text(encoding='utf-8')
        self.assertIn('if (msg == WM_LBUTTONUP)', src)
        self.assertIn('x >= rc.right - (int)lround(58 * m_scale)', src)
        self.assertIn('y <= (int)lround(48 * m_scale)', src)
        self.assertIn('if (msg == WM_CLOSE)', src)
        self.assertIn('m_result = m_escIdx', src)
        self.assertIn('m_alive && !m_finishing', src)
        self.assertIn('m_finishing = true;', src)
        xml = (ROOT / 'skin/confirm.xml').read_text(encoding='utf-8')
        self.assertIn('pos="486,4,528,40"', xml)
        self.assertIn('place(L"DlgClose",{width-54,4,width-12,40})',src)

    def test_bcd_unknown_default_is_replaced(self):
        src = (ROOT / 'src/boot/bcd.cpp').read_text(encoding='utf-8')
        # 0xc000000e 现场：default 指向 device/osdevice=unknown 的 loader，
        # F9 选 partition=C: 的另一条才能进系统。修复引导必须让有效 loader
        # 接管 default，而不是只补一条并列项。
        self.assertIn('defaultUnknownDevice', src)
        self.assertIn('ToLowerAscii(oldDefaultEntry->device) == "unknown"', src)
        self.assertIn('ToLowerAscii(oldDefaultEntry->osdevice) == "unknown"', src)
        self.assertIn('BcdEntryState::Invalid', src)

    def test_cross_dpi_restores_selected_subimage(self):
        header = (ROOT / 'src/gui/main_form.h').read_text(encoding='utf-8')
        image = (ROOT / 'src/gui/main_form_image.cpp').read_text(encoding='utf-8')
        form = (ROOT / 'src/gui/main_form.cpp').read_text(encoding='utf-8')
        self.assertIn('m_wimRestoreIndex', header)
        self.assertIn('LoadWimImages(const std::wstring& path, int restoreIndex', header)
        self.assertIn('m_wimRestoreIndex = restoreIndex', image)
        self.assertIn('LoadWimImages(active, imageIndex)', form)

    def test_cold_backup_cancel_is_honored_before_arming(self):
        ops_h = (ROOT / 'src/app/ops.h').read_text(encoding='utf-8')
        ops_cpp = (ROOT / 'src/app/ops_staged.cpp').read_text(encoding='utf-8')
        gui = (ROOT / 'src/gui/main_form_backup.cpp').read_text(encoding='utf-8')
        self.assertIn('std::function<bool()> cancelled;', ops_h)
        self.assertIn('cancelBeforeArm', ops_cpp)
        self.assertGreaterEqual(ops_cpp.count('if (cancelled())'), 2)
        self.assertIn('req.cancelled = [this]()', gui)
        cancel_h = (ROOT / 'src/gui/worker_cancel.h').read_text(encoding='utf-8')
        self.assertIn('ColdBackupCompletionAfterStop', cancel_h)

    def test_wmi_shadow_marker_cleans_after_hard_kill(self):
        src = (ROOT / 'src/common/vss_wmi.cpp').read_text(encoding='utf-8')
        self.assertIn('wmi-shadow.pending', src)
        self.assertIn('WritePendingMarker', src)
        self.assertIn('CleanupPendingWmiSnapshot', src)
        self.assertIn('RemovePendingMarker', src)
        gui = (ROOT / 'src/gui/main_form.cpp').read_text(encoding='utf-8')
        self.assertIn('CleanupPendingWmiSnapshot', gui)

    def test_disk_enumeration_results_are_generation_checked(self):
        form = (ROOT / 'src/gui/main_form.cpp').read_text(encoding='utf-8')
        header = (ROOT / 'src/gui/main_form.h').read_text(encoding='utf-8')
        menu = (ROOT / 'src/gui/main_form_bootmenu.cpp').read_text(encoding='utf-8')
        self.assertIn('StartupLazyWork(bool showUsb, unsigned gen)', header)
        self.assertIn('m_partsGen', header)
        self.assertIn('(unsigned)wParam == m_partsGen', form)
        self.assertIn('++m_partsGen', form)
        self.assertIn('++m_partsGen', menu)

    def test_boot_cleanup_only_removes_owned_files_and_skips_junctions(self):
        grub = (ROOT / 'src/boot/grub.cpp').read_text(encoding='utf-8')
        self.assertIn('FileEquals', grub)
        self.assertIn('RecoveryDirIsOurs', grub)
        self.assertIn('preserve third-party menu.lst', grub)
        self.assertIn('FILE_ATTRIBUTE_REPARSE_POINT', grub)
        uefi = (ROOT / 'src/boot/uefi.cpp').read_text(encoding='utf-8')
        self.assertIn('FILE_ATTRIBUTE_REPARSE_POINT', uefi)

    def test_cross_dpi_reload_rebuilds_controls_and_restores_mode(self):
        form = (ROOT / 'src/gui/main_form.cpp').read_text(encoding='utf-8')
        header = (ROOT / 'src/gui/main_form.h').read_text(encoding='utf-8')
        self.assertIn('ReloadSkinForDpi', header)
        self.assertIn('ReloadSkinForDpi(dpi, suggested)', form)
        self.assertIn('RefreshControlNames', form)
        self.assertIn('m_backupMode = backup', form)
        body=form[form.index('void CMainForm::ReloadSkinForDpi'):form.index('void CMainForm::RunTask')]
        self.assertIn('ClearReview();',body)
        self.assertIn('PopulatePartitions(m_diskSnapshot)',body)
        self.assertNotIn('EnumerateDisks(',body)
        for name in ('FormatBox','MethodBox','CpuCapBox','EspChk','Silent','BootCheck','Universal','VerifyCheck'):
            self.assertIn('m_PaintManager,L"'+name+'"',body)
        ui = (ROOT / 'third_party/duilib-master/DuiLib/Core/UIManager.cpp').read_text(encoding='utf-8')
        self.assertIn('CPaintManagerUI::RefreshControlNames', ui)

    def test_boot_status_and_wim_list_are_backgrounded(self):
        header = (ROOT / 'src/gui/main_form.h').read_text(encoding='utf-8')
        boot = (ROOT / 'src/gui/main_form_bootmenu.cpp').read_text(encoding='utf-8')
        image = (ROOT / 'src/gui/main_form_image.cpp').read_text(encoding='utf-8')
        self.assertIn('BootMenuUiSnapshot', header)
        self.assertIn('WM_BOOT_STATUS_READY', header)
        self.assertIn('RequestBootMenuStatusRefresh', boot)
        self.assertIn('ScanSwapLeftovers', boot)
        self.assertIn('m_wimListGen', header)
        self.assertIn('WM_WIM_LIST_DONE', header)
        self.assertIn('WimListWorkerMain', image)
        self.assertIn('ApplyWimListResult', image)
        ui = (ROOT / 'src/gui/main_form_ui.cpp').read_text(encoding='utf-8')
        self.assertIn('m_wimListLoading', ui)
        self.assertIn('m_wimListDebouncePath', header)
        self.assertIn('SetTimer(m_hWnd, 4, 250', image)

    def test_partition_iso_and_return_old_use_progress_paths(self):
        image = (ROOT / 'src/gui/main_form_image.cpp').read_text(encoding='utf-8')
        tools = (ROOT / 'src/gui/main_form_tools.cpp').read_text(encoding='utf-8')
        win = (ROOT / 'src/gui/main_win.cpp').read_text(encoding='utf-8')
        self.assertIn('ContinueInitDiskWizard', image)
        self.assertIn('正在检测空盘', image)
        self.assertIn('ScanIsoForInstallImages', tools)
        self.assertIn('正在读取 ISO 目录', tools)
        self.assertIn('RunReturnOldWithProgress', win)
        self.assertIn('正在准备返回旧系统', win)


    def test_vss_and_cold_fallback_keep_step_by_step_logs(self):
        """2026-12-04 用户要求：VSS/降级关键部位一步一句日志，便于定位现场。"""
        vss = (ROOT / 'src/common/vss.cpp').read_text(encoding='utf-8')
        for step in ('resolve-volume', 'com-init', 'vssapi-exports',
                     'create-components', 'InitializeForBackup', 'SetContext',
                     'SetBackupState', 'GatherWriterMetadata',
                     'StartSnapshotSet', 'AddToSnapshotSet', 'PrepareForBackup',
                     'DoSnapshotSet', 'GetSnapshotProperties'):
            self.assertIn('LogStepOk("%s"' % step, vss, step)
        self.assertIn('vss: snapshot attempts begin', vss)
        self.assertIn('vss: attempt ', vss)
        self.assertIn('vss: snapshot chain failed total=', vss)
        gui = (ROOT / 'src/gui/main_form_backup.cpp').read_text(encoding='utf-8')
        self.assertIn('cold fallback decision: runningSystem=', gui)
        self.assertIn('cold fallback trigger: ', gui)
        bcd = (ROOT / 'src/boot/bcd.cpp').read_text(encoding='utf-8')
        self.assertIn('bcd-export: bcdedit rc=', bcd)
        self.assertIn('bcd-export: validation failed', bcd)
        staged = (ROOT / 'src/app/ops_staged.cpp').read_text(encoding='utf-8')
        self.assertIn('cold backup stage begin:', staged)
        self.assertIn('cold backup: task contract written', staged)
        self.assertIn('cold backup: live BCD exported', staged)
        self.assertIn('cold fallback skipped: partition selection changed', gui)
        self.assertIn('switching to reboot cold backup', gui)
        self.assertIn('retrying without VSS (offline source)', gui)

    def test_hot_backup_retains_exclusion_through_vss_cleanup(self):
        ops = (ROOT / 'src/app/ops_backup.cpp').read_text(encoding='utf-8')
        backup = ops[ops.index('int RunBackup('):]
        self.assertIn('OpLockGuard opLock;', backup)
        self.assertLess(backup.index('OpLockGuard opLock;'),
                        backup.index('vss::BackupGuard vss_guard;'))
        self.assertNotIn('ReleaseOpLock()', backup)

    def test_hot_backup_does_not_restart_shared_vss_after_provider_error(self):
        src = (ROOT / 'src/common/vss.cpp').read_text(encoding='utf-8')
        self.assertNotIn('RestartIfStartedByUs', src)
        self.assertNotIn('restartServices', src)


    def test_return_old_menu_item_waits_for_background_capability(self):
        form = (ROOT / 'src/gui/main_form.h').read_text(encoding='utf-8')
        menu = (ROOT / 'src/gui/main_form_bootmenu.cpp').read_text(encoding='utf-8')
        self.assertIn('bool returnOldReady = false;', form)
        self.assertIn('OldSystemFilesAvailable(root)', menu)
        self.assertIn('const bool canReturnOld = m_bootUi.valid && m_bootUi.returnOldReady;', menu)
        self.assertIn('if (!canReturnOld) return;',menu)
        view=(ROOT/'src/gui/wizard_view.cpp').read_text(encoding='utf-8')
        ui=(ROOT/'src/gui/main_form_ui.cpp').read_text(encoding='utf-8')
        self.assertIn('v.canReturn=m_bootUi.valid && m_bootUi.returnOldReady',ui)
        self.assertIn(',v.canReturn}',view)
        # 首帧后才请求快照，不能在窗口创建期间同步扫盘。
        main = (ROOT / 'src/gui/main_form.cpp').read_text(encoding='utf-8')
        lazy = main.find('if (msg == WM_STARTUP_LAZY)')
        self.assertGreaterEqual(lazy, 0)
        self.assertIn('RefreshBootMenuBtn();', main[lazy:lazy + 400])


    def test_persistent_menu_offers_five_second_image_choice(self):
        init = (ROOT / 'bootfiles/alpine/init').read_text(encoding='utf-8')
        self.assertIn('menu_entry_ui()', init)
        self.assertIn('read -t "$_me_wait" -r _me_ch', init)
        self.assertIn('pick_other_image', init)
        self.assertIn('scan_images', init)
        self.assertIn('conf_set image_path', init)
        self.assertIn('conf_value menu_entry', init)

    def test_dialog_dpi_scales_float_fixed_anchor(self):
        skin = (ROOT / 'src/gui/ui_skin.cpp').read_text(encoding='utf-8')
        self.assertIn('void ScaleControlOne(CControlUI* c, double s)', skin)
        self.assertIn('if (c->IsFloat())', skin)
        self.assertIn('c->SetFixedXY', skin)
        self.assertIn('c->SetFixedWidth', skin)
        self.assertIn('c->SetFixedHeight', skin)
        # 首次布局前 GetPos() 为 0；float 控件不能再用绝对 GetPos 覆盖 XML pos。
        self.assertNotIn('RECT rc = c->GetPos();', skin)

    def test_menu_waits_long_enough_and_retries_bad_selection(self):
        # 2026-12-06 现场：5 秒窗口太短，按 2 有时被默认倒计时吞掉；列表过长
        # 还会把提示滚出屏幕。默认等待改 15 秒，列表最多 12 条并标出当前默认；
        # 无效编号/路径留在选择层重试，不踢回上级菜单（回去可能直接开始默认还原）。
        init = (ROOT / 'bootfiles/alpine/init').read_text(encoding='utf-8')
        self.assertIn('_me_wait=15', init)
        self.assertIn('[ "$_po_i" -gt 12 ]', init)
        self.assertIn('(当前默认)', init)
        self.assertIn('编号无效: $_po_ch; 请重新输入', init)
        self.assertIn('while :; do', init)
        self.assertIn('输入编号后按回车', init)

    def test_menu_waits_after_draining_stale_keys(self):
        init = (ROOT / 'bootfiles/alpine/init').read_text(encoding='utf-8')
        # 先切控制台、清启动阶段残留按键，再显示菜单，最后才 read -t 5；
        # 否则固件/GRUB 留下的回车会让 5 秒倒计时秒开。
        prep = init.index('menu_prepare_input ||')
        drain = init.index('menu_drain_input', prep)
        menu = init.index('==== SeedRecover 恢复菜单 ====', drain)
        read = init.index('read -t "$_me_wait" -r _me_ch', menu)
        self.assertLess(prep, drain)
        self.assertLess(drain, menu)
        self.assertLess(menu, read)
        self.assertIn('menu input: key=', init)
        self.assertIn('exec </dev/tty0', init)
        task_h = (ROOT / 'src/boot/task.h').read_text(encoding='utf-8')
        task_cpp = (ROOT / 'src/boot/task.cpp').read_text(encoding='utf-8')
        self.assertIn('int menuEntry = 0;', task_h)
        self.assertIn('menu_entry=', task_cpp)
        staged = (ROOT / 'src/app/ops_staged.cpp').read_text(encoding='utf-8')
        self.assertIn('t.menuEntry = menuEntry ? 1 : 0;', staged)


    def test_empty_disk_without_serial_uses_guarded_fallback(self):
        image = (ROOT / 'src/gui/main_form_image.cpp').read_text(encoding='utf-8')
        self.assertIn('该磁盘没有可读取的硬件序列号。', image)
        self.assertIn('MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2', image)
        self.assertNotIn('不能可靠确认目标身份', image)
        part = (ROOT / 'src/disk/partinit.cpp').read_text(encoding='utf-8')
        ident = (ROOT / 'src/disk/partinit_identity.cpp').read_text(encoding='utf-8')
        self.assertIn('diskLocator', part)
        self.assertIn('仍为空盘', part)
        self.assertIn('allowMissingSerial', ident)
        self.assertIn('diskLocator', ident)
        self.assertIn('VerifyPlanIdentity', ident)
        header = (ROOT / 'src/disk/partinit.h').read_text(encoding='utf-8')
        self.assertIn('bool allowMissingSerial = false;', header)
        self.assertIn('std::wstring diskLocator;', header)


    def test_restore_keeps_only_one_old_and_confirms_replacement(self):
        # 2026-12-09 用户定稿：旧系统只保留一个；已有 ~old 时当前系统固定作为
        # 唯一旧系统，以前的 ~old 必须经用户明确同意才删除，不能再走
        # keep_existing（保留以前的、丢弃当前系统）而让用户无法返回。
        restore = (ROOT / 'src/gui/main_form_restore.cpp').read_text(encoding='utf-8')
        self.assertIn('opt.preserveOld = targetHasOld;', restore)
        self.assertIn('opt.preserveOldEnabled = !targetHasOld;', restore)
        self.assertIn('删除以前的旧系统', restore)
        self.assertIn('m_keepExistingOld = false;', restore)
        self.assertNotIn('keep_existing', restore)

    def test_shortcut_repair_and_cold_backup_heartbeat(self):
        shortcut = (ROOT / 'src/app/shortcut.cpp').read_text(encoding='utf-8')
        self.assertIn('RepairDesktopShortcuts', shortcut)
        self.assertIn('shortcut repaired:', shortcut)
        self.assertIn('IsInstalledLayout(targetExe)', shortcut)
        form = (ROOT / 'src/gui/main_form.cpp').read_text(encoding='utf-8')
        self.assertIn('RepairDesktopShortcuts(uiExe, seedrecover::ExeDir(), slog)', form)
        lite = (ROOT / 'bootfiles/zjrestore-lite.sh').read_text(encoding='utf-8')
        self.assertIn('while kill -0 "$_bkpid"', lite)
        self.assertIn('正在写入镜像, 请稍候...', lite)
        self.assertIn('请保持开机', lite)
        self.assertIn('正在扫描镜像, 请稍候...', lite)


if __name__ == '__main__':
    unittest.main()
