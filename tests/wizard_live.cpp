// Isolated integration checks for the real CMainForm. This executable is never packaged.
// This entry point does not link main_win, initialize the system, enumerate disks or start operations.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>
#include "common/i18n.h"
#include "common/selfarch.h"
#include "gui/main_form.h"
#include "gui/wizard_view.h"
#include "gui/confirm_dlg.h"
#include "gui/passwd_dlg.h"
#include "gui/instance_dlg.h"
#include "wim/wim.h"
using namespace seedrecover;

bool ShowReturnOldFlow(HWND,wchar_t) { ::ExitProcess(101); }
bool SeedRecoverSelfDeleteScoped(HWND,bool) { ::ExitProcess(102); }
void SeedRecoverClearLogs(HWND) { ::ExitProcess(103); }
bool SeedRecoverDeleteSwapLeftWithProgress(HWND,const SwapLeftInfo&) { ::ExitProcess(104); }

#define VERIFY_UI(cond) do { if (!(cond)) { fprintf(stderr,"line %d: %s\n",__LINE__,#cond); ::ExitProcess(12); } } while (0)
void TestNativeLayouts(HWND owner);
namespace {
void dump(CPaintManagerUI& pm, HWND h,const wchar_t* name) {
    RECT r={};
    GetClientRect(h,&r);
    HDC dc=CreateCompatibleDC(nullptr);
    BITMAPINFO info={};
    auto& b=info.bmiHeader;
    b.biSize=sizeof(b); b.biWidth=r.right; b.biHeight=-r.bottom; b.biPlanes=1; b.biBitCount=32;
    b.biSizeImage=4*r.right*r.bottom;
    void* bits=nullptr;
    HBITMAP bmp=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
    auto old=::SelectObject(dc,bmp);
    auto* root=pm.GetRoot();
    root->SetPos(r,false);
    root->Paint(dc,r,nullptr);
    GdiFlush();
    BITMAPFILEHEADER header={};
    header.bfType=0x4D42;
    header.bfOffBits=sizeof(header)+sizeof(b);
    header.bfSize=header.bfOffBits+b.biSizeImage;
    FILE* out=_wfopen((std::wstring(name)+L".bmp").c_str(),L"wb");
    VERIFY_UI(out);
    fwrite(&header,1,sizeof(header),out); fwrite(&b,1,sizeof(b),out);
    fwrite(bits,1,b.biSizeImage,out);
    fclose(out);
    ::SelectObject(dc,old); DeleteObject(bmp); DeleteDC(dc);
}
}
class WizardGuiTest : public CMainForm {
    CControlUI* ctrl(const wchar_t* id) {
        auto* c=m_PaintManager.FindControl(id);
        VERIFY_UI(c);
        return c;
    }
    void press(const wchar_t* id) {
        VERIFY_UI(wcscmp(id,L"MainAction") && wcscmp(id,L"BrowseBtn") && wcscmp(id,L"RefreshBtn"));
        auto* c=ctrl(id);
        if (!c->IsVisible() || !c->IsEnabled()) fprintf(stderr,"cannot press %ls\n",id);
        VERIFY_UI(c->IsVisible() && c->IsEnabled() && c->Activate());
    }
    void keyboardAndMouse() {
        LRESULT result=0;
        auto& pm=m_PaintManager;
        // Hidden HWNDs have no invalid region, so show off-screen without activation.
        pm.SetNoActivate(true);
        VERIFY_UI(::SetWindowPos(m_hWnd,nullptr,-24000,-24000,0,0,
                      SWP_NOACTIVATE|SWP_NOSIZE|SWP_NOZORDER|SWP_SHOWWINDOW));
        // The manager defers tab navigation while a layout pass is pending.
        for (int n=0;n<3 && pm.IsUpdateNeeded();++n) {
            ::InvalidateRect(m_hWnd,nullptr,FALSE);
            ::SendMessageW(m_hWnd,WM_PAINT,0,0);
        }
        VERIFY_UI(!pm.IsUpdateNeeded());
        ctrl(L"HomeBtn")->SetFocus();
        VERIFY_UI(pm.PreMessageHandler(WM_KEYDOWN,VK_TAB,0,result));
        ::SendMessageW(m_hWnd,WM_PAINT,0,0);
        VERIFY_UI(pm.GetFocus()==ctrl(L"MoreBtn"));
        ::SendMessageW(m_hWnd,WM_KEYDOWN,VK_SPACE,0);
        ::SendMessageW(m_hWnd,WM_KEYUP,VK_SPACE,0);
        VERIFY_UI(m_flow.page==wizard::Page::Tools);
        VERIFY_UI(pm.PreMessageHandler(WM_SYSCHAR,'h',0,result));
        VERIFY_UI(m_flow.page==wizard::Page::Home);
        RECT r=ctrl(L"InstallTask")->GetPos();
        LPARAM xy=MAKELPARAM((r.left+r.right)/2,(r.top+r.bottom)/2);
        ::SendMessageW(m_hWnd,WM_MOUSEMOVE,0,xy);
        ::SendMessageW(m_hWnd,WM_LBUTTONDOWN,MK_LBUTTON,xy);
        ::SendMessageW(m_hWnd,WM_LBUTTONUP,0,xy);
        VERIFY_UI(m_flow.page==wizard::Page::File && m_flow.task==wizard::Task::Install);
        ::ShowWindow(m_hWnd,SW_HIDE);
    }
    void waitImage() {
        ULONGLONG end=GetTickCount64()+10000;
        DispatchWimListRequest();
        while (m_wimListLoading && GetTickCount64()<end) {
            MSG msg{};
            if (!PeekMessageW(&msg,m_hWnd,WM_WIM_LIST_DONE,WM_WIM_LIST_DONE,PM_REMOVE)) {
                ::Sleep(10); continue;
            }
            DispatchMessageW(&msg);
        }
        VERIFY_UI(!m_wimListLoading && m_imageOk);
        VERIFY_UI(m_imgIdx.size()==2);
    }
    void show(const wchar_t* name) {
        dump(m_PaintManager,m_hWnd,name);
    }
    void inject() {
        DiskInfo demo;
        demo.index=0; demo.model=L"NVMe SSD 1 TB"; demo.style=PartitionStyle::GPT;
        PartitionInfo p;
        p.sizeBytes=256ULL<<30; p.freeBytes=148ULL<<30;
        p.label=L"Windows"; p.partNumber=3; p.fs=L"NTFS"; p.isSystem=true;
        demo.parts.push_back(p);
        p.partNumber=4; p.label=L"Data"; p.isSystem=false; p.sizeBytes=675ULL<<30; p.freeBytes=220ULL<<30;
        demo.parts.push_back(p);
        // Empty drive letters make the legacy scoring functions return without touching a real drive.
        PopulatePartitions({demo});
        VERIFY_UI(m_parts.size()==2 && m_selPart==0);
        for (int i=0;i<2;++i) {
            auto& d=m_parts[i]; d.letter=i?L"D":L"C";
            auto* c=static_cast<CComboUI*>(ctrl(L"PartitionBox"));
            auto* e=static_cast<CPartItemUI*>(c->GetItemAt(i));
            e->SetPart(d.letter.c_str(),L"GPT",L"NTFS",d.isSystem,demo.model.c_str(),d.label.c_str(),
                (Tr(L"磁盘 ")+std::to_wstring(d.diskIndex)+Tr(L" / 分区 ")+std::to_wstring(i+1)).c_str(),
                (Tr(L"总容量 ")+FormatGb(d.sizeBytes)).c_str(),(Tr(L"可用 ")+FormatGb(d.freeBytes)).c_str(),i?67:42);
        }
        UpdateMainAction();
    }
public:
    void InitWindow() override {
        m_bootUi.valid=true;
        m_pe=true;
        m_sysDesc.full=L"Windows 11 Pro";
        ApplyModeUi();
        inject();
    }
    void run(const std::wstring& wim) {
        VERIFY_UI(!m_busy && m_flow.page==wizard::Page::Home && !ctrl(L"PartitionBox")->IsVisible());
        show(L"home");
        keyboardAndMouse();
        show(L"install");
        VERIFY_UI(!ctrl(L"NextBtn")->IsEnabled());
        ctrl(L"ImagePath")->SetText(L"D:\\Installer.iso"); SyncImagePathFromUi();
        VERIFY_UI(!m_wimListLoading && !m_flow.file && ctrl(L"IsoBtn")->IsEnabled());
        ctrl(L"ImagePath")->SetText(wim.c_str()); SyncImagePathFromUi();
        waitImage();
        VERIFY_UI(ctrl(L"NextBtn")->IsEnabled());
        auto* images=static_cast<CComboUI*>(ctrl(L"ImageIndexBox"));
        VERIFY_UI(images->SelectItem(1,false,true));
        VERIFY_UI(m_selImageIndex==m_imgIdx[1]);
        show(L"file");
        press(L"NextBtn");
        VERIFY_UI(m_flow.page==wizard::Page::Partition);
        auto* combo=static_cast<CComboUI*>(ctrl(L"PartitionBox"));
        VERIFY_UI(combo->GetCurSel()==0);
        show(L"partition");
        VERIFY_UI(combo->SelectItem(1,false,true));
        VERIFY_UI(m_selPart==1);
        press(L"NextBtn");
        VERIFY_UI(!ctrl(L"MainAction")->IsEnabled());
        VERIFY_UI(WizardView().part.find(L"D:")!=std::wstring::npos);
        VERIFY_UI(WizardView().image.find(L"Pro")!=std::wstring::npos);
        show(L"review");
        VERIFY_UI(!ctrl(L"CheckOnlyBtn")->IsVisible());
        press(L"Acknowledge");
        VERIFY_UI(m_flow.canRun() && ctrl(L"MainAction")->IsEnabled());
        ctrl(L"MainAction")->SetFocus();
        LRESULT resultKey=0;
        VERIFY_UI(m_PaintManager.GetFocus()==ctrl(L"MainAction"));
        VERIFY_UI(m_PaintManager.PreMessageHandler(WM_KEYDOWN,VK_RETURN,0,resultKey));
        press(L"AdvancedBtn");
        VERIFY_UI(!ctrl(L"MainAction")->IsVisible() && !m_flow.checked);
        press(L"VerifyCheck");
        press(L"Universal");
        VERIFY_UI(m_restoreVerifyImage && IsUniversalChecked());
        press(L"BootCheck");
        VERIFY_UI(!IsSilent() && !m_restoreVerifyImage && !IsUniversalChecked() && WizardView().bootOnly);
        press(L"BootCheck");
        press(L"Silent");
        press(L"DoneBtn");
        VERIFY_UI(!ctrl(L"MainAction")->IsEnabled() && IsSilent());
        press(L"Acknowledge");
        VERIFY_UI(m_flow.canRun());
        m_parts[1].label=L"Changed";
        SyncWizardState();
        VERIFY_UI(!m_flow.canRun() && !wizard::checked(m_PaintManager,L"Acknowledge"));
        press(L"BackBtn"); press(L"BackBtn");
        VERIFY_UI(m_flow.page==wizard::Page::File && m_selImageIndex==m_imgIdx[1]);
        ctrl(L"ImagePath")->SetText(L""); SyncImagePathFromUi();
        VERIFY_UI(!m_imageOk && !m_flow.canNext() && m_wimPath.empty());
        ctrl(L"ImagePath")->SetText(wim.c_str()); SyncImagePathFromUi();
        auto stale=m_wimListGen.load(); press(L"HomeBtn");press(L"BackupTask");
        auto* result=new WimListResult;
        result->path=wim;
        ApplyWimListResult(result,stale);
        VERIFY_UI(!m_imageOk && !IsSilent() && m_backupMode && m_flow.page==wizard::Page::Partition);
        VERIFY_UI(m_backupCold && wizard::selection(m_PaintManager,L"MethodBox")==1);
        VERIFY_UI(m_selPart==0);
        inject();
        show(L"source"); press(L"NextBtn");
        VERIFY_UI(!ctrl(L"NextBtn")->IsEnabled());
        for (const auto* bad: {L"D:\\",L"D:\\text.docx",L"image.wim",L"c:\\test.wim",L"\\test.esd",L"D:\\.wim",L"D:\\tmp\\a?.wim",L"D:\\x.zje"}) {
            ctrl(L"ImagePath")->SetText(bad); SyncImagePathFromUi();
            VERIFY_UI(!m_flow.canNext() && !ctrl(L"NextBtn")->IsEnabled());
        }
        ctrl(L"ImagePath")->SetText(L"\\\\server\\data\\Backup.esd"); SyncImagePathFromUi();
        VERIFY_UI(m_flow.canNext());
        ctrl(L"ImagePath")->SetText(L"D:\\Backup\\System.wim"); SyncImagePathFromUi();
        VERIFY_UI(BackupFmt()==1 && m_flow.canNext());
        auto* fmt=static_cast<CComboUI*>(ctrl(L"FormatBox"));
        VERIFY_UI(fmt->SelectItem(0,false,true));
        VERIFY_UI(m_backupPath==L"D:\\Backup\\System.esd");
        show(L"save");
        press(L"NextBtn");press(L"AdvancedBtn");
        m_backupPassword=L"sample";
        m_backupPath=wizard::outputPath(m_backupPath,true,BackupFmt());
        UpdateMainAction();
        VERIFY_UI(wizard::hasExt(WizardView().path,L".zje"));
        press(L"EncryptBtn");
        VERIFY_UI(m_backupPassword.empty() && wizard::hasExt(m_backupPath,L".esd") && m_flow.file);
        press(L"EspChk"); show(L"settings"); press(L"DoneBtn");
        VERIFY_UI(IsEspChecked());
        press(L"Acknowledge");
        VERIFY_UI(m_flow.canRun());
        show(L"backup");
        m_busy=true; UpdateMainAction();
        VERIFY_UI(!m_flow.canRun() && !ctrl(L"MainAction")->IsVisible() && !ctrl(L"HomeBtn")->IsEnabled());
        SetStatus(Tr(L"正在备份...")); ShowProgress(true); SetProgress(40); show(L"running");
        m_busy=false; UpdateMainAction();
        VERIFY_UI(!m_flow.canRun());
        SetStatus(Tr(L"备份已完成")); ShowResult();
        VERIFY_UI(m_flow.page==wizard::Page::Result && !ctrl(L"MainAction")->IsVisible());
        show(L"result");
        press(L"FinishBtn"); press(L"MoreBtn");
        show(L"tools");
        for (int i=1;i<=5;++i) {
            press((L"Row"+std::to_wstring(i)).c_str());
            VERIFY_UI(m_flow.page==wizard::Page::Group && m_flow.group==i);
            show((L"tools"+std::to_wstring(i)).c_str());
            press(L"BackBtn");
        }
        press(L"Row1"); press(L"Row2");
        VERIFY_UI(m_flow.task==wizard::Task::Verify && !ctrl(L"NextBtn")->IsVisible());
        ctrl(L"ImagePath")->SetText(wim.c_str()); SyncImagePathFromUi(); waitImage();
        VERIFY_UI(!ctrl(L"VerifyBtn")->IsVisible() && !ctrl(L"NextBtn")->IsVisible() && !m_flow.canNext());
        VERIFY_UI(ctrl(L"CheckOnlyBtn")->IsVisible() && ctrl(L"CheckOnlyBtn")->IsEnabled());
        VERIFY_UI(!ctrl(L"MainAction")->IsVisible() && !m_flow.canRun());
        show(L"verify");
        press(L"HomeBtn"); press(L"MoreBtn"); press(L"Row2"); press(L"Row2");
        VERIFY_UI(WizardView().bootOnly && m_flow.page==wizard::Page::File);
        ctrl(L"ImagePath")->SetText(wim.c_str()); SyncImagePathFromUi(); waitImage();
        press(L"NextBtn"); press(L"NextBtn");
        VERIFY_UI(WizardView().bootOnly && !ctrl(L"AdvancedBtn")->IsVisible());
        press(L"Acknowledge"); VERIFY_UI(m_flow.canRun());
        show(L"boot");
        m_bootUi.installed=true; UpdateMainAction();
        VERIFY_UI(!m_flow.canRun() && !ctrl(L"MainAction")->IsEnabled());
        m_bootUi.installed=false;
        press(L"HomeBtn"); press(L"HelpBtn");show(L"help");
        press(L"HomeBtn");press(L"RestoreTask");
        show(L"restore");
        VERIFY_UI(!m_flow.canNext() && !m_flow.canRun() && !m_backupMode);
        // Exercise WM_DPICHANGED with the same mock partition snapshot. Its
        // drive letters are deliberately empty to avoid any real path probing.
        ctrl(L"ImagePath")->SetText(wim.c_str()); SyncImagePathFromUi(); waitImage();
        VERIFY_UI(static_cast<CComboUI*>(ctrl(L"ImageIndexBox"))->SelectItem(1,false,true));
        press(L"NextBtn");
        VERIFY_UI(static_cast<CComboUI*>(ctrl(L"PartitionBox"))->SelectItem(1,false,true));
        press(L"NextBtn"); press(L"AdvancedBtn"); press(L"VerifyCheck"); press(L"DoneBtn");
        press(L"Acknowledge"); VERIFY_UI(m_flow.canRun());
        RECT rect={-24000,-24000,-23000,-23000};
        const UINT dpi=main_skin::W()<1000?144:96;
        ::SendMessageW(m_hWnd,WM_DPICHANGED,MAKEWPARAM(dpi,dpi),LPARAM(&rect));
        VERIFY_UI(m_flow.page==wizard::Page::Partition && !m_flow.checked && !m_flow.canRun());
        VERIFY_UI(m_selPart==1 && m_parts[1].label==L"Data" && m_parts[1].letter.empty());
        VERIFY_UI(m_restoreVerifyImage && wizard::checked(m_PaintManager,L"VerifyCheck"));
        waitImage();
        VERIFY_UI(m_selImageIndex==m_imgIdx[1] && m_flow.canNext());
        press(L"NextBtn");
        VERIFY_UI(!ctrl(L"MainAction")->IsEnabled() && !m_flow.canRun());
        press(L"HomeBtn");
        VERIFY_UI(!m_startWorker.joinable() && !m_bootStatusWorker.joinable() && !m_worker.joinable());
    }
    void dialogs() {
        for (int n:{2,3,4}) {
            CConfirmDlg dlg;
            dlg.m_title=Tr(L"确认恢复");
            dlg.m_leftText=Tr(L"取消");
            dlg.m_msg=Tr(L"目标分区的文件可能全部丢失。请先备份重要文件。");
            dlg.m_msg+=L"\nC:  Windows  ·  256 GB\nD:\\Backups\\Windows 11.wim";
            dlg.m_fullMsg=dlg.m_msg;
            dlg.m_defaultIdx=0; dlg.m_escIdx=0;
            dlg.m_rightText=Tr(L"开始还原");
            if (n>=3) {
                dlg.m_midText=Tr(L"先解压再重启"); dlg.m_rightText=Tr(L"重启后清空还原");
                dlg.m_opt.showPreserveOld=true; dlg.m_opt.showFormatBlock=true;
                dlg.m_opt.showRename=true; dlg.m_opt.rename=true;
                dlg.m_optRows=3;
            }
            if (n==4) dlg.m_moreText=Tr(L"查看完整信息");
            dlg.m_scale=DialogScale(m_hWnd);
            HWND h=dlg.Create(m_hWnd,L"Confirm",WS_POPUP,WS_EX_TOOLWINDOW,0,0,540,202);
            VERIFY_UI(h);
            dump(dlg.m_PaintManager,h,(L"confirm"+std::to_wstring(n)).c_str());
            RECT client{};
            GetClientRect(h,&client);
            RECT x=dlg.m_PaintManager.FindControl(L"DlgClose")->GetPos();
            VERIFY_UI(x.left>client.right-60*dlg.m_scale && x.right<=client.right);
            RECT button=dlg.m_PaintManager.FindControl(L"BtnReboot")->GetPos();
            VERIFY_UI(button.bottom<client.bottom && button.right<client.right);
            ::DestroyWindow(h);
        }
        CConfirmDlg longDialog;
        longDialog.m_title=Tr(L"确认恢复");
        longDialog.m_leftText=Tr(L"取消");
        longDialog.m_rightText=Tr(L"开始还原");
        longDialog.m_defaultIdx=longDialog.m_escIdx=0;
        for (int i=0;i<28;++i) longDialog.m_msg+=L"Line "+std::to_wstring(i)+L"\n";
        longDialog.m_msg+=L"END WARNING";
        longDialog.m_fullMsg=longDialog.m_msg;
        longDialog.m_scroll=true;
        longDialog.m_scale=DialogScale(m_hWnd);
        HWND textWindow=longDialog.Create(m_hWnd,L"Warning",WS_POPUP,WS_EX_TOOLWINDOW,0,0,540,202);
        VERIFY_UI(textWindow);
        HWND edit=FindWindowExW(textWindow,nullptr,L"EDIT",nullptr);
        VERIFY_UI(edit && (GetWindowLongPtr(edit,GWL_STYLE)&ES_READONLY));
        wchar_t content[1024]{};
        GetWindowTextW(edit,content,1024);
        VERIFY_UI(wcsstr(content,L"END WARNING") && ::SendMessageW(edit,EM_GETLINECOUNT,0,0)>=29);
        ::DestroyWindow(textWindow);

        CPasswordDlg pass;
        pass.m_title=Tr(L"加密备份");
        pass.m_hint=Tr(L"请设置密码并妥善保存。忘记密码后将无法恢复备份。");
        pass.m_scale=DialogScale(m_hWnd);
        HWND h=pass.Create(m_hWnd,L"Password",WS_POPUP,WS_EX_TOOLWINDOW,0,0,540,248);
        VERIFY_UI(h);
        auto* e=static_cast<CSkinEditUI*>(pass.m_PaintManager.FindControl(L"PwdEdit"));
        VERIFY_UI(e && e->IsPasswordMode());
        e->SetText(L"example");
        dump(pass.m_PaintManager,h,L"password");
        ::DestroyWindow(h);
        CInstanceDlg inst;
        inst.m_prevBusy=true;
        inst.m_scale=DialogScale(m_hWnd);
        h=inst.Create(m_hWnd,L"Instance",WS_POPUP,WS_EX_TOOLWINDOW,0,0,540,202);
        VERIFY_UI(h && !inst.m_PaintManager.FindControl(L"BtnCur")->IsEnabled());
        dump(inst.m_PaintManager,h,L"instance");
        ::DestroyWindow(h);
    }
};

