# Windows / PE 向导界面

本页开头是本地 1.0.1.82 定制的现行界面规格。后面的上游旧版设计保留作历史参考。

## 页面与视觉规范

- 继承芥子还原品牌和窗口图标。界面采用浅色导航栏、白色任务行、蓝色主操作、简短问题标题和独立状态行。删除风险同时使用动作文字、颜色和确认。
- 首页三个入口为重装 Windows、恢复系统备份和备份系统。重装/恢复先选镜像，再选目标。备份先选来源，再选位置。核对后手动勾选，最后确认仍保留原引擎的风险选项。
- 专业选项由核对页打开。清空、删除和固件类操作与日常任务分开。工具箱按镜像与驱动、开机与修复、旧系统与待办任务、程序与诊断、清理与卸载分组。帮助行只读。
- 主布局 1500 × 903，96 DPI 约 874 × 556。按工作区缩小。绘制使用 GDI+ 自绘图标、字号适配和文本省略，文件路径优先保留文件名。完整摘要显示实际路径。确认框长文本可滚动。
- 新版控件不依赖旧装饰图。按钮、复选框、下拉和文本框保留键盘操作和焦点。Tab 切换，空格激活，Alt+H 返回首页。执行按钮无默认快捷键，屏蔽回车。回首页重置确认与无人值守。
- 文字先说明用户要做的事和结果，格式名与专业术语放在选择附近。翻译通过既有词典生成。截图来自原生控件和示例数据。

![首页](img/wizard-home.png)

![核对页](img/wizard-review.png)

## 历史资料

# UI 外观设计（对齐老项目 WPF 1:1）

> 来源：`D:\Prog\_Project\SysRestore\src\ZjRestore.Gui\MainWindow.xaml`（870×410，无边框圆角 `CornerRadius 12`，背景 `#eef1f6`）+ `MainWindow.xaml.cs`（450 行）+ `PartitionRow.cs`。
> 结论：老外观无问题，C++ 版照抄布局与配色，只换实现（WPF XAML → Duilib XML）。骨架见 `../skin/main.xml`。
> 文档类别：当前专题资料。§1–6 保留早期设计/截图依据，不把其中旧“待验证”当当前软件状态；
> 当前定稿几何以 §6A 的 1.0.1.8 宽屏稿为准；§7 保留 870/745 宽旧稿测量，只作历史依据。国际化资料在 §8。实施/真实验收只查 docs/41、42。
> 分层备注：本专题按 GUI/文案任务读取，不随每会话全量注入；资料搬家没有改变用户界面或翻译机制。
> 11/14补充：旧FormatLabel早已在两个模式隐藏，现已删除其废弃控件/引用；原“格式：”1px预警不是可见布局BUG，不按旧几何恢复该控件。晚取消只在提交/写盘已完成时提示真实结果，不给普通取消追加重复确认。

## 1. 总布局（上→下，与老项目一致）

```
┌─ 顶栏 (#f7f9fc) ─────────────────────────────┐
│ (Tab)镜像恢复为系统 | 系统备份为镜像  芥子还原 v0.1   — □ ✕ │
├─ 第一步（白卡 #ffffff）──────────────────────┤
│ [第一步] [浏览系统镜像文件] [镜像路径输入框____] │
│          镜像说明： [子镜像下拉] 备注文字        │
├─ 第二步（蓝卡 #f0f5ff）──────────────────────┤
│ [第二步] 系统安装位置 + hint                   │
│  盘符·系统类型 │ 磁盘 │ 分区 │ 容量·可用        │
│  [分区下拉（四列行 + 用量进度条）___________]   │
├─ 第三步行 ───────────────────────────────────┤
│ [第三步] [ 开始恢复系统 ]   静默模式☑ 保存格式▼ [清除单次引导] [生成启动菜单] │
├─ 状态栏 (#fafbfe) ───────────────────────────┤
│ 执行进度 [████████████░░░░░░░░]                 │
└──────────────────────────────────────────────┘
```

## 2. 控件映射表（WPF → Duilib，id 同名）

| 老 id（WPF） | 类型 | 新 id（Duilib） | Duilib 控件（经典库标签名） | 备注 |
|---|---|---|---|---|
| ModeRestore / ModeBackup | RadioButton（ModeTab 样式） | 同名 | `<TabOption>`（自绘 `CTabOptionUI`） | 选中蓝字 + 底部 4px 圆角下划线；切换触发 `OnModeChanged` |
| ImagePath | TextBox（RoundTextBox） | 同名 | `<SkinEdit>`（自绘 `CSkinEditUI`） | 圆角 8，边框 `#c9d6f2` |
| (浏览) | Button（FlatBtn） | `BrowseBtn` | `<SkinButton>` | 白底圆角 7，hover 边框 `#2b5ce0` |
| NoteLabelRestore/Backup、NoteText | TextBlock | 同名 | `<SkinLabel>` | 次要文字 `#5f6c80` |
| ImageIndexBox | ComboBox（`Index - Name`） | 同名 | `<Combo>` | **无外框**；下方单独一条 `<Control>` 画 1px 横线（详见 §6.6）。备份模式隐藏 |
| NoteInput | TextBox（UnderlineTextBox） | 同名 | `<SkinEdit underline="true">` | **只画最下方一根横线**（对齐老项目 `UnderlineTextBox`）。备份模式显示 |
| PartitionBox | ComboBox（四列 DataTemplate） | 同名 | `<Combo>` + `<PartItem>`（自绘 `CPartItemUI`，重写 `DoPaint`/`DrawItemText`） | 见 §3 |
| PartLoadingText | TextBlock | 同名 | `<SkinLabel>` | "正在读取分区信息……"，加载完隐藏 |
| MainAction | Button（PrimaryBtn） | 同名 | `<SkinButton>` | 16px Bold；`#8ca0de`，禁用态 `#e2e6ee` |
| Silent | CheckBox（默认勾选） | 同名 | `<GlyphCheck>`（自绘 `CGlyphCheckBoxUI`） | 静默模式 |
| FormatBox | ComboBox（.esd/.wim） | 同名 | `<Combo>` + `<TextItem>`（自绘 `CTextItemUI`） | 备份模式显示 |
| FormatLabel（历史） | TextBlock | 已移除 | — | 两模式原已隐藏，11/14删除废弃控件；FormatBox保留 |
| (清除单次引导/生成启动菜单) | Button（FlatBtn） | `RepairBootBtn` / `BootMenuBtn` | `<SkinButton>` | 还原模式显示 |
| StatusText | TextBlock | 同名 | `<SkinLabel>` | "执行进度" |
| Progress | ProgressBar | 同名 | `<RoundProgress>`（自绘 `CRoundProgressUI`） | 前景 `#6a5ce0`，底 `#e8edf5` |
| — □ ✕ | Button（WinBtn） | `MinBtn/MaxBtn/CloseBtn` | `<WinBtn>`（自绘 `CWindowBtnUI`） | 关闭 hover `#e81123` 白字 |
| 标题 `芥子还原 v0.1` | TextBlock ×2 | — | `<TitleLabel>`（自绘 `CTitleLabelUI`） | 20px Bold + 同行小字副标题 |
| 第一步 / 第二步 / 第三步 | Border（橙底圆角） | `Step1Badge` / `Step2Badge` / `Step3Badge` | `<SkinLabel>` | 橙底 `#e08a2e`，`borderround="8,8"` |

