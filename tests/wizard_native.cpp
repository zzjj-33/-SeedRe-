// Exercise native window creation on mock input, without displaying a window or
// entering the real modal loops. These two units replace the production objects
// only when linking the isolated test executable.
#include "gui/initdisk_dlg.cpp"
#include "gui/iso_progress_dlg.cpp"

#define CHECK_LAYOUT(x) do { if (!(x)) { fprintf(stderr,"native line %d: %s\n",__LINE__,#x); ::ExitProcess(110); } } while (0)
namespace {
HWND hiddenPane(HWND owner, WNDPROC callback, const wchar_t* cls, double scale,
                int width,int height,void* param) {
    HINSTANCE instance=GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc=callback;
    wc.hInstance=instance;
    wc.lpszClassName=cls;
    wc.hbrBackground=(HBRUSH)GetStockObject(WHITE_BRUSH);
    CHECK_LAYOUT(RegisterClassW(&wc));
    HWND window=CreateWindowExW(WS_EX_TOOLWINDOW,cls,L"Test",WS_POPUP,0,0,
        native_style::px(scale,width),native_style::px(scale,height),owner,nullptr,instance,param);
    CHECK_LAYOUT(window && !IsWindowVisible(window));
    return window;
}

void renderNative(HWND h,const wchar_t* file) {
    RECT rc{};
    GetClientRect(h,&rc);
    for (HWND ch=GetWindow(h,GW_CHILD);ch;ch=GetWindow(ch,GW_HWNDNEXT)) {
        RECT r{};
        GetWindowRect(ch,&r);
        MapWindowPoints(nullptr,h,(POINT*)&r,2);
        CHECK_LAYOUT(r.left>=0 && r.top>=0 && r.bottom<=rc.bottom && r.right<=rc.right);
    }
    BITMAPINFO info{};
    auto& b = info.bmiHeader;
    b.biSize=sizeof(b); b.biWidth=rc.right; b.biHeight=-rc.bottom; b.biPlanes=1; b.biBitCount=32;
    b.biSizeImage=rc.right*rc.bottom*4;
    HDC dc=CreateCompatibleDC(nullptr);
    void* data=nullptr;
    HBITMAP bmp=CreateDIBSection(dc,&info,DIB_RGB_COLORS,&data,nullptr,0);
    auto old=SelectObject(dc,bmp);
    FillRect(dc,&rc,(HBRUSH)GetStockObject(WHITE_BRUSH));
    SendMessageW(h,WM_PRINT,(WPARAM)dc,PRF_CHILDREN|PRF_CLIENT|PRF_ERASEBKGND);
    GdiFlush();
    BITMAPFILEHEADER fh{};
    fh.bfType=0x4D42; fh.bfOffBits=sizeof(fh)+sizeof(b); fh.bfSize=fh.bfOffBits+b.biSizeImage;
    FILE* fp=_wfopen(file,L"wb");
    CHECK_LAYOUT(fp && data);
    fwrite(&fh,1,sizeof(fh),fp); fwrite(&b,1,sizeof(b),fp); fwrite(data,1,b.biSizeImage,fp);
    fclose(fp);
    SelectObject(dc,old); DeleteObject(bmp); DeleteDC(dc);
}
}
void TestNativeLayouts(HWND owner) {
    double scale=DialogScale(owner);
    Ctx disk{};
    disk.scale=scale;
    disk.req.disk.index=7;
    disk.req.disk.model=L"Sample SSD";
    disk.req.disk.serial=L"DEMO-00007";
    disk.req.disk.sizeBytes=512ULL<<30;
    disk.req.uefiSession=false;
    disk.req.preferred=seedrecover::DiskScheme::Gpt;
    HWND h=hiddenPane(owner,Proc,kClass,scale,600,493,&disk);
    if (HFONT f=ScaleNativeDialog(h,scale,disk.font)) {
        if (disk.font) DeleteObject(disk.font);
        disk.font=f;
    }
    SendMessageW(disk.heading,WM_SETFONT,(WPARAM)ui_skin::GetFontHandle(native_style::px(scale,20),true),TRUE);
    CHECK_LAYOUT(EditValue(&disk)>0 && SelectedScheme(&disk)==seedrecover::DiskScheme::Gpt);
    renderNative(h,L"initialize.bmp");
    SendMessageW(h,WM_COMMAND,IDCANCEL,0);
    CHECK_LAYOUT(disk.done && !disk.res.ok);
    std::vector<seedrecover::EmptyDiskInfo> entries{disk.req.disk,disk.req.disk};
    entries.back().index=8;
    PickCtx picker{};
    picker.scale=scale;
    picker.disks=&entries;
    h=hiddenPane(owner,PickProc,kPickClass,scale,600,272,&picker);
    CHECK_LAYOUT(SendMessageW(picker.list,LB_GETCOUNT,0,0)==2);
    renderNative(h,L"pick.bmp");
    SendMessageW(h,WM_CLOSE,0,0);
    CHECK_LAYOUT(picker.done && picker.picked==-1);

    std::atomic<bool> cancel{false};
    auto iso=new seedrecover::IsoDialogState;
    iso->scale=scale; iso->cancel=&cancel;
    h=hiddenPane(owner,seedrecover::IsoProgressProc,seedrecover::kIsoProgressClass,scale,480,200,iso);
    auto* state=new seedrecover::IsoProgressInfo{50,2ULL<<30,4ULL<<30};
    SendMessageW(h,seedrecover::WM_ISO_PROGRESS,0,(LPARAM)state);
    CHECK_LAYOUT(SendMessageW(iso->bar,PBM_GETPOS,0,0)==50);
    renderNative(h,L"iso.bmp");
    SendMessageW(h,WM_CLOSE,0,0);
    CHECK_LAYOUT(cancel && IsWindow(h) && !IsWindowEnabled(iso->cancelBtn));
    DestroyWindow(h);
}
