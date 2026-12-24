#include <algorithm>
#include <string>
#include <vector>
#include "common/i18n.h"
#include "wizard_view.h"

using seedrecover::Tr;
namespace wizard {
const wchar_t* taskTitle(Task t) {
    switch (t) {
    case Task::Install: return Tr(L"重装 Windows");
    case Task::Backup: return Tr(L"备份系统");
    case Task::Boot: return Tr(L"添加开机恢复入口");
    case Task::Verify: return Tr(L"检查镜像");
    default: return Tr(L"恢复系统备份");
    }
}

void select(CPaintManagerUI& pm, const wchar_t* name, int index) {
    auto* c = static_cast<CComboUI*>(pm.FindControl(name));
    if (!c || c->GetCurSel()==index || index<0 || index>=c->GetCount()) return;
    // Hidden Duilib combos propagate internal visibility to their options.
    // Use a silent selection while the parent is temporarily visible.
    bool before = c->IsVisible();
    if (!before) c->SetVisible(true);
    c->SelectItem(index,false,false);
    if (!before) c->SetVisible(false);
}

int selection(CPaintManagerUI& pm, const wchar_t* name) {
    auto* c = static_cast<CComboUI*>(pm.FindControl(name));
    return c ? c->GetCurSel() : -1;
}
bool checked(CPaintManagerUI& pm, const wchar_t* name) {
    auto* c = static_cast<COptionUI*>(pm.FindControl(name));
    return c && c->IsSelected();
}
void check(CPaintManagerUI& pm, const wchar_t* name, bool selected) {
    if (auto* c = static_cast<COptionUI*>(pm.FindControl(name)))
        c->Selected(selected,false);
}
void init(CPaintManagerUI& pm) {
    for (const auto* name : {L"ImageIndexBox",L"PartitionBox",L"FormatBox",L"MethodBox",L"CpuCapBox"}) {
        auto* c = static_cast<CComboUI*>(pm.FindControl(name));
        if (c) c->SetDropBoxSize({0,main_skin::Y(206)});
    }
    for (const auto* name : {L"FormatBox",L"MethodBox",L"CpuCapBox"})
        if (selection(pm,name)<0) select(pm,name,0);
}

std::wstring View::settings(Task t) const {
    std::wstring out;
    auto appendText = [&](const std::wstring& partText) {
        if (!out.empty()) out += Tr(L"  ·  ");
        out += partText;
    };
    if (t==Task::Backup) {
        if (append()) appendText(Tr(L"追加时间点"));
        if (method==1 || method==4) appendText(Tr(L"离线备份"));
        if (reboot()) appendText(Tr(L"重启后备份"));
        appendText(format==0?Tr(L"ESD 省空间"):format==1?Tr(L"WIM 均衡"):Tr(L"WIM 速度优先"));
        if (encrypted) appendText(Tr(L"密码保护"));
        if (esp) appendText(L"ESP");
        if (cap && !reboot()) appendText(L"CPU "+std::to_wstring(cap)+L"%");
        if (silent && !reboot()) appendText(Tr(L"不提示完成"));
    } else if (bootOnly) appendText(Tr(L"只添加开机恢复入口"));
    else {
        if (silent) appendText(Tr(L"跳过确认，必要时自动重启"));
        if (verify) appendText(Tr(L"完整校验"));
        if (universal) appendText(Tr(L"适配其他电脑"));
        if (out.empty()) appendText(completed?Tr(L"默认设置"):Tr(L"默认设置，执行前再次确认"));
    }
    return out;
}
std::wstring View::details(Task t) const {
    const bool backup=t==Task::Backup;
    std::wstring info = taskTitle(bootOnly ? Task::Boot : t);
    info += L"\n";
    info += backup ? Tr(L"备份来源") : Tr(L"写入分区");
    info += L"    "+part+L"\n"+partDetail+L"\n";
    info += backup ? Tr(L"保存到") : Tr(L"镜像文件");
    info += L"    "+path+L"\n"+(backup?note:image)+L"\n";
    info += settings(t);
    return info;
}

Item row(const State& state, const View& v, int index) {
    const Item none{0,L"",L"",L"",false};
    if (index < 0 || index >= 5) return none;
    if (state.page == Page::Help) {
        Item items[] = {
            {0,L"install",Tr(L"什么是安装镜像？"),Tr(L"它包含 Windows 安装文件。选 ISO 后按提示提取 WIM 或 ESD。"),false},
            {0,L"restore",Tr(L"恢复和重装有什么区别？"),Tr(L"恢复会回到备份时的状态，重装使用安装镜像。两者都可能清空目标分区。"),false},
            {0,L"backup",Tr(L"备份放在哪里？"),Tr(L"保存在另一个分区或硬盘。只有云端副本的文件需要先下载到本机。"),false},
            {0,L"shield",Tr(L"在 PE 里如何认准系统盘？"),Tr(L"盘符可能改变。请对照硬盘型号、分区号、卷标和容量。"),false},
            none
        };
        return items[index];
    }
    if (state.page == Page::Tools) {
        Item items[] = {
            {101,L"file",Tr(L"镜像与驱动"),Tr(L"从 ISO 提取安装文件、检查镜像、导出硬盘驱动")},
            {102,L"boot",Tr(L"开机与修复"),Tr(L"修复 Windows 启动、管理开机恢复入口和快捷键")},
            {103,L"old",Tr(L"旧系统与待办任务"),Tr(L"查看重启后执行的任务，找回旧系统里的文件")},
            {104,L"tool",Tr(L"程序与诊断"),Tr(L"检查更新、打包日志、切换单文件版与文件夹版")},
            {105,L"delete",Tr(L"清理与卸载"),Tr(L"删除旧系统、日志或本程序，操作前请核对范围"),true,true}
        };
        return items[index];
    }
    if (state.page != Page::Group) return none;
    switch (state.group) {
    case 1: {
        Item items[] = {
            {18,L"file",Tr(L"从 ISO 提取安装文件"),Tr(L"把 WIM 或 ESD 保存到本地，提取后转到选文件这一步")},
            {1040,L"shield",Tr(L"检查镜像是否完整"),Tr(L"选择文件后，检查整个镜像能否完整读取")},
            {7,L"drive",Tr(L"导出硬盘驱动"),Tr(L"在另一台电脑上恢复 Windows 10 或 11 时使用")},
            none,none
        };
        return items[index];
    }
    case 2: {
        Item items[] = {
            {2,L"boot",Tr(L"修复 Windows 启动"),Tr(L"Windows 无法启动时使用。先查找系统，再确认修复目标。")},
            {v.installed?3:1030,L"restore",v.installed?Tr(L"移除开机恢复入口"):Tr(L"添加开机恢复入口"),
             !v.bootKnown?Tr(L"正在检查启动菜单…"):v.installed?Tr(L"保留镜像文件，移除开机时显示的恢复选项"):Tr(L"选择镜像和分区，设置以后开机时可用的恢复选项"),v.bootKnown},
            {24,L"tool",Tr(L"设置开机快捷键"),Tr(L"为已安装的 UEFI 恢复入口选择快捷键")},
            {15,L"file",Tr(L"整理启动菜单"),Tr(L"检查并清理本程序遗留的启动项和固件记录")},
            none
        };
        return items[index];
    }
    case 3: {
        Item items[] = {
            {12,L"file",Tr(L"查看待执行任务"),Tr(L"检查有没有等待重启的任务，确认后再继续")},
            {13,L"old",Tr(L"返回上一个系统"),v.canReturn ? Tr(L"用保留下来的完整旧系统替换当前系统"):
                 v.bootKnown?Tr(L"没有可直接返回的旧系统"):Tr(L"正在检查旧系统…"),v.canReturn},
            {14,L"folder",Tr(L"查看旧系统文件"),Tr(L"打开旧系统归档目录，取回需要的文件")},
            none,none
        };
        return items[index];
    }
    case 4: {
        Item items[] = {
            {25,L"info",Tr(L"检查更新"),Tr(L"查询原项目发布的版本。安装官方版会替换这个向导版。")},
            {1,L"file",Tr(L"打包诊断日志"),Tr(L"保存到桌面，分享前请检查其中的电脑和文件信息")},
            {8,L"backup",Tr(L"把本程序打包成单文件"),v.portable?Tr(L"当前已经是单文件版"):Tr(L"将程序和所需文件合并到一个 EXE"),!v.portable},
            {9,L"folder",Tr(L"把本程序解压到文件夹"),!v.portable?Tr(L"当前已经是文件夹版"):Tr(L"分开保存程序、恢复环境和驱动目录"),v.portable},
            none
        };
        return items[index];
    }
    case 5: {
        Item items[] = {
            {17,L"delete",Tr(L"删除旧日志"),Tr(L"只保留本次运行产生的日志"),true,true},
            {21,L"delete",Tr(L"删除保留的旧系统"),v.retained?Tr(L"删除后将无法再通过它返回旧系统"):v.bootKnown?
             Tr(L"没有检测到可删除的旧系统"):Tr(L"正在检查旧系统…"),v.retained,true},
            {16,L"delete",Tr(L"删除本程序"),Tr(L"查看将要移除的程序文件、日志和快捷方式"),true,true},
            none,none
        };
        return items[index];
    }
    default: return none;
    }
}

std::wstring hint(const State& f, const View& v) {
    if (f.busy) return v.status;
    if (v.demo) return Tr(L"这里只使用示例数据，不会操作真实分区或重启。");
    const bool bak=f.task==Task::Backup;
    switch (f.page) {
    case Page::Result: return v.status;
    case Page::Home: return Tr(L"重装或恢复前，请先把重要文件备份到其他硬盘。");
    case Page::Help: return Tr(L"可用 Tab 切换控件，空格选择，Alt + H 回到首页。");
    case Page::Group: case Page::Tools: return Tr(L"只在需要维护系统或管理程序时使用这些工具。");
    case Page::Advanced: return Tr(L"更改后请返回核对，确认所有设置。");
    case Page::File:
        if (bak && v.saveProblem==SaveProblem::SameVolume) return Tr(L"不能把备份放在来源分区，请换一个分区。");
        if (bak && v.saveProblem==SaveProblem::WrongType) return Tr(L"请用 .wim 或 .esd 作为文件后缀。密码保护可在高级选项中设置。");
        if (bak && v.saveProblem==SaveProblem::Incomplete) return Tr(L"请输入完整的保存路径和文件名，例如 D:\\Backup\\System.esd。");
        if (!bak && hasExt(v.path,L".iso")) return Tr(L"已识别 ISO 文件，请点击「从 ISO 提取镜像」。");
        if (!bak && v.loading) return Tr(L"正在读取镜像…");
        if (!bak && !v.path.empty() && !f.file) return Tr(L"无法读取镜像，请检查文件和路径，或重新选择。");
        if (bak && f.file) return v.encrypted ? Tr(L"已设置密码保护，实际保存的文件后缀为 .zje。") : Tr(L"请确认保存位置有足够的可用空间。");
        if (bak) return Tr(L"请选择另一个分区，避免把备份保存在来源分区里。");
        if (f.task==Task::Verify) return Tr(L"选好文件后，点击右下角的「检查镜像」。");
        if (v.bootOnly) return Tr(L"将只添加开机恢复入口。请选择镜像和目标分区。");
        return Tr(L"也可以把本地的镜像文件拖到这里。");
    case Page::Partition:
        if (v.scanning) return Tr(L"正在读取分区信息…");
        if (v.empty && v.bootOnly) return Tr(L"没有可用的目标分区，请连接硬盘后刷新。");
        if (v.empty) return bak?Tr(L"没有可备份的分区，请连接硬盘后刷新。"):Tr(L"没有可用分区。空白硬盘可在上方创建分区。");
        if (v.sourceMissing) return Tr(L"所选源分区没有可用盘符，请先分配盘符再备份");
        return Tr(L"PE 中的盘符可能会变化，请核对型号和容量。");
    case Page::Review:
        if (!f.partition || !f.file) return Tr(L"选择已失效，请返回上一步重新选择。");
        if (v.bootOnly && (!v.bootKnown || v.installed)) return Tr(L"开机恢复入口已存在或仍在检查，请返回工具箱查看。");
        if (v.bootOnly) return Tr(L"开机恢复会绑定所选镜像和目标分区。请勿移动镜像。");
        if (bak && v.append()) return Tr(L"请确认选中了要追加时间点的旧备份。");
        if (bak) return v.reboot()?Tr(L"确认后将重启电脑，请先保存正在编辑的文件。"):
            Tr(L"如有同名备份，开始前会再次询问。");
        if (v.silent) return Tr(L"已启用无人值守，点击执行后将跳过确认，并可能自动重启。");
        return Tr(L"下一步将检查系统并显示最终确认。");
    }
    return {};
}

void render(CPaintManagerUI& pm, const State& f, const View& v) {
    const bool busy=f.busy, bak=f.task==Task::Backup, install=f.task==Task::Install;
    const bool checkOnly=f.task==Task::Verify, bootTask=f.task==Task::Boot;
    auto on = [&](Page page) { return !busy && f.page==page; };
    bool home=on(Page::Home), files=on(Page::File), disk=on(Page::Partition);
    bool review=on(Page::Review), options=on(Page::Advanced), result=on(Page::Result);
    bool tools=on(Page::Tools), group=on(Page::Group), help=on(Page::Help);
    auto find = [&](const wchar_t* id) { return pm.FindControl(id); };
    auto show = [&](bool visible, std::initializer_list<const wchar_t*> names) {
        for (auto id:names) if (auto* c=find(id); c && c->IsVisible()!=visible) c->SetVisible(visible);
    };
    auto enable = [&](const wchar_t* id, bool enabled) {
        if (auto* c=find(id); c && c->IsEnabled()!=enabled) c->SetEnabled(enabled);
    };
    auto text = [&](const wchar_t* id, const std::wstring& value, bool tip=false) {
        if (auto* c=find(id)) {
            if (c->GetText()!=value.c_str()) c->SetText(value.c_str());
            if (tip) c->SetToolTip(value.c_str());
        }
    };
    auto ink = [&](const wchar_t* id,DWORD color) {
        if (auto* c=static_cast<CSkinLabelUI*>(find(id))) c->Ink(color);
    };
    auto rowContent = [&](const wchar_t* id,const wchar_t* icon,const wchar_t* title,const wchar_t* note,
                          bool active=false,bool warning=false) {
        if (auto* c=static_cast<CWizardRowUI*>(find(id))) c->Content(icon,title,note,active,warning,help);
    };
    auto page = [&](const std::wstring& title, const std::wstring& desc) {
        // Keep the current step visible to the task switcher and window readers.
        auto* heading=find(L"PageTitle");
        if (heading && heading->GetText()!=title.c_str()) {
            const std::wstring app=v.demo?Tr(L"芥子还原 · 安全演示"):Tr(L"芥子还原");
            ::SetWindowTextW(pm.GetPaintWindow(),(title+L" - "+app).c_str());
        }
        text(L"PageTitle",title);
        text(L"PageHint",desc,true);
    };
    text(L"Environment",v.demo?Tr(L"安全演示"):v.pe?L"Windows PE":Tr(L"Windows 桌面"));
    text(L"VersionLabel",std::wstring(v.demo?Tr(L"演示版"):Tr(L"向导版"))+L"  "+ui_skin::VersionDisplay().GetData());
    rowContent(L"HomeBtn",f.inTask()?L"back":L"home",f.inTask()?Tr(L"返回首页"):Tr(L"首页"),L"",home);
    rowContent(L"MoreBtn",L"tool",Tr(L"工具箱"),L"",tools || group);
    rowContent(L"HelpBtn",L"help",Tr(L"使用帮助"),L"",help);
    enable(L"HomeBtn",!busy);
    show(!f.inTask(),{L"MoreBtn",L"HelpBtn"});
    enable(L"MoreBtn",!busy);
    enable(L"HelpBtn",!busy);
    show(f.inTask(),{L"TaskName"});
    show(f.inTask() && !checkOnly,{L"StepRail",L"Step1",L"Step2",L"Step3"});
    if (f.inTask()) {
        text(L"TaskName",taskTitle(v.bootOnly ? Task::Boot : f.task));
        text(L"StepRail",std::to_wstring(f.step()));
        text(L"Step1",bak?Tr(L"选择分区"):Tr(L"选择镜像"));
        text(L"Step2",bak?Tr(L"保存位置"):Tr(L"选择分区"));
        text(L"Step3",Tr(L"核对信息"));
        int i=0;
        for (auto* id : {L"Step1",L"Step2",L"Step3"}) ink(id,++i==f.step()?0xFF075EB5:0xFF445670);
    }
    show(home,{L"InstallTask",L"RestoreTask",L"BackupTask"});
    if (home) {
        page(Tr(L"你想做什么？"),Tr(L"选择一项任务，按步骤完成操作。"));
        rowContent(L"InstallTask",L"install",taskTitle(Task::Install),Tr(L"使用 Windows 安装镜像，重新安装系统"));
        rowContent(L"RestoreTask",L"restore",taskTitle(Task::Restore),Tr(L"用以前保存的备份，恢复当时的系统和软件"));
        rowContent(L"BackupTask",L"backup",taskTitle(Task::Backup),Tr(L"把所选分区保存为镜像，以后可以用它恢复"));
    }
    if (tools) page(Tr(L"工具箱"),Tr(L"按用途查找系统维护和程序管理工具。"));
    if (group) {
        State parent=f;
        parent.page=Page::Tools;
        Item cat=row(parent,v,f.group-1);
        page(cat.title,cat.note);
    }
    if (help) page(Tr(L"使用帮助"),Tr(L"第一次使用时，可以先了解下面几个问题。"));
    for (int i=0;i<5;++i) {
        std::wstring id=L"Row"+std::to_wstring(i+1);
        const auto item = row(f,v,i);
        const bool visible=(tools || group || help) && *item.title;
        show(visible,{id.c_str()});
        if (!visible) continue;
        rowContent(id.c_str(),item.icon,item.title,item.note,false,item.danger);
        enable(id.c_str(),item.enabled);
    }
    show(help,{L"SiteLink"});
    show(files,{L"FileLabel",L"ImagePath",L"BrowseBtn",L"NoteLabel"});
    show(files && !bak,{L"SearchBtn",L"IsoBtn"});
    show(files && !bak && !checkOnly,{L"VerifyBtn"});
    show(files && checkOnly,{L"CheckOnlyBtn"});
    show(files && !bak && f.file,{L"ImageIndexBox"});
    show(files && !bak && !f.file,{L"NoteText"});
    show(files && bak,{L"FormatLabel",L"FormatBox",L"NoteInput"});
    if (files) {
        page(checkOnly?Tr(L"检查镜像是否完整"):v.bootOnly?Tr(L"选择开机恢复用的镜像"):
             bak?Tr(L"把备份保存在哪里？"):install?Tr(L"选择 Windows 安装镜像"):Tr(L"选择要恢复的备份"),
             checkOnly?Tr(L"选择一份镜像文件，检查它能否被完整读取。"):
             v.bootOnly?Tr(L"这次只设置开机入口，系统将保持原样。"):
             bak?Tr(L"选好文件夹和文件名，压缩方式可以用默认值。"):
             install?Tr(L"支持 WIM 和 ESD。选择 ISO 时，会先提取其中的安装文件。"):
                     Tr(L"支持 WIM、ESD 和加密的 ZJE 备份。请选对备份时间。"));
        text(L"FileLabel",(v.bootOnly || checkOnly)?Tr(L"镜像文件"):bak?Tr(L"保存到"):install?Tr(L"安装文件"):Tr(L"备份文件"));
        text(L"BrowseBtn",bak?Tr(L"选择位置"):Tr(L"选择文件"));
        text(L"NoteLabel",bak?Tr(L"备份备注（可选）"):install && !v.bootOnly?Tr(L"Windows 版本"):Tr(L"备份时间或版本"));
        text(L"NoteText",hasExt(v.path,L".iso")?Tr(L"请先从 ISO 提取安装文件。"):v.loading ? Tr(L"正在读取镜像…") :
            !v.path.empty()?Tr(L"还没有读取到可用版本，请检查文件。"):Tr(L"选择文件后，这里会列出可用的版本。"));
        enable(L"VerifyBtn",f.file && !checkOnly);
        enable(L"CheckOnlyBtn",f.file && checkOnly);
        if (auto* c=static_cast<CSkinEditUI*>(find(L"ImagePath"))) {
            c->SetPlaceholder(bak?Tr(L"选择位置或输入完整文件路径"):Tr(L"选择文件、拖入镜像或粘贴路径"));
            c->SetToolTip(v.path.c_str());
        }
        if (auto* c=find(L"ImageIndexBox")) c->SetToolTip(v.image.c_str());
    }
    show(disk,{L"DriveLabel",L"PartDetails",L"DriveHint",L"UsbCheck",L"RefreshBtn"});
    show(disk && v.scanning,{L"PartLoadingText"});
    show(disk && !v.scanning,{L"PartitionBox"});
    if (disk) {
        page(v.bootOnly?Tr(L"设置开机恢复的目标分区"):bak?Tr(L"要备份哪个分区？"):install?Tr(L"把 Windows 装到哪里？"):Tr(L"把备份恢复到哪里？"),
             bak?Tr(L"选择包含要备份的系统和文件的分区。"):Tr(L"请核对盘符、卷标、硬盘型号和分区容量。"));
        text(L"DriveLabel",bak?Tr(L"备份来源"):Tr(L"写入分区"));
        text(L"PartDetails",v.scanning?L"":v.partDetail,true);
        text(L"DriveHint",v.usbSelected?Tr(L"已选中 USB 设备，请确认它不是启动盘或存放镜像的硬盘。"):
             v.bootOnly?Tr(L"以后从开机入口执行恢复时，这个分区会被覆盖。"):
             bak?Tr(L"这里只选择备份来源，下一步再选保存位置。"):Tr(L"写入可能清空这个分区。其他重要文件请先另行备份。"));
        check(pm,L"UsbCheck",v.usb);
        enable(L"PartitionBox",!v.empty || (!bak && !v.bootOnly));
        if (auto* c=static_cast<CPartitionComboUI*>(find(L"PartitionBox"))) {
            c->SetEmptyHint(bak?Tr(L"没有找到可备份的分区"):v.bootOnly?Tr(L"没有可用的目标分区"):Tr(L"为空白硬盘创建分区…"));
            c->SetToolTip(v.part.c_str());
        }
    }
    show(result,{L"FinishBtn",L"ResultHint"});
    show(review || result,{L"ReviewPanel",L"FirstLabel",L"FirstValue",L"SecondLabel",L"SecondValue",
                 L"ThirdLabel",L"ThirdValue",L"FourthLabel",L"FourthValue",L"DetailsBtn"});
    show(review,{L"Acknowledge",L"MainAction"});
    ink(L"PageHint",review && (!bak || v.reboot())?0xFF984209:0xFF4D5D73);
    show(review && !bootTask,{L"AdvancedBtn"});
    if (review || result) {
        if (review) page(bak?Tr(L"核对备份信息"):v.bootOnly?Tr(L"核对开机恢复设置"):install?Tr(L"核对重装信息"):Tr(L"核对恢复信息"),
            bak?(v.reboot()?Tr(L"电脑将重启并备份当前系统，期间请勿断电。"):v.append()?Tr(L"新时间点会写入已有备份，之前的时间点会保留。"):
                 Tr(L"请检查备份来源和文件名，确保保存位置有足够空间。")):
            v.bootOnly?Tr(L"将修改启动菜单，今后从该入口恢复会覆盖所选分区。"):
            v.silent?Tr(L"无人值守会跳过风险提示，可能清空目标分区并自动重启。"):
                     Tr(L"目标分区的文件可能全部丢失。请先备份重要文件。"));
        text(L"FirstLabel",bak?Tr(L"备份来源"):Tr(L"写入分区"));
        text(L"FirstValue",v.part,true);
        text(L"SecondLabel",bak?Tr(L"保存到"):Tr(L"镜像文件"));
        text(L"SecondValue",v.path,true);
        text(L"ThirdLabel",bak?Tr(L"备份备注"):Tr(L"所选版本"));
        text(L"ThirdValue",bak?v.note:v.image,true);
        text(L"FourthLabel",Tr(L"任务设置"));
        text(L"FourthValue",v.settings(f.task),true);
        text(L"Acknowledge",bak ? Tr(L"我已核对来源分区和保存位置") :
             v.bootOnly?Tr(L"我已核对镜像和目标分区，同意修改启动菜单"):
             v.silent?Tr(L"我同意跳过后续确认、覆盖目标分区并在需要时自动重启"):
             Tr(L"我已核对目标分区，并已备份重要文件"));
        check(pm,L"Acknowledge",f.checked);
        enable(L"Acknowledge",f.file && f.partition && (!v.bootOnly || (v.bootKnown && !v.installed)));
        text(L"MainAction",bak?(v.reboot()?Tr(L"确认重启备份"):v.append()?Tr(L"确认追加"):Tr(L"开始备份")):
             v.bootOnly?Tr(L"设置开机恢复"):v.silent?Tr(L"立即执行"):Tr(L"检查并继续"));
    }
    if (result) {
        page(v.demo?Tr(L"演示结束"):
             v.staged?Tr(L"重启任务已准备好"):v.partial?Tr(L"部分文件未备份"):
             v.bootOnly?Tr(L"开机恢复入口已添加"):bak?Tr(L"备份已完成"):Tr(L"系统文件已写入"),
             v.demo?Tr(L"这次只演示了操作步骤，没有修改磁盘。"):
             v.staged?Tr(L"任务将在重启后执行。请保持电源连接。"):
             v.partial?Tr(L"请查看日志，单独保存未能读取的重要文件。"):
             v.bootOnly?Tr(L"请保持镜像文件的位置和名称不变。"):
             bak?Tr(L"请妥善保存备份文件，以便以后恢复。"):Tr(L"重启电脑后才能进入写入的系统。"));
        ink(L"PageHint",v.partial?0xFF984209:0xFF4D5D73);
        ink(L"ResultHint",v.partial?0xFF984209:0xFF087464);
        text(L"ResultHint",v.demo?Tr(L"可以返回首页，继续体验其他任务。"):
            v.staged?Tr(L"如果未能自动重启，请按提示手动重启。"):
            v.partial?Tr(L"这份备份不包含跳过的文件。"):
            v.bootOnly?Tr(L"可在「工具箱 → 开机与修复」中移除这个入口。"):
            bak && v.encrypted?Tr(L"请另外保管密码。没有密码将无法恢复。"):
            bak?Tr(L"可在「工具箱 → 镜像与驱动」中检查备份文件。"):
            v.verify?Tr(L"本次已启用完整镜像检查。"):Tr(L"本次只做了结构检查，未完整校验镜像。"),true);
    }
    const bool adjust=busy && bak && f.page==Page::Review && !v.reboot();
    show(options && bak,{L"MethodLabel",L"MethodBox",L"EspChk",L"EncryptBtn"});
    show((options && bak) || adjust,{L"CpuLabel",L"CpuCapBox"});
    show(options && !bak,{L"Universal",L"VerifyCheck"});
    show(options && !bak && (v.bootOnly || (v.bootKnown && !v.installed)),{L"BootCheck"});
    show(options && !bak && !v.bootOnly && (!v.bootKnown || v.installed),{L"BootMenuBtn"});
    enable(L"BootMenuBtn",false);
    show(options,{L"Silent",L"AdvancedHint",L"DoneBtn"});
    if (options) {
        page(Tr(L"高级选项"),bak?Tr(L"一般保留默认设置即可。需要密码保护时，请记好密码。"):
             Tr(L"如无特殊需要，建议保留默认设置。"));
        text(L"Silent",bak?Tr(L"完成备份后不再弹出提示"):Tr(L"无人值守，跳过后续确认并按需自动重启"));
        text(L"EncryptBtn",v.encrypted?Tr(L"关闭密码保护"):Tr(L"设置备份密码"));
        text(L"AdvancedHint",bak?
            (v.reboot()?Tr(L"只支持当前系统分区，不支持密码保护和 ESP。"):
             v.append()?Tr(L"请选已有 WIM 或 ESD，追加不支持密码保护和 ESP。"):
             v.method==1?Tr(L"离线备份只适用于 PE 或未在使用的分区。"):
             v.encrypted?Tr(L"备份将保存为 ZJE 文件。密码丢失后无法找回。"):
             Tr(L"ESP 保存开机引导文件，通常不必勾选。")):
             v.bootOnly?Tr(L"开机恢复入口会绑定这份镜像，不会立即写入系统。"):
             Tr(L"无人值守还会跳过 BitLocker 和硬盘健康提醒，请谨慎启用。"));
        enable(L"Universal",!v.bootOnly);
        enable(L"VerifyCheck",!v.bootOnly);
        enable(L"Silent",bak?!v.reboot():!v.bootOnly);
        enable(L"CpuCapBox",!v.reboot());
        enable(L"EspChk",(!v.append() && !v.reboot()) || v.esp);
        enable(L"EncryptBtn",(!v.append() && !v.reboot()) || v.encrypted);
    }
    if (adjust) enable(L"CpuCapBox",true);
    show(group || ((files || disk || review) && f.step()>1),{L"BackBtn"});
    text(L"BackBtn",group?Tr(L"返回工具箱"):f.step()==1?Tr(L"返回首页"):Tr(L"上一步"));
    show((files || disk) && !checkOnly,{L"NextBtn"});
    text(L"NextBtn",f.step()==2?Tr(L"核对信息"):Tr(L"下一步"));
    enable(L"NextBtn",f.canNext());
    enable(L"MainAction",f.canRun());
    show(busy,{L"RunningTitle",L"RunningPath",L"RunningHint"});
    if (busy) {
        page(Tr(L"正在处理"),f.page==Page::Review ? taskTitle(v.bootOnly ? Task::Boot : f.task) : Tr(L"请等待当前操作完成。"));
        text(L"RunningTitle",v.status,true);
        text(L"RunningPath",f.page==Page::Review ? v.path : L"",true);
        text(L"RunningHint",Tr(L"请保持电源连接。需要停止时，点击关闭按钮查看选项。"));
    } else show(false,{L"Progress",L"PostProgress",L"PercentText"});
}
} // namespace wizard