> **关键：自绘控件必须用「新标签名」**（`TabOption`/`GlyphCheck`/`RoundProgress`/`PartItem`/`TextItem`/`TitleLabel`/`SkinLabel`/`SkinButton`/`SkinEdit`/`WinBtn`）。内建名（`Button`/`Edit`/`Option`/`Combo`/`Label`/`Progress`…）在 `UIDlgBuilder.cpp:292-352` 就被拦截直接 `new` 出库内类，**不会回调 `WindowImplBase::CreateControl()`**，自绘类永远拿不到创建机会。注入点在 `CMainForm::CreateControl` → `ui_skin::CreateSkinControl`。

## 3. 分区下拉行（四列，对齐 PartitionRow.cs）

列宽（与老项目一致）：180 / 200 / 80 / 240。

| 列 | 内容 | 来源（PartitionRow.cs） |
|---|---|---|
| 0 盘符·系统类型 | `DriveLetter` 加粗 + `PartitionTableType`(MBR/GPT) + `DisplayType`（颜色 `TypeBrush`） | `DriveLetter`（空→"—"）、`PartitionTableType`（GPT/MBR 二值）、`DisplayType` = `IsSystem?"当前系统":Role` + 文件系统；颜色：系统绿 `#1f9d57` / ESP·恢复红 `#d64545` / BitLocker 棕 `#8a6a1f` / MSR·扩展灰 `#98a2b3` / 普通蓝 `#2b5ce0` |
| 1 磁盘 | `DiskModel`（小字灰） + `DiskSub`（卷标，无→"—"） | 同名 |
| 2 分区 | `PartNo` = `DiskNumber/PartitionNumber` | 同名 |
| 3 容量·可用 | 用量小进度条（`UsedRatio`）+ `CapacityText`（`已用 / 总 GB`）+ `FreeText`（`可用 x GB` / "系统保留"） | `CapacityText/FreeText/UsedRatio`，<1GB 显示 MB |

过滤规则（照搬 `LoadDisksAsync`）：隐藏移动盘、ESP、MSR、扩展分区；只留 ≥2GB；默认选中系统分区。

## 4. 模式切换行为（照搬 OnModeChanged）

- 还原模式：标题"镜像恢复为系统"，主按钮"开始恢复系统"，显示镜像下拉+说明；隐藏备注输入与格式选择。
- 备份模式：标题"系统备份为镜像"，主按钮"开始备份系统"，显示备注输入+格式下拉；隐藏子镜像下拉。
- 命令行自动模式（`--auto-backup/--auto-restore` + `--source/--dest/--image/--disk/--part`）：Phase 5 再移植，CLI 先行。

## 5. 配色 / 字体 token（勿自创）

`bg #eef1f6 / card #ffffff / blue-card #f0f5ff / topbar #f7f9fc / statusbar #fafbfe / text #1b2432 / secondary #5f6c80 / border #dfe5ee / edit-border #c9d6f2 / accent #2b5ce0 / primary #8ca0de / primary-hover #7a8fd1 / disabled #e2e6ee / step-orange #e08a2e / progress #6a5ce0 / close-hover #e81123`。

字号（对 `界面1.png` 实测 bbox 反推，勿自创）：正文/表头/标签 **13px**、输入框与次要按钮 **14px**、主按钮 `开始恢复系统` **16px Bold**、标题 **20px Bold**（`v0.1` 同行小字）、窗口正文基准 14px。中文字体名 `Microsoft YaHei UI`（老图 WPF 即此族；宽度实测与老图一致：主按钮文字 bbox 95px vs 96px、分区行 216px vs 216px）。

## 6. Duilib 落地注意事项

