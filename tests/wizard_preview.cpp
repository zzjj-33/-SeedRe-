// Standalone interaction demo. No recovery, disk, BCD, shell launching or update code is linked.
#include <windows.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include "common/i18n.h"
#include "gui/wizard_view.h"
using seedrecover::Tr;
using namespace wizard;

namespace seedrecover {
std::wstring AppDir() {
    wchar_t name[MAX_PATH]={};
    GetModuleFileNameW(nullptr,name,MAX_PATH);
    std::wstring path(name);
    return path.substr(0,path.find_last_of(L"\\/"));
}
}
namespace {
std::string resource(int id) {
    HRSRC r = FindResourceW(nullptr,MAKEINTRESOURCEW(id),RT_RCDATA);
    if (!r) return {};
    return std::string(static_cast<const char*>(LockResource(LoadResource(nullptr,r))),SizeofResource(nullptr,r));
}
#ifdef WIZARD_CAPTURE
bool automated=false;
#else
constexpr bool automated=false;
#endif
class Demo : public WindowImplBase {
    State f;
    View v;
    bool rendering=false;
    std::wstring raw, note;
    int percent=0;
    CControlUI* get(const wchar_t* id) { return m_PaintManager.FindControl(id); }
    void message(const std::wstring& txt) {
        if (!automated) MessageBoxW(m_hWnd,txt.c_str(),Tr(L"安全演示"),MB_OK|MB_ICONINFORMATION);
    }
    void sample() {
        if (f.task==Task::Backup) {
            raw=(selection(m_PaintManager,L"PartitionBox")==1?L"E:\\Backups\\Windows11.esd":L"D:\\Backups\\Windows11.esd");
            select(m_PaintManager,L"FormatBox",0);
            raw=outputPath(raw,v.encrypted,0);
        } else {
            raw=f.task==Task::Install ? L"D:\\Windows 11\\sources\\install.wim" : L"D:\\Backups\\Windows11.wim";
            auto* combo=static_cast<CComboUI*>(get(L"ImageIndexBox"));
            combo->RemoveAll();
            for (int i : {0,1}) {
                auto* e=new CTextItemUI;
                e->SetFixedHeight(main_skin::Y(38));
                e->SetText(f.task==Task::Install ?
                    i?Tr(L"2 · Windows 11 家庭版"):Tr(L"1 · Windows 11 专业版"):
                    i?Tr(L"2 · Windows 11 专业版 · 更新后"):Tr(L"1 · Windows 11 专业版 · 初始备份"));
                combo->Add(e);
            }
            select(m_PaintManager,L"ImageIndexBox",0);
        }
        get(L"ImagePath")->SetText(raw.c_str());
    }
    void open(Task t) {
        f.open(t);
        raw.clear();
        v.encrypted=false;
        v.usb=false;
        parts();
        note=Tr(L"Windows 11 专业版 · 初始备份");
        get(L"NoteInput")->SetText(note.c_str());
        get(L"ImagePath")->SetText(L"");
        for (auto id : {L"BootCheck",L"Silent",L"Universal",L"EspChk",L"VerifyCheck"}) check(m_PaintManager,id,false);
        for (auto id : {L"MethodBox",L"FormatBox",L"CpuCapBox"}) select(m_PaintManager,id,0);
        redraw();
    }
    void parts() {
        auto* c=static_cast<CPartitionComboUI*>(get(L"PartitionBox"));
        c->RemoveAll();
        for(int i=0;i<(v.usb?3:2);++i) {
            auto* e=new CPartItemUI;
            e->SetFixedHeight(main_skin::Y(75));
            e->SetPart(i==0?L"C":i==1?L"D":L"E",L"GPT",L"NTFS",i==0,i==2?Tr(L"USB  ·  Flash drive"):L"NVMe SSD 1 TB",
                       i==0?L"Windows":i==1?L"Data":L"USB",i==0?Tr(L"磁盘 0 · 分区 1"):i==1?Tr(L"磁盘 0 · 分区 2"):Tr(L"磁盘 1 · 分区 1"),
                       i==0?Tr(L"总容量 256 GB"):i==1?Tr(L"总容量 675 GB"):Tr(L"总容量 64 GB"),
                       i==0?Tr(L"可用 148 GB"):i==1?Tr(L"可用 220 GB"):Tr(L"可用 29 GB"),i==0?42:i==1?67:55);
            c->Add(e);
        }
        select(m_PaintManager,L"PartitionBox",0);
    }
    void redraw() {
        if(rendering) return;
        rendering=true;
        bool bak=f.task==Task::Backup;
        int i=selection(m_PaintManager,L"PartitionBox");
        f.partition=i>=0;
        v.part=i==0?Tr(L"C:  Windows   ·   磁盘 0 / 分区 1   ·   256 GB"):
               i==1?Tr(L"D:  Data   ·   磁盘 0 / 分区 2   ·   675 GB"):Tr(L"E:  USB   ·   磁盘 1 / 分区 1   ·   64 GB");
        v.partDetail=i==2?Tr(L"USB  ·  Flash drive  ·  GPT  ·  NTFS"):Tr(L"NVMe SSD 1 TB   ·   GPT   ·   NTFS");
        v.usbSelected=(i==2);
        v.silent=checked(m_PaintManager,L"Silent");
        v.esp=checked(m_PaintManager,L"EspChk");
        v.universal=checked(m_PaintManager,L"Universal");
        v.verify=checked(m_PaintManager,L"VerifyCheck");
        v.bootOnly=f.inTask() && (f.task==Task::Boot || (checked(m_PaintManager,L"BootCheck") && !bak));
        v.completed=f.page==Page::Result;
        v.format=selection(m_PaintManager,L"FormatBox");
        v.method=selection(m_PaintManager,L"MethodBox");
        const int cap=selection(m_PaintManager,L"CpuCapBox");
        v.cap=cap>0?100-cap*25:0;
        v.path=bak?outputPath(raw,v.encrypted,v.format):raw;
        v.note=get(L"NoteInput")->GetText().GetData();
        v.saveProblem=bak?checkSavePath(raw,i==0?L"C:/":i==1?L"D:/":L"E:/",v.encrypted):SaveProblem::None;
        f.file=!raw.empty() && v.saveProblem==SaveProblem::None;
        if (!bak && f.file) {
            auto* c=static_cast<CComboUI*>(get(L"ImageIndexBox"));
            if (c->GetCurSel()>=0) v.image=c->GetItemAt(c->GetCurSel())->GetText().GetData();
        }
        wizard::render(m_PaintManager,f,v);
        auto status=hint(f,v);
        if (v.demo && f.page==Page::File && v.saveProblem==SaveProblem::SameVolume)
            status=Tr(L"不能把备份放在来源分区，请换一个分区。");
        if (v.demo && f.page==Page::File && raw.empty())
            status=Tr(L"演示模式下，点击右侧蓝色按钮填入示例文件。");
        if (v.demo && f.page==Page::Review && !f.busy)
            status=Tr(L"勾选确认后可体验模拟进度。不会修改电脑。");
        get(L"StatusText")->SetText(status.c_str());
        m_PaintManager.Invalidate();
        rendering=false;
    }
    void click(const CDuiString& id) {
        if (id==L"CloseBtn") { Close(); return; }
        if (id==L"MinBtn") { SendMessage(WM_SYSCOMMAND,SC_MINIMIZE,0); return; }
        if (f.busy) return;
        if (id==L"InstallTask") { open(Task::Install); return; }
        else if (id==L"RestoreTask") { open(Task::Restore); return; }
        else if (id==L"BackupTask") { open(Task::Backup); return; }
        else if (id==L"HomeBtn" || id==L"FinishBtn") f.visit(Page::Home);
        else if (id==L"MoreBtn") f.visit(Page::Tools);
        else if (id==L"HelpBtn") f.visit(Page::Help);
        else if (id==L"NextBtn") f.next();
        else if (id==L"AdvancedBtn") f.advanced();
        else if (id==L"DoneBtn" || id==L"BackBtn") {
            if (id==L"DoneBtn" && (v.append() || v.reboot()) && (v.encrypted || v.esp)) {
                message(Tr(L"这种备份方式不支持密码保护和 ESP，请先关闭这两项。"));
                return;
            }
            f.back();
        } else if (id==L"DetailsBtn") message(v.details(f.task));
        else if (id==L"BrowseBtn" || id==L"SearchBtn" || id==L"IsoBtn") sample();
        else if (id==L"EncryptBtn") {
            v.encrypted=!v.encrypted;
            raw=outputPath(raw,v.encrypted,v.format);
            get(L"ImagePath")->SetText(raw.c_str());
        }
        else if (id==L"RefreshBtn") parts();
        else if (id==L"MainAction" && f.canRun()) {
            f.checked=false; f.busy=true;
            v.status=Tr(L"正在演示进度，不会更改任何文件");
            percent=0;
            get(L"Progress")->SetVisible(true); get(L"PercentText")->SetVisible(true);
            static_cast<CRoundProgressUI*>(get(L"Progress"))->SetValue(0);
            get(L"PercentText")->SetText(L"0%");
            if (!automated) ::SetTimer(m_hWnd,1,55,nullptr);
        } else if (wcsncmp(id.GetData(),L"Row",3)==0) {
            int i=_wtoi(id.GetData()+3)-1;
            Item item=row(f,v,i);
            if (f.page==Page::Tools && item.action>=101 && item.action<=105) {
                f.group=item.action-100;
                f.visit(Page::Group);
            } else if (item.action==1040 || item.action==1030 || item.action==18) {
                open(item.action==1040 ? Task::Verify : item.action==1030 ? Task::Boot : Task::Install);
                if (item.action==18) sample();
            } else message(std::wstring(item.title)+L"\n\n"+item.note+L"\n\n"+hint(f,v));
        } else if (id==L"VerifyBtn" || id==L"CheckOnlyBtn")
            message(Tr(L"这是演示文件。正式版会检查镜像的完整性，并显示结果。"));
        else if (id==L"SiteLink") message(hint(f,v));
        redraw();
    }
public:
    CDuiString GetSkinFolder() override { return _T("skin\\"); }
    CDuiString GetSkinFile() override {
        auto xml=seedrecover::U2W(resource(101));
        auto s=main_skin::Scale();
        if (!seedrecover::IsSourceLang()) {
            for (size_t pos=0;(pos=xml.find(L'"',pos))!=std::wstring::npos;) {
                auto end=xml.find(L'"',++pos);
                if (end==std::wstring::npos) break;
                std::wstring word=Tr(xml.substr(pos,end-pos).c_str());
                xml.replace(pos,end-pos,word);
                pos += word.size()+1;
            }
        }
        return CDuiString(main_skin::ScaleSkinXml(xml,s.x,s.y,s.font).c_str());
    }
    LPCTSTR GetWindowClassName() const override { return L"SeedReWizardPreview"; }
    CControlUI* CreateControl(LPCTSTR cls) override { return CreateSkinControl(cls); }
    void InitWindow() override {
        v.demo=true; v.bootKnown=true; v.portable=true;
        wizard::init(m_PaintManager);
        parts();
        static_cast<CEditUI*>(get(L"ImagePath"))->SetReadOnly(true);
        redraw();
    }
    LRESULT HandleMessage(UINT msg,WPARAM w,LPARAM l) override {
        if (msg==WM_DESTROY) ::PostQuitMessage(0);
        if (msg==WM_KEYDOWN && w==VK_RETURN && m_PaintManager.GetFocus()==get(L"MainAction")) return 0;
        if (msg==WM_NCHITTEST) {
            POINT pt={short(LOWORD(l)),short(HIWORD(l))};
            ::ScreenToClient(m_hWnd,&pt);
            return pt.y<main_skin::CaptionHeight() && pt.x<main_skin::W()-main_skin::X(110)?HTCAPTION:HTCLIENT;
        }
        if (msg==WM_TIMER && w==1) {
            percent+=2;
            static_cast<CRoundProgressUI*>(get(L"Progress"))->SetValue(percent);
            get(L"PercentText")->SetText((std::to_wstring(percent)+L"%").c_str());
            if (percent>=100) {
                ::KillTimer(m_hWnd,1);
                f.busy=false;
                v.status=Tr(L"演示结束。没有执行备份、重装或重启。");
                f.visit(Page::Result);
                redraw();
            }
            return 0;
        }
        return WindowImplBase::HandleMessage(msg,w,l);
    }
    void Notify(TNotifyUI& msg) override {
        if (!msg.pSender || rendering || !msg.pSender->IsVisible() || !msg.pSender->IsEnabled()) return;
        auto id=msg.pSender->GetName();
        if (msg.sType==DUI_MSGTYPE_CLICK) click(id);
        else if (msg.sType==DUI_MSGTYPE_SELECTCHANGED) {
            if (id==L"Acknowledge") f.checked=checked(m_PaintManager,L"Acknowledge");
            if (id==L"UsbCheck") {v.usb=checked(m_PaintManager,L"UsbCheck"); parts();}
            if (id==L"BootCheck" && checked(m_PaintManager,L"BootCheck"))
                for(auto other:{L"Silent",L"Universal",L"VerifyCheck"}) check(m_PaintManager,other,false);
            if (id==L"BootCheck" || id==L"UsbCheck" || id==L"Acknowledge" ||
                id==L"Silent" || id==L"EspChk" || id==L"Universal" || id==L"VerifyCheck") redraw();
        } else if (msg.sType==DUI_MSGTYPE_ITEMSELECT) {
            if (id==L"MethodBox" && selection(m_PaintManager,L"MethodBox")==2)
                check(m_PaintManager,L"Silent",false);
            if (id==L"FormatBox" && raw.size()>=4) {
                raw=raw.substr(0,raw.size()-4)+(v.encrypted?L".zje":selection(m_PaintManager,L"FormatBox")==0?L".esd":L".wim");
                get(L"ImagePath")->SetText(raw.c_str());
            }
            redraw();
        }
    }
#ifdef WIZARD_CAPTURE
    void dump(const wchar_t* file) {
        int w=main_skin::W(),h=main_skin::H();
        RECT r{0,0,w,h};
        HDC dc=CreateCompatibleDC(nullptr);
        BITMAPINFO info={};
        auto& b=info.bmiHeader;
        b.biSize=sizeof(b); b.biWidth=w; b.biHeight=-h; b.biPlanes=1; b.biBitCount=32;
        b.biSizeImage=4*w*h;
        void* bits=nullptr;
        HBITMAP bmp=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&bits,nullptr,0);
        auto old=::SelectObject(dc,bmp);
        auto* root=m_PaintManager.GetRoot();
        root->SetPos(r,false);
        root->Paint(dc,r,nullptr);
        GdiFlush();
        BITMAPFILEHEADER hdr={};
        hdr.bfType=0x4D42;
        hdr.bfOffBits=sizeof(hdr)+sizeof(b);
        hdr.bfSize=hdr.bfOffBits+b.biSizeImage;
        FILE* out=_wfopen((std::wstring(file)+L".bmp").c_str(),L"wb");
        if (!out) ExitProcess(85);
        fwrite(&hdr,1,sizeof(hdr),out); fwrite(&b,1,sizeof(b),out);
        fwrite(bits,1,b.biSizeImage,out);
        fclose(out);
        ::SelectObject(dc,old); DeleteObject(bmp); DeleteDC(dc);
    }
    int tests() {
        auto press=[&](const wchar_t* name){
            auto* c=get(name);
            if (!c || !c->IsVisible() || !c->IsEnabled() || !c->Activate()) ExitProcess(86);
        };
        redraw();
        dump(L"demo");
        v.demo=false;
        redraw();
        dump(L"home");
        press(L"InstallTask"); dump(L"install");
        if (get(L"NextBtn")->IsEnabled()) return 10;
        press(L"BrowseBtn"); dump(L"file");
        press(L"NextBtn"); dump(L"partition");
        press(L"NextBtn"); dump(L"review");
        if (get(L"MainAction")->IsEnabled()) return 11;
        press(L"Acknowledge");
        if (!get(L"MainAction")->IsEnabled()) return 12;
        press(L"AdvancedBtn");dump(L"advanced");
        press(L"Silent");press(L"DoneBtn");dump(L"silent");
        if (get(L"MainAction")->IsEnabled()) return 13;
        press(L"BackBtn");press(L"HomeBtn");press(L"BackupTask");dump(L"source");
        press(L"NextBtn");press(L"BrowseBtn");dump(L"save");press(L"NextBtn");
        if (v.silent) return 14;
        press(L"AdvancedBtn");press(L"EncryptBtn");dump(L"settings");
        press(L"DoneBtn");press(L"Acknowledge");dump(L"backup");
        if (!f.canRun()) return 15;
        press(L"MainAction");
        ::SendMessage(m_hWnd,WM_TIMER,1,0);
        dump(L"running");
        for (int i=1;i<50;++i) ::SendMessage(m_hWnd,WM_TIMER,1,0);
        if (f.page!=Page::Result || get(L"MainAction")->IsVisible()) return 16;
        press(L"FinishBtn");
        if (f.page!=Page::Home) return 17;
        press(L"RestoreTask");press(L"BrowseBtn");dump(L"restore");
        press(L"HomeBtn");press(L"MoreBtn");dump(L"tools");
        for (int i=1;i<=5;++i) {
            press((L"Row"+std::to_wstring(i)).c_str());
            dump((L"group"+std::to_wstring(i)).c_str());
            press(L"BackBtn");
        }
        press(L"HelpBtn");dump(L"help");
        return 0;
    }
#endif
};
}
int WINAPI wWinMain(HINSTANCE inst,HINSTANCE,LPWSTR args,int) {
#ifdef WIZARD_CAPTURE
    automated=wcsstr(args,L"--capture")!=nullptr;
#endif
    seedrecover::InitI18n(wcsstr(args,L"--en")?"en":"zh-CN");
    if (!seedrecover::IsSourceLang()) seedrecover::LoadLangText(resource(102));
    CPaintManagerUI::SetInstance(inst);
    ::CoInitialize(nullptr);
    int dpi=automated? (wcsstr(args,L"--200")?192:wcsstr(args,L"--150")?144:wcsstr(args,L"--125")?120:96) : DpiForWindow(nullptr);
    auto s=main_skin::ScaleForDpi(dpi);
    if (!automated || wcsstr(args,L"--small")) {
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
        if (automated) work=RECT{0,0,800,560};
        double limit=(std::min)({1.0,(work.right-work.left-26)/(1500*s.x),(work.bottom-work.top-36)/(903*s.y)});
        s.x*=limit; s.y*=limit; s.font*=limit;
    }
    main_skin::SetScale(s);
    Demo wnd;
    HWND h=wnd.Create(nullptr,Tr(L"芥子还原 · 安全演示"),WS_POPUP|WS_CLIPSIBLINGS|WS_CLIPCHILDREN,
                      WS_EX_APPWINDOW,0,0,main_skin::W(),main_skin::H());
    if (!h) return 2;
    if (auto icon=LoadIconW(inst,MAKEINTRESOURCEW(1))) {
        ::SendMessageW(h,WM_SETICON,ICON_BIG,(LPARAM)icon);
        ::SendMessageW(h,WM_SETICON,ICON_SMALL,(LPARAM)icon);
    }
#ifdef WIZARD_CAPTURE
    if (automated) { int rc=wnd.tests(); ::DestroyWindow(h); return rc; }
#endif
    wnd.CenterWindow();
    wnd.ShowWindow(true);
    CPaintManagerUI::MessageLoop();
    ::CoUninitialize();
    return 0;
}