int wmain(int argc,wchar_t** argv) {
    if (argc!=3) return 2;
    const std::wstring testHome=argv[1];
    const std::wstring wim=testHome+L"\\two.wim";
    const std::wstring source=testHome+L"\\input";
    VERIFY_UI(::CreateDirectoryW(source.c_str(),nullptr));
    FILE* data=_wfopen((source+L"\\sample.txt").c_str(),L"wb");
    VERIFY_UI(data);
    fputs("sample file",data); fclose(data);
    ::CoInitialize(nullptr);
    CPaintManagerUI::SetInstance(GetModuleHandleW(nullptr));
    InitI18n(_wgetenv(L"SEED_UI_LANG")? "en":"zh-CN");
    WimEngine engine;
    VERIFY_UI(engine.ok());
    VERIFY_UI(engine.Capture(source,wim,"fast",L"Windows 11 Home",false,L"",{})==0);
    VERIFY_UI(engine.Append(source,wim,"fast",L"Windows 11 Pro",false,L"",{})==0);
    main_skin::SetScale(main_skin::ScaleForDpi(_wtoi(argv[2])));
    WizardGuiTest host;
    HWND h=host.Create(nullptr,L"Test",WS_POPUP,WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,-24000,-24000,main_skin::W(),main_skin::H());
    VERIFY_UI(h);
    host.run(wim);
    host.dialogs();
    TestNativeLayouts(h);
    ::DestroyWindow(h);
    ::CoUninitialize();
    printf("PASS: production wizard controls, two real WIM editions, review guard, stale results, settings and dialogs\n");
    return 0;
}