1. 进度/分区加载在工作线程，禁直接碰控件，必须 `::PostMessage` 到 UI 线程（100ms 节流）。
2. `skin.xml` + 本文件进 RC 资源或随包 zip，禁止依赖外部散文件路径。
3. DPI：Per-Monitor V2；100%/150%/200% 三档截图验收。
4. 无边框拖动：顶栏处理 `WM_NCHITTEST`/`HTCAPTION`（对齐老项目 `OnTitleBarMouseDown`）。落到 Duilib 就是一条 `<Window caption="0,0,0,36">`：**第 3/4 个值是距右/下边缘的偏移量，不是右/下坐标**，写成 `0,0,870,36` 会整窗拖不动（详见 AGENTS.md PIT-015）。
5. 最小化/最大化/关闭：自绘按钮，关闭 hover 红底白字。顶栏的按钮与模式 Tab 保持 `HTCLIENT`，只有空白/标题区域算作可拖动区。
6. **经典 Duilib 属性语义（与 nim_duilib / WPF 都不同，踩坑见 AGENTS.md PIT-016）**：
   - 控件级圆角只能用 `borderround="cx,cy"`，且 `cx` 是**椭圆直径**（半径 = `cx/2`，要 7px 圆角就写 `14,14`）；`roundcorner` **只认 `<Window>`**。
   - `pos="left,top,right,bottom"` 后两个是**右下角坐标**（不是宽高）。`float="true"` 的定位原点是父容器 `m_rcItem`：本皮肤嵌套 `Window → 根 VerticalLayout(inset 1,1,1,1) → Panel(bordersize 1, inset 1,1,1,1) → Content` 后 **Content.m_rcItem = (2,2,868,408)**，故 XML 里的坐标 +2 才是屏幕坐标（`main.xml` 内所有 pos 均已按此写）。
   - `inset` 是**给子元素的内边距**，不是外边距；无 `height` 的子控件会被父布局拉伸填满。
   - `font="N"` 必须先在 `<Window>` 下用 `<Font id="N" name=... size=.../>` 声明，否则回退默认字体。自绘控件不走这套，用 `fontsize`/`bold` 属性。
   - **1px 描边不能走 GDI+ 抗锯齿**：`SmoothingModeAntiAlias` 会把 1px 线摊成 2px 半透明（实测 `#c9d6f2` 被渲染成 `#e4eaf8`，正是 50% 混白）。必须走 GDI `CreatePen(PS_INSIDEFRAME)` + `HOLLOW_BRUSH` + `::RoundRect`（与 Duilib 基类 `CRenderEngine::DrawRoundRect` 同法），见 `ui_skin.cpp::StrokeRound`。
   - 文字抗锯齿用 **`CLEARTYPE_QUALITY`**：WPF 老图笔画覆盖率高于 GDI 灰度 AA（表头墨迹 老 1343px vs 新 1294px；改用灰度 `ANTIALIASED_QUALITY` 只有 ~82% 覆盖率，观感"发虚"）。
   - 无图回退缺失：库内 `Button/Option/CheckBox/Combo/Progress` 没有图片就**什么都不画**；`CComboUI` 收起态走 `PaintText`，条目类必须重写 `DoPaint`/`DrawItemText`（`CPartItemUI`/`CTextItemUI` 已覆盖）。
7. **「外框不可见，只留一根横线」的实现**（老项目 `UnderlineTextBox` 的等价物）：
   - `SkinEdit` 加 `underline="true"` → `CSkinEditUI::DoPaint` 只画 `rc.bottom-1` 那一条（不画背景/圆角框），线色取 `bordercolor`（缺省 `#c9d6f2`）。
   - `Combo`（`ImageIndexBox`）去掉 `bkcolor`/`bordersize`/`bordercolor`（`CComboUI` 没重写 `DoPaint`，继承 `CControlUI::DoPaint`，无颜色即完全透明），在其底边单独放 `<Control pos="...,135,...,136" bkcolor="#FFC9D6F2"/>` 当横线。
   - 老图实测：`镜像说明：` 文字在 y120..131，其右侧**没有任何输入框**，横线是新设计，须收在第一步卡片（底边 y142）内 → 底线定在 y137。
   - 横线长度与上方输入框**等宽**（x251..836，实测 `界面1.png` 备份模式的"备份备注"行就是 586px），两个模式保持一致。
8. **两个模式（还原 / 备份）的几何**：第一/二步与第三步主按钮**完全一致**（切换时不跳），差异只在第三步右侧 —— 备份模式多一个"保存格式"下拉（标签 x343..398 + 框 x404..585），静默模式相应左移到 x252。切换由 `CMainForm::ApplyModeUi()` 用 `SetPos()` 重设这三个控件，**两个分支都要写**（切回时要复位），只改文字和可见性不够。完整对照表与老图原始实测值见 `AGENTS.md §15`。
9. 同组 Option 的 `SELECTCHANGED` 在**取消选中**时也会触发，按 `GetName()` 直接切界面会把内容刷回上一个模式（Tab 切了、正文没变）→ 只认 `IsSelected()==true` 的那一次，详见 `docs/25 PIT-017`。

## 6A. 宽屏主界面（2026-12-01，内部 1.0.1.20 当前定稿）

主界面窗口坐标为 `1500×903`（2026-12-05 三步卡片间距加倍；2026-12-09
用户定稿：标题栏在 100% 下增高 19px、内容贴底后上浮 7px，设计高度再 +31），
无系统外框；最外圈 1px 黑线，上/左/右只剩 1px 面板内边距，底部仍保留原来的
内边距。100% 的最终成图按同一 y 比例缩为 **`874×556`**。运行时按所在显示器
DPI 自动缩放：

| 显示缩放 | 有效 DPI | 窗口大小 | 比例 |
|---|---|---|---|
| 100% | 96 | `874×556` | x 874/1500、y 520/844；字号 0.64× |
| 200% | 192 | `1500×903` | 1.0× |

中间按 DPI 线性过渡；更高 DPI 继续放大，工作区过小时自动收敛，保证窗口不越界。
`skin/main.xml` 使用 1500×903 窗口坐标；自绘控件的纵向网格仍以 844 为基准。
以下坐标均为该设计稿的面板坐标（客户端上/左/右 1px、下 3px 内边距）。

| 区域 | 当前几何 / 样式 |
|---|---|
| 窗口外框 | 最外圈 1px 黑色，沿 41px 圆角描边；白底桌面上仍能看见窗口边界 |
| 顶栏 | `y=0..141`；2026-12-09 用户修正后：100% 用 `skin/top-fixed-100.png`（874×79），>100% 用 `skin/top-fixed-200.png`（1500×128），按 1:1 绘制到装饰条顶部（128 设计），书法/朱印不拉伸；旧 `top-100/top-200` 只作缺图兜底。页签、版本号、窗口按钮仍为叠加控件 |
| 顶部装饰条 | 顶栏底部 `y=128..158`（2026-12-04 用户定稿：顶栏位图自带的底部半截回纹裁掉；2026-12-09 随标题栏整体 +31）；`skin/top-band.png`（1496×30，下方条翻转 180°）缩放绘制 |
| 模式切换 | 还原 `x=43..269`，备份 `x=279..504`，`y=39..97`；背后整段灰色椭圆 `SegHost x=36..510, y=36..99`（约 474×63），底色按用户 2026-12-04 定稿加深；选中项白色贴片 + 轻投影，未选中项不再单独画小底。2026-12-09 第二次定稿：整组（含外框）在 100% 下再上移 2px、右移 2px（设计 -3/+4） |
| 标题 / 版本 | 中文手写标 + 朱印由 `skin/title-logo.png` 叠加绘制，不参与顶图渐变拉伸；版本号 `VersionLabel` `x=960..1124, y=40..92` 运行时绘制 |
| 窗口按钮 | 最小化 `x=1242..1315`、最大化 `x=1323..1396`、关闭 `x=1403..1476`，`y=20..103` |
| 第一步卡片 | `x=35..1453, y=182..332`；浏览 `x=235..491`、路径 `x=534..1232`、搜索/备份格式 `x=1265..1406`，均在 `y=207..279`；说明行 `y=282..320` |
| 第二步卡片 | `x=35..1453, y=356..643`；标题在白色卡片上；表头和分区共享浅蓝托盘 `x=64..1416, y=445..636`（从标题下方开始）；收起行内嵌于 `x=91..1397, y=515..603` |
| 分区列 | 四列居中：盘符/类型、磁盘、分区、容量·可用；磁盘型号/卷标超出本列时省略，不遮住分区号或容量；当前系统完整显示 |
| 第三步卡片 | `x=35..1453, y=667..786`；白底主按钮 `x=235..491, y=690..762`（72 高，与浏览按钮同款/同字号），未启用时灰字 |
| 还原模式动作行 | 主按钮、静默 `x=560..710`、更多功能 `x=1185..1425`，`y=692..762`；异机还原/安装到启动已收进「更多功能>>」菜单 |
| 备份模式动作行 | 主按钮、静默；同时备份 ESP `740..980`、CPU 限速 `995..1175`、更多功能 `1185..1425`；静默/ESP/CPU 限速统一 `y=692..762` |
| 底部装饰条 | 第三步卡片下方、状态栏上方 `y=810..840`；`skin/bottom-band.png`（1496×30）缩放绘制；上方顶栏底部是同一图的 180° 翻转版 |
| 状态栏 | `y=840..899`；左侧状态文字占 `x=83..735`，进度条/百分比只在右半区 `x=750..1232`；右侧论坛入口同为 23px、`#4A7B8B` |

2026-12-05 用户定稿：顶部装饰条下沿、三张白色卡片之间、底部装饰条上沿这四处间距相等，
设计稿统一为 **24px**（`127→151`、`301→325`、`612→636`、`755→779`）；
三张卡内部控件随卡片整体平移，第二步卡片只收上沿 2px、内部表格位置不变。

2026-12-09 用户定稿：标题栏在 100% 下再增高 **19px**（设计 +31），装饰条、
卡片、底栏和状态栏随标题栏整体 +31；100% 成图为 **874×556**。
同日第二次定稿：顶图不允许“下移后另补一段渐变”，否则接缝会形成第二个顶；
回纹以上的渐变必须从窗口最顶部直接拉伸到装饰条顶部。手写标/朱印由
`title-logo.png` 单独叠加，不受顶图纵向拉伸影响；页签整组（含外框）在
100% 下再上移 2px、右移 2px。参考 `界面设计\应该的界面.png` 与
`界面设计\透明顶部.png`。

实现约束：

- 布局坐标统一由 XML 定义；`CMainForm::ApplyModeUi()` 只切换同槽控件、文案与各模式状态。
  `main_skin_metrics.h` 同步窗口和自绘控件尺寸。
- 顶栏/底栏使用用户提供的位图（`TopArt` / `TopBand` / `BottomArt` 自绘控件）；
  `CTopArtUI` 优先使用 `top-fixed-100/200.png`，按 1:1 画到装饰条顶部
  （128 设计），不再裁源图行数或纵向拉伸；底边仍用末行垫在 `TopBand`
  下方，避免缺图/半透明时露白。fixed 资产缺失时才回退旧 `top-100/top-200`
  的“单顶”拉伸路径（顶部像素 `PixelOffsetModeNone`、首行最近邻、其余双线性）。
  卡片、表托盘和状态栏仍由矢量控件绘制，避免整张截图在收窄后留下灰边。
  位图缺失时保留旧渐变兜底。
- 顶栏位图使用前清掉了图内旧页签白色贴片；页签、版本号、窗口按钮由控件叠加，
  保证切换「备份」/「恢复」时选中贴片仍会移动。
- `skin/title-logo.png` 与 `main-chrome.png` 保留为设计参考/兜底，不再作为主窗口背景。
- `package` 从 `skin/` 复制 `main.xml`、`main-chrome.png`、`title-logo.png`、
  `top-100.png`、`top-200.png`、`top-band.png`、`bottom-band.png` 及三个对话框 XML；
  GUI 统一从 `AppDir()` 读，双架构共用。
- 「更多功能」原生弹出菜单改为 `MF_OWNERDRAW` 自绘：字体、行高、勾选/禁用/分隔线
  按 `main_skin::Scale().font` 缩放，高分屏不再固定小字。
- 继续保留原生 EDIT 的字体、拖放、剪贴板和输入行为；两个模式的路径框分别提示镜像来源与备份保存路径。
- 分区型号、容量来自本机真实枚举，与原设计稿中的示例数据不同，不属于布局差异。

## 7. 定稿几何与历史测量的完整查阅资料

以下从11/14分层前AGENTS §15原样迁入，保留日期和原始测量，避免丢失用户设计依据。
870宽/浅色顶栏是历史来源；后续745宽/蓝渐变与两模式一致几何优先。相同表中旧坐标不是新版命令。
不能以“早年截图通过”替代本次真实GUI验收；不要为了迁移资料重新修改产品布局。

## 15. UI 外观设计（1:1 对齐老项目 WPF，2026-09-05 定稿；2026-09-13 逐像素校准完成）

老界面（`SysRestore/src/ZjRestore.Gui/MainWindow.xaml`，870×410，无边框圆角）**外观确认无问题**，C++ 版照抄布局，只换实现（WPF XAML → Duilib XML）。详细映射见 `docs/ui-design.md`，骨架见 `skin/main.xml`。

布局速览（上→下）：
1. **顶栏**（`#f7f9fc`）：左=模式 Tab（Radio：`镜像恢复为系统` / `系统备份为镜像`，选中下划线 `#96aaf0`）+ 中=标题`芥子还原 v0.1` + 右=最小化/最大化/关闭（关闭 hover `#e81123`）。
2. **第一步**（白卡）：`浏览系统镜像文件`按钮 + 镜像路径圆角输入框；第二行`镜像说明：`+ 子镜像下拉（`Index - Name`）/ 备注输入。
3. **第二步**（`#f0f5ff` 蓝卡）：`系统安装位置` + 四列分区下拉（`盘符·系统类型 | 磁盘 | 分区 | 容量·可用`，行内含用量进度条）。
4. **第三步行**：大主按钮（`开始恢复系统`，`#8ca0de`，禁用态 `#e2e6ee`）+ 右侧`静默模式`勾选、`格式：`下拉（`.esd(慢速小体积)`/`.wim(正常大小)`/`.wim(高速大体积)`）、`清除引导项`、`生成启动菜单`。
5. **状态栏**（`#fafbfe`）：`执行进度` + 进度条（`#6a5ce0`）。

配色/字体 token（Duilib 与 WPF 对齐，勿自创）：
`bg #eef1f6 / card #ffffff / blue-card #f0f5ff / text #1b2432 / secondary #5f6c80 / border #dfe5ee / accent #2b5ce0 / primary #8ca0de / orange-step #e08a2e / progress #6a5ce0`；字号 14–16，标题 20 Bold。

> **顶栏改版（2026-09-16 用户规格）**：顶栏由浅色 `#f7f9fc` 改为**蓝色水平渐变**（左 `#8aa0e6` ≈ Tab 区较浅 → 右 `#5c74d0` ≈ 标题区更深，中点即用户指定的 RGB(111,133,222)）；选中 Tab 用**更深的蓝圆角底** `#3d53be` + 白字白图标，未选中 Tab 浅蓝白字 `#d7e0f7`；标题白字、副标题 `#dce4f8`；窗口按钮字形浅色 `#e8edfb`、hover 半透明白、关闭 hover 红底。渐变用新自绘控件 `TopBar`（经典 `CControlUI` 只支持纯色 `bkcolor`），左侧 Tab 文案改为 `文件→系统` / `系统→文件`。

控件名与老项目一一对应（`ModeRestore/ModeBackup/ImagePath/ImageIndexBox/NoteText/PartitionBox/MainAction/Silent/FormatBox/Progress/StatusText`），C++ 侧用同名 id，便于对照 `MainWindow.xaml.cs` 移植逻辑。

**实现方式（全自绘，零图片资源）**：经典库的 `Button/Option/CheckBox/Combo/Progress` **没有"无图回退"**（图片链为空时什么都不画），所以在 `CMainForm::CreateControl()` 里注入 `src/gui/ui_skin.cpp` 的 10 个自绘类：`SkinButton`（圆角按钮）/ `SkinEdit`（圆角输入框，`underline="true"` 时只画底边）/ `SkinLabel`（圆角徽标与文字）/ `TabOption`（模式页签，选中态底部圆角下划线）/ `GlyphCheck`（勾选框）/ `RoundProgress`（圆角进度条）/ `PartItem`（四列分区行，重写 `DoPaint`+`DrawItemText` 以便收起框也显示）/ `TextItem`（纯文字下拉条目）/ `TitleLabel`（标题+副标题）/ `WinBtn`（最小化/最大化/关闭）。**必须用这些新标签名**（内建名会被 `UIDlgBuilder` 拦截，见 PIT-016④）。控件映射表见 `docs/ui-design.md §2`。

**实测几何（对 `界面1.png` 逐像素，屏幕坐标；XML 里写的是面板坐标 = 屏幕坐标 −2，见 `docs/ui-design.md §6.6`）**：

| 元素 | 实测值 |
|---|---|
| 窗口 | **745×410**（2026-09-17 由 870 收窄 −125；靠右元素左移，靠左不动）；`CreateRoundRectRgn` 圆角 24（`borderround` 是直径） |
| 外框 1px 环 | 左 `#e1e7ef` / 右 `#d6dbe3`（露底色 `#eef1f6`） |
| 顶栏 | 高 52，`#f7f9fc` |
| 第一步卡片 | x18..851 y66..142，边框 `#f4f6f9` |
| 第二步卡片 | x18..851 y151..285，边框 `#f8f8fb` |
| 表头带 | x35..836 y194..224，`#e8effb` |
| 分区下拉 | y230..273，边框 `#c9d6f2` |
| 浏览按钮 | x102..241 y78..117，边框 `#eef1f6` |
| 主按钮 | x119..239 y295..333，底 `#e2e6ee`、字 `#9aa3b2` |
| 状态栏分隔线 | y372，`#eef1f6` |
| 分区行文字 | 三带：磁盘型号 mid−9 / 盘符列 mid / 卷标·可用 mid+9（老图 y241.5 / 251 / 261） |
| `镜像说明：` | 文字 y120..131（右对齐到 x232），其右侧老图为空；新设计改为「只留一根横线」，底线收在 y137（第一步卡片内） |

**两个模式的几何：第一/二步与第三步主按钮完全一致（切换时不跳），差异只在第三步右侧。** 别把两张老图搞混：`界面1.png` 是**备份模式**（"备份源分区"/"开始备份系统"），`old1.png` 才是还原模式。实测老图备份模式的内容整体比还原模式低 7px、第一步卡片高 7px —— 但那会让模式切换时画面明显错位，**按用户要求统一成一套几何**（若日后要 1:1 复刻老图，原始实测值是：卡1 y66..149 / 卡2 y158..292 / 表头带 y201..231 / 分区下拉 y237..280 / 主按钮 y302..339）。

| 第三步右侧（面板坐标，2026-09-17 收窄后实测；2026-10-03 加「日志」按钮） | 还原模式 | 备份模式 |
|---|---|---|
| 静默模式 | 勾选框起点 x**360**（文字到 460） | 勾选框 x**250**.. + 文字（面板） |
| 日志（支持包，还原专属） | x466..524（悬停提示"搜集还原日志与诊断信息并打包到桌面"） | —（隐藏） |
| 格式： | —（隐藏） | 标签 x350..388（**右对齐**）+ 下拉 x388..510 |
| 清除引导项 / 生成安装菜单 | x530..612 / x618..706 | **同样显示**，位置相同 |

- 两模式的「清除引导项 / 生成启动菜单」**都显示**（备份模式不是只剩一个主按钮）。
- 主按钮初值两模式都是**灰色**：`UpdateMainAction()` 条件统一为 `!m_wimPath.empty() && m_selPart >= 0 && !m_busy`，选完第一、二步才转蓝。
- `FormatBox` 的条目是 XML 静态写的（`.esd(慢速小体积)` / `.wim(正常大小)` / `.wim(高速大体积)`），首次显示前没有选中项 → 收起框空白，需 `SelectItem(0)` 补默认值。
- **标签与下拉要贴紧**：`CTextItemUI` 内部文字有固定左缩进 `kItemPadX`（`ui_skin.cpp`，2026-09-17 由 10 调到 6）；`格式：` 用 `align="right"` 让文字右边界顶到下拉左边界（x388），间隔只剩下拉内部的 6px。
- 窗口按钮（两模式相同）：最小化/最大化/关闭在 x618..658 / 659..699 / 700..740，图标均 y23..32；最大化方框实心 9×9。
- 第三步右侧控件的 `SetPos` 必须在**两个分支里都写**（切回还原模式要复位），见 `CMainForm::ApplyModeUi()`；「日志」按钮为还原模式专属（备份模式 `Vis=false`）。
- 第一步备注行的横线（"镜像说明/备份备注"右侧）长度与上方输入框**等宽**：x251..710。

**验收环**：`tools/ui/shot.ps1`（启动 → 抓窗口 → PNG；**2026-09-26 改用 `PrintWindow` 抓窗口本体**——原 `CopyFromScreen` 抓的是屏幕，`SetForegroundWindow` 被前台锁定规则拒绝时抓到的是桌面/控制台；抓空回退屏幕方式；并置 `HWND_TOPMOST`。另：`dist\` 根 exe 是 x86 启动器，x64 上自举后父进程退出[ExitCode=0]，脚本会自动跟进 `dist\x64\` 子进程，手动跑建议直接 `-Exe dist\x64\SysRecoverUI.exe`）+ `tools/ui/diff.ps1`（逐像素比对，`Tol=30`）；交互态（模式切换后）用 `PostMessage(WM_LBUTTONDOWN/WM_LBUTTONUP)` 点击后截图。差异率收敛 8.57% → 6.66%（关闭分区行区域）；剩余集中在文字抗锯齿边缘（GDI vs WPF 渲染后端固有差异）与"老图有分区数据 / 本机非管理员读不到"的分区行。**脚本必须保持纯 ASCII**（PowerShell 5.1 对无 BOM 的 `.ps1` 按 ANSI 解析，中文注释会直接把解析器打挂；同理 `param()` 必须是脚本第一条语句）。**注意：GUI 现已带 `requireAdministrator` 清单（PIT-018），非管理员会话下这两个脚本启动 GUI 会弹 UAC 并阻塞到超时** —— 要么在管理员 PowerShell 里跑，要么先人工点一次；纯外观改动（不碰 `SysRecoverUI.{rc,manifest}` 与链接规则）时可直接用「界面源码未变 ⇒ 界面未变」论证，免掉截图回归。

## 8. 国际化机制与查阅命令

以下为原AGENTS §18机制资料。规则仍在AGENTS §18，自动补写只是辅助工具、手写Tr合法；
旧文件数/词条数不作为规范。GUI/CLI提示与日志/契约的翻译边界不因搬家改变。

## 18. 国际化纪律（i18n，PLAN §14；2026-09-27 M2+M3 落地）

> 一句话：**键 = 中文源文本**；中文界面不查表，其它语言查 lang/<tag>.lang；漏了也只是显示原文，不会崩。

### 18.1 机制（src/common/i18n.{h,cpp}）
| 项 | 值 |
|---|---|
| 键 | **中文源文本本身**（Tr(L开始备份系统) → key 就是 开始备份系统）。没有 T(id) 消息 ID |
| 语言判定 | InitI18n(forced)：显式 --lang xx → SYSRECOVER_LANG → GetUserDefaultUILanguage()（主语言低 10 位 == 0x04 → zh-CN，否则 en） |
| 回退链 | lang/<tag>.lang（主）→ lang/en.lang（通用）→ **源文本**（永不掉 key、永不崩界面） |
| 词典位置 | <AppDir()>\lang\*.lang（AppDir 在 exe 位于 x86//x64/ 时自动上移一级，与 skin/bootfiles 同规则） |
| 皮肤 XML | **文件不改**：LoadSkinXml() 读 UTF-8 源文件、按词典把引号属性值翻成宽串，返回以 < 开头的内存 XML 给 Duilib（UIDlgBuilder.cpp:17，GetResourceType() 默认 UILIB_FILE 才走这条路） |
| 宽串 | Tr(const wchar_t*) 先查 g_wide 缓存 → W2U8 后查窄表 → 命中再 U2W 存回缓存（节点地址不受 rehash 影响，可长期返回） |

### 18.2 .lang 格式（key=value，UTF-8，可带 BOM）
- 每行一条；# 开头 = 注释；空行跳过；**不做 strip** —— 键值可以带前导/尾随空格（' 备份'、'    已用 '）。
- 分隔符 = **首个「未转义」的 =**（\ 会转义紧随其后的字符）。
- 转义：\n \r \t \\ **\=**。\= 必需 —— 备份失败(rc=%d):  这类词条的**键本身含 =**，不转义会被解析器从中间截断（写入端 tools/i18n-wrap.py::lang_escape、C++ Unescape/LoadTextLocked、门禁 check-i18n.py::split_entry **三端必须同口径**，单测 i18n_escaping_and_equals_split 守着）。
- **译文只能改 tools/i18n-en.py（EN 表）**，再 python tools/i18n-wrap.py --gen-lang 生成 lang/en.lang。直接改 .lang 会被门禁 C5 拦下。

### 18.3 工作流
1. 新增/改中文 UI 文案（面向用户的文案最终必须使用 `Tr()`；可以直接手写，也可以由工具补写，不能重复包裹）。
2. python tools/i18n-wrap.py --apply 辅助补写（幂等；范围以脚本 `WRAP_FILES` 为准，不写死文件数量；新文件/头文件仍须通过全部源码检查）。
3. python tools/i18n-wrap.py --skeleton 把新键补进 tools/i18n-en.py（**已译值原样保留**）。
4. 填英文 value → python tools/i18n-wrap.py --gen-lang → lang/en.lang。
5. mingw32-make -f Makefile check → mingw32-make -f Makefile package（分开跑，见 §17.2）。
- 改**救援层/契约/日志**的文本**不要**走这套（见 18.4）。

### 18.4 翻译边界（红线）
**翻**：GUI 皮肤属性、GUI/CLI 面向用户的提示、advice 文案、命令帮助。
**不翻**：Log*/AppendHistory/Progress*（机器可读）、跨层契约（restore-task.conf / _zjresy*.log / progress.json）、救援层屏幕、**品牌名**（芥子还原→SeedRe、SysRecover、一键还原恢复环境→SysRecover Recovery Environment）。
> 门禁 C1 会扫**全部** src/**/*.{cpp,h}：每个含 CJK 的字符串 run，callee 必须是 Tr 或 SKIP_CALLS 白名单。

### 18.5 门禁 tools/check-i18n.py（已挂 make check）
| 码 | 拦什么 |
|---|---|
| C1 | 源码里该翻却没包 Tr() 的中文字面量 |
| C2 | 键在 lang/en.lang 缺失 / .lang 里有源码已不存在的**死键**（改文案忘了 --gen-lang） |
| C3 | 英文 value 里残留汉字（漏译/半译） |
| C4 | 中英 **printf 占位符序列**不一致（%d %u %s %ls %zu %.1f %04X %3d%%，%% 不计） |
| C5 | lang/en.lang 与 tools/i18n-en.py 不同步、或译文表有空 value |

### 18.6 常用命令
```powershell
python tools/extract-strings.py            # 字符串账本 → build/msg-ledger.tsv（统计口径，≠词条数）
python tools/i18n-wrap.py                  # 演练：列出将做的回填
python tools/i18n-wrap.py --apply          # 落盘回填（幂等）
python tools/i18n-wrap.py --skeleton       # 补新键 / 报进度 N/M
python tools/i18n-wrap.py --gen-lang       # 译文表 → lang/en.lang
python tools/check-i18n.py                 # 单独跑门禁
SysRecover.exe --lang en help              # CLI 指定语言
set SYSRECOVER_LANG=en && SysRecover.exe   # 环境变量指定语言（机房批量）
```
- 词条数量与语言文件体积以当次 `check-i18n.py` 实测为准，不把易过期数字写成规范。

## 19. 程序图标（2026-11-16 用户定稿）

用户原话：软件文件夹里"有 4 个可执行文件带有软件图标……只保留一个 GUI 入口程序带图标，
这样用户看到就不会弄混，一目了然地可以选择带图标的文件做入口"；随后澄清
**"打包的单文件可不能没有图标"** —— 文件夹与单文件成品是两件事，不冲突。

**文件夹里**（解压后的程序目录）：

| 文件 | 图标 | 说明 |
|---|---|---|
| 根目录 `SysRecoverUI.exe` | **有** | x86 通用 GUI 入口，用户双击的就是它（`src/launcher/SysRecoverLauncherUI.rc`） |
| `x64\SysRecoverUI.exe` | **有** | x64 真程序；在子目录里，不与根目录入口混淆（纯 x64 PE 直接跑它） |
| 根目录 `SysRecoverUI_x86.exe` | 无 | x86 真程序，由入口自动选中；用 `-DZJ_GUI_NO_ICON` 编同一份 rc |
| `SysRecover.exe` / `x64\SysRecover.exe` / `SysRecover_x86.exe` | 无 | 命令行（CLI 从来不带图标） |
| `SysRecoverCheck*.exe` | 无 | 镜像检查工具 |
| `bootfiles\portable-stub-gui.exe` | 有 | 不是入口：它是**单文件的头部**，单文件的图标就来自它 |
| `bootfiles\portable-stub.exe` | 无 | 控制台 stub（CLI 单文件用） |

**单文件成品**（`dist\SysRecover-Portable.exe`）：**必须有图标**，它是唯一交付物。
`SysRecover-Portable-CLI.exe` 保持 CLI 语义，不带图标。

- 窗口/任务栏图标不靠内嵌：`src/gui/main_win.cpp` 先试 exe 资源 id=1（老包/自打包仍带），
  没有就运行时读 `<AppDir>\resources\SysRecover.ico`，再没有退回 `IDI_APPLICATION`。
  所以去掉内嵌图标不影响窗口外观，但**删掉 `resources\SysRecover.ico` 会让窗口图标变默认**。
- 打包：`make package` 会把 `resources\SysRecover.ico` 复制到 `dist\resources\`（120 KB）。
- GUI「更多功能 → 打包成单文件」优先取 `bootfiles\portable-stub-gui.exe`，
  这样用户自己打的包也有图标、双击不闪控制台。
- 自动核对：`mingw32-make icons`（`tools/check-icons.ps1 -Path dist -RequirePortable`，
  直接读 PE 资源目录）。`make check` 里也会先核对已存在的 dist exe；
  单文件成品要等 `portable` 之后再跑 `icons`。
- 若要把 CLI 单文件也做上图标，给 Makefile 里 CLI 的 worker/stub 两条链接命令
  加回 `$(PORTABLE_RC)`。

## 20. 文案与「更多功能」定稿（2026-11-18 用户逐条裁定）

> §1–§15 的早期界面文字（`开始恢复系统`、`静默模式`、`格式：` 等）是历史来源，
> 不再代表当前界面。本节是当前生效的文案口径；实施记录见 docs/41 §34。

**术语**：主界面动作词显示为「**恢复**」（`开始恢复`、`恢复系统`、`恢复镜像`、
`恢复后`），页签为「备份 / 恢复」。产品名「芥子还原」、旧名「九转还原」、
Windows「系统还原」「还原点」保留原词；`恢复环境`、`恢复分区`、`恢复密钥`、
`数据无法恢复`、`启动状态已恢复` 是固定概念/另一种含义。澄清：
`还原到装机前的旧系统`、`返回旧系统` 不变。

**主界面**

| 位置 | 定稿文案 |
|---|---|
| 主按钮 | `开始恢复`（恢复）/ `开始备份`（备份），两模式同位置同快捷键 E |
| 第二步标题 | `系统安装位置`（保持）；hint：`选择要把镜像恢复到的目标分区（移动盘已隐藏）` |
| 备份源 hint | `选择要备份为镜像的源分区（移动盘已隐藏）` |
| 静默 tooltip | **按模式分别说明**，并写明会跳过 BitLocker/磁盘健康提醒；备份模式说明跳过的只是完成提示 |
| 保存格式下拉 | 收起框直接显示当前格式（`esd(慢)`/`wim(中)`/`wim(快)`），不再只写「类型」 |
| 右下角链接 | `反馈`（快捷键 F）；tooltip = `反馈与问题讨论：<网址>`，网址唯一来源 `main_form_notice.cpp::kSiteUrl` |
| `更多功能M>>` tooltip | 只列能力概览（镜像检查、修复引导、启动菜单整理、开机热键、ISO 提取、打包/解压、旧系统与日志） |

**「更多功能」菜单**

- 两种模式都有的项：`从 ISO 中提取 ESD/WIM 文件…`、`显示 USB 设备`、
  `把本程序打包成单文件…`、`把本程序解压到文件夹…`、`查看待执行任务…`、
  `还原到装机前的旧系统…`、`查看与管理受保护的旧系统归档…`、
  `自删除本程序…`、`删除后备恢复系统…`、`删除日志（当前会话除外）…`。
- `自删除本程序…` 的确认弹窗另有两个可勾选项：`删除引导菜单`（含救援层/救援文件）
  与 `删除后备恢复系统（保留的旧系统）`；不存在时置灰，默认不勾选。
  `删除后备恢复系统…` 是独立入口，删除保留的旧系统 `~old`，不影响
  `.zj-rollback` 归档。
- `把本程序打包成单文件…` 与 `把本程序解压到文件夹…` **互斥**：按本次是否由单文件
  启动置灰无效的一条（判据 `IsPortableRuntime()`；流程内再兜一层，不靠菜单状态）。
- **菜单点号规则（2026-11-18 用户定稿）**：点下去还会弹下一步（确认框、选择框、
  文件夹/文件对话框、密码框）的项以 `…` 结尾；立即开始执行、或只是开关状态的项不加。
  按此规则：`修复引导…`、`整理启动菜单（本程序与固件残留）…`、`移除启动还原菜单…`、
  `镜像检查（完整校验）…`、`导出本机硬盘驱动供异机还原…`、`增量备份（追加到当前镜像）…`、
  `加密备份为 .zje 格式，用密码保护镜像…`、`从 ISO 中提取 ESD/WIM 文件…`、
  `把本程序打包成单文件…`、`把本程序解压到文件夹…`、`查看待执行任务…`、
  `还原到装机前的旧系统…`、`查看与管理受保护的旧系统归档…`、`安装到启动…`、
  `设置开机热键…`、自删除本程序、
  删除后备恢复系统、删除日志
  带点号；`打包日志`、`显示 USB 设备（默认隐藏，谨慎选择）`、
  `还原前完整校验镜像（默认关，较耗时）` 不带。
- 启动菜单项：`安装到启动…`、`设置开机热键…`（仅 UEFI 常驻启动项可用）、
  `整理启动菜单（本程序与固件残留）`、`移除启动还原菜单`。热键可选 F1–F12、
  Delete、Esc，存在第三方占用时不覆盖；对话框标题/提示不带菜单点号；
  相关 tooltip、确认框/提示与结果必须用同一名称。
- **高分屏（2026-12-01 用户定稿）**：菜单改为 `MF_OWNERDRAW` 自绘，字体
  `24×main_skin::Scale().font`、行高 `40×Scale().y`，勾选/禁用/分隔线/悬停同步缩放；
  不再使用系统原生菜单的固定小字。文案和命令号不变。

**还原确认框（需要重启时）**

| 按钮 | 含义 |
|---|---|
| `取消` | 不执行 |
| `先解压再重启`（默认，A 引擎 swap） | 先在 Windows 侧解压到暂存目录，重启进 Linux 交换；可保留旧系统 |
| `重启后清空还原`（B 引擎 block） | 重启进 Linux 清空目标后再解压；不可回退；异机还原时置灰 |

勾选项：`复用已有解压系统（不勾选则重新解压）`、
`保留旧系统（勾选后可返回旧系统）` / `保留本次操作前的系统（只保留一个旧系统）`、
`改机器名：<名字>`、`格式化目标分区（不勾选则保留文件系统、只清空内容）`。

2026-12-09 用户定稿：目标已有 `~old` 时只保留一个旧系统。勾选项固定为
`保留本次操作前的系统（只保留一个旧系统）`（勾选且禁用）；选择“先解压再重启”
或“重启后清空还原”后必须再弹一次 `删除以前的旧系统` 确认：
`继续还原会删除以前的 ~OLD；本次操作前的系统将成为唯一旧系统`（B 引擎另说明
不会保留本次操作前的系统）。取消/ESC 不写盘。还原失败时 Linux 救援菜单提供
`[4] 返回安装前系统`，返回 `~old`（新任务）或 `~discard`（旧任务）后清任务、
交还启动顺序并重启，不再只给重试/重启/专家命令行。

**单实例对话框**（`skin/instance.xml`）：标题 `「芥子还原」已在运行`；
按钮 `切回已打开窗口`（默认）/ `使用本次启动` / `退出本次启动`；
旧实例忙时置灰「使用本次启动」，并把提示改成
`已打开的程序正在备份或还原，不能同时再开一个：`（只置灰不说明视为缺陷）。
