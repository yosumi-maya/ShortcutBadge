#include "paint.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <array>
#include <string_view>
#include <thread>

namespace badge {
namespace {
constexpr PCWSTR AppTitle = L"快捷方式角标";
constexpr PCWSTR WindowClass = L"ShortcutBadgeNativeWindow";
constexpr int ClientWidth = 680;
constexpr int ClientHeight = 610;
constexpr COLORREF Background = RGB(244, 247, 251);
constexpr COLORREF Ink = RGB(23, 39, 61);
constexpr COLORREF Muted = RGB(74, 92, 114);
constexpr UINT_PTR WorkerTimer = 1;
constexpr UINT RestartDone = WM_APP + 1;
enum ControlId { Choose = 10, Scale, Restart, Apply, Restore };

struct LocalDeleter {
    void operator()(void* value) const noexcept { LocalFree(value); }
};

class Window {
public:
    explicit Window(HINSTANCE instance) : instance_(instance) {}
    ~Window() {
        DiscardStage();
        if (font_) DeleteObject(font_);
        if (heading_) DeleteObject(heading_);
        if (background_) DeleteObject(background_);
    }

    int Run() {
        WNDCLASSEXW descriptor{sizeof(descriptor)};
        descriptor.lpfnWndProc = Dispatch;
        descriptor.hInstance = instance_;
        descriptor.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        descriptor.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        descriptor.lpszClassName = WindowClass;
        if (!RegisterClassExW(&descriptor)) Fail(L"无法注册程序窗口。", GetLastError());

        dpi_ = GetDpiForSystem();
        constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
        RECT bounds{0, 0, Pixels(ClientWidth), Pixels(ClientHeight)};
        AdjustWindowRectExForDpi(&bounds, style, FALSE, 0, dpi_);
        hwnd_ = CreateWindowExW(0, WindowClass, AppTitle, style, CW_USEDEFAULT, CW_USEDEFAULT,
                                bounds.right - bounds.left, bounds.bottom - bounds.top, nullptr, nullptr,
                                instance_, this);
        if (!hwnd_) Fail(L"无法创建程序窗口。", GetLastError());
        ShowWindow(hwnd_, SW_SHOWNORMAL);
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            if (!IsDialogMessageW(hwnd_, &message)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
        }
        return static_cast<int>(message.wParam);
    }

private:
    static LRESULT CALLBACK Dispatch(HWND hwnd, UINT message, WPARAM w, LPARAM l) {
        auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            self = static_cast<Window*>(reinterpret_cast<const CREATESTRUCTW*>(l)->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (!self) return DefWindowProcW(hwnd, message, w, l);
        try {
            return self->OnMessage(message, w, l);
        } catch (const Error& error) {
            if (message == WM_CREATE) MessageBoxW(hwnd, error.message.c_str(), AppTitle, MB_OK | MB_ICONERROR);
            else self->SetStatus(error.message);
        } catch (const std::exception&) {
            if (message == WM_CREATE) MessageBoxW(hwnd, L"程序初始化失败。", AppTitle, MB_OK | MB_ICONERROR);
            else self->SetStatus(L"无法完成操作。请检查文件是否可访问。");
        }
        return message == WM_CREATE ? -1 : 0;
    }

    LRESULT OnMessage(UINT message, WPARAM w, LPARAM l) {
        switch (message) {
        case WM_CREATE: CreateControls(); return 0;
        case WM_PAINT: Paint(); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_CTLCOLORSTATIC:
            SetBkColor(reinterpret_cast<HDC>(w), Background);
            SetTextColor(reinterpret_cast<HDC>(w), Ink);
            return reinterpret_cast<LRESULT>(background_);
        case WM_DROPFILES: Drop(reinterpret_cast<HDROP>(w)); return 0;
        case WM_HSCROLL:
            if (reinterpret_cast<HWND>(l) == slider_) {
                percent_ = static_cast<int>(SendMessageW(slider_, TBM_GETPOS, 0, 0));
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        case WM_COMMAND:
            if (HIWORD(w) == BN_CLICKED && !busy_) {
                switch (LOWORD(w)) {
                case Choose: Pick(); break;
                case Apply: BeginChange(false); break;
                case Restore: BeginChange(true); break;
                }
            }
            return 0;
        case WM_TIMER:
            if (w == WorkerTimer) CheckWorker();
            return 0;
        case RestartDone:
            FinishChange(result_ + (w ? L" 若桌面尚未更新，请注销并重新登录。"
                                       : L" 资源管理器刷新失败，请注销并重新登录。"));
            return 0;
        case WM_DPICHANGED: {
            dpi_ = HIWORD(w);
            const RECT& rect = *reinterpret_cast<const RECT*>(l);
            SetWindowPos(hwnd_, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                         SWP_NOACTIVATE | SWP_NOZORDER);
            Layout();
            return 0;
        }
        case WM_CLOSE:
            if (!busy_) DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            DragAcceptFiles(hwnd_, FALSE);
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd_, message, w, l);
    }

    int Pixels(int units) const { return MulDiv(units, static_cast<int>(dpi_), 96); }

    HWND Control(PCWSTR type, PCWSTR label, DWORD style, int id) {
        const auto control = CreateWindowExW(0, type, label, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style, 0, 0, 0, 0,
                                             hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
        if (!control) Fail(L"无法创建窗口控件。", GetLastError());
        return control;
    }

    void CreateControls() {
        dpi_ = GetDpiForWindow(hwnd_);
        background_ = CreateSolidBrush(Background);
        choose_ = Control(WC_BUTTONW, L"选择文件…", BS_PUSHBUTTON, Choose);
        slider_ = Control(TRACKBAR_CLASSW, L"角标填充", TBS_NOTICKS | TBS_HORZ, Scale);
        SendMessageW(slider_, TBM_SETRANGE, TRUE, MAKELONG(10, 100));
        SendMessageW(slider_, TBM_SETPOS, TRUE, percent_);
        SendMessageW(slider_, TBM_SETPAGESIZE, 0, 10);
        restart_ = Control(WC_BUTTONW, L"应用或还原后重启资源管理器", BS_AUTOCHECKBOX, Restart);
        SendMessageW(restart_, BM_SETCHECK, BST_CHECKED, 0);
        apply_ = Control(WC_BUTTONW, L"应用角标", BS_DEFPUSHBUTTON, Apply);
        restore_ = Control(WC_BUTTONW, L"一键还原", BS_PUSHBUTTON, Restore);
        DragAcceptFiles(hwnd_, TRUE);
        Layout();
        example_ = ExtractIconImage(SystemFile(L"shell32.dll"), 3, 96);
        UpdateCurrent(true);
        SetControls();
    }

    void Layout() {
        HFONT nextFont = CreateFontW(-Pixels(15), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                      OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        for (const auto control : {choose_, slider_, restart_, apply_, restore_})
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(nextFont), TRUE);
        if (font_) DeleteObject(font_);
        font_ = nextFont;
        if (heading_) DeleteObject(heading_);
        heading_ = CreateFontW(-Pixels(32), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        Place(choose_, 273, 168, 134, 35);
        Place(slider_, 108, 420, 472, 32);
        Place(restart_, 26, 485, 260, 28);
        Place(apply_, 26, 525, 124, 39);
        Place(restore_, 160, 525, 124, 39);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void Place(HWND control, int x, int y, int width, int height) {
        MoveWindow(control, Pixels(x), Pixels(y), Pixels(width), Pixels(height), TRUE);
    }

    RECT Area(int x, int y, int width, int height) const {
        return {Pixels(x), Pixels(y), Pixels(x + width), Pixels(y + height)};
    }

    void Text(HDC dc, std::wstring_view text, RECT bounds, UINT flags, COLORREF color, HFONT font = nullptr) {
        SelectObject(dc, font ? font : font_);
        SetTextColor(dc, color);
        DrawTextW(dc, text.data(), static_cast<int>(text.size()), &bounds, flags | DT_NOPREFIX);
    }

    void Panel(HDC dc, const RECT& rect, COLORREF color) const {
        const HBRUSH fill = CreateSolidBrush(color);
        const HPEN line = CreatePen(PS_SOLID, 1, RGB(211, 224, 238));
        const auto oldPen = SelectObject(dc, line);
        const auto oldBrush = SelectObject(dc, fill);
        RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, Pixels(15), Pixels(15));
        SelectObject(dc, oldBrush);
        SelectObject(dc, oldPen);
        DeleteObject(fill);
        DeleteObject(line);
    }

    void Preview(HDC dc, int x, bool current) {
        const auto title = current ? L"当前桌面预览" : L"替换后桌面预览";
        Panel(dc, Area(x, 253, 308, 155), RGB(255, 255, 255));
        Text(dc, title, Area(x, 267, 308, 25), DT_CENTER | DT_SINGLELINE, Muted);
        if (!current && selected_.pixels.empty()) {
            Text(dc, L"导入后显示效果", Area(x, 322, 308, 25), DT_CENTER | DT_SINGLELINE, Muted);
            return;
        }
        Gdiplus::Graphics graphics(dc);
        const auto left = static_cast<float>(Pixels(x + 115));
        const auto top = static_cast<float>(Pixels(306));
        const auto size = static_cast<float>(Pixels(78));
        const float fullOverlay = size * (32.0f / 48.0f);
        const float overlay = current ? fullOverlay : fullOverlay * percent_ / 100.0f;
        DrawImage(graphics, example_, Gdiplus::RectF(left, top, size, size));
        DrawImage(graphics, current ? current_ : selected_,
                  Gdiplus::RectF(left, top + size - overlay, overlay, overlay));
    }

    void Paint() {
        PAINTSTRUCT paint{};
        const HDC screen = BeginPaint(hwnd_, &paint);
        RECT client{};
        GetClientRect(hwnd_, &client);
        if (client.right == 0 || client.bottom == 0) {
            EndPaint(hwnd_, &paint);
            return;
        }
        const HDC buffer = CreateCompatibleDC(screen);
        const HBITMAP bitmap = CreateCompatibleBitmap(screen, client.right, client.bottom);
        const auto oldBitmap = SelectObject(buffer, bitmap);
        const auto oldFont = SelectObject(buffer, font_);
        FillRect(buffer, &client, background_);
        SetBkMode(buffer, TRANSPARENT);
        Text(buffer, AppTitle, Area(26, 22, 628, 48), DT_SINGLELINE, Ink, heading_);
        Text(buffer, L"替换 Windows 快捷方式左下角的小箭头。设置对整台电脑生效。",
             Area(27, 69, 625, 23), DT_SINGLELINE, Muted);
        Panel(buffer, Area(26, 102, 628, 115), RGB(232, 241, 250));
        Text(buffer, L"拖入图片、快捷方式或 EXE", Area(26, 115, 628, 25), DT_CENTER | DT_SINGLELINE, Ink);
        Text(buffer, L"PNG · JPG · BMP · GIF · TIFF · ICO · WebP* · LNK · URL · EXE",
             Area(26, 140, 628, 24), DT_CENTER | DT_SINGLELINE, Muted);
        Text(buffer, source_, Area(27, 224, 626, 23), DT_SINGLELINE | DT_END_ELLIPSIS, Muted);
        Preview(buffer, 26, true);
        Preview(buffer, 346, false);
        Text(buffer, L"角标填充", Area(26, 424, 85, 26), DT_SINGLELINE, Ink);
        Text(buffer, std::to_wstring(percent_) + L"%", Area(596, 424, 58, 26), DT_RIGHT | DT_SINGLELINE, Ink);
        Text(buffer, L"100% 填满 Windows 的角标区域。桌面预览按中等图标估算。",
             Area(26, 454, 628, 25), DT_SINGLELINE, Muted);
        Text(buffer, L"任务栏会短暂消失", Area(300, 490, 355, 25), DT_SINGLELINE, Muted);
        Text(buffer, status_, Area(26, 575, 628, 30), DT_WORDBREAK, Muted);
        BitBlt(screen, 0, 0, client.right, client.bottom, buffer, 0, 0, SRCCOPY);
        SelectObject(buffer, oldFont);
        SelectObject(buffer, oldBitmap);
        DeleteObject(bitmap);
        DeleteDC(buffer);
        EndPaint(hwnd_, &paint);
    }

    void SetStatus(std::wstring message) {
        status_ = std::move(message);
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void SetControls() {
        EnableWindow(choose_, !busy_);
        EnableWindow(slider_, !busy_);
        EnableWindow(restart_, !busy_);
        EnableWindow(apply_, !busy_ && !selected_.pixels.empty());
        EnableWindow(restore_, !busy_ && hasBackup_);
    }

    void Pick() {
        std::array<wchar_t, 32768> file{};
        OPENFILENAMEW dialog{sizeof(dialog)};
        dialog.hwndOwner = hwnd_;
        dialog.lpstrFilter = L"图片、快捷方式和程序\0*.png;*.jpg;*.jpeg;*.jfif;*.bmp;*.gif;*.ico;*.tiff;*.tif;*.webp;*.lnk;*.url;*.exe\0";
        dialog.lpstrFile = file.data();
        dialog.nMaxFile = static_cast<DWORD>(file.size());
        dialog.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | OFN_NODEREFERENCELINKS | OFN_DONTADDTORECENT;
        if (GetOpenFileNameW(&dialog)) Import(file.data());
        else if (const auto error = CommDlgExtendedError()) Fail(L"无法打开文件选择器。", error);
    }

    void Drop(HDROP drop) {
        const std::unique_ptr<std::remove_pointer_t<HDROP>, decltype(&DragFinish)> owned(drop, DragFinish);
        if (busy_) return;
        if (DragQueryFileW(drop, 0xffffffff, nullptr, 0) != 1) {
            SetStatus(L"请一次拖入一个文件。");
            return;
        }
        const UINT size = DragQueryFileW(drop, 0, nullptr, 0);
        std::wstring path(size + 1, L'\0');
        if (!DragQueryFileW(drop, 0, path.data(), size + 1)) return;
        path.resize(size);
        Import(path);
    }

    void Import(const fs::path& file) {
        source_ = file.filename().wstring();
        selected_ = {};
        SetControls();
        selected_ = ReadImage(file);
        SetControls();
        SetStatus(IsIconSource(file) ? L"已提取主图标。应用时 Windows 会请求管理员权限。"
                                     : L"预览已就绪。应用时 Windows 会请求管理员权限。");
    }

    void UpdateCurrent(bool showStatus) {
        current_ = {};
        try {
            const auto state = ReadSettings();
            hasBackup_ = state.hasBackup;
            current_ = ExtractIconImage(state.file.empty() ? SystemFile(L"shell32.dll") : state.file,
                                        state.file.empty() ? -30 : state.index, 96);
            if (showStatus) SetStatus(hasBackup_ ? L"已有替换记录，可以一键还原。"
                                                  : L"首次替换时会自动备份当前设置。");
        } catch (const Error& error) {
            if (showStatus) SetStatus(error.message);
        }
    }

    void BeginChange(bool restore) {
        if (restore ? !hasBackup_ : selected_.pixels.empty()) return;
        wchar_t application[32768]{};
        const DWORD length = GetModuleFileNameW(nullptr, application, ARRAYSIZE(application));
        if (!length || length >= ARRAYSIZE(application)) Fail(L"无法定位程序。", GetLastError());

        std::wstring arguments = L"--restore";
        if (!restore) {
            staged_ = StageIcon(EncodeIcon(selected_, percent_));
            arguments = L"--apply \"" + staged_.wstring() + L"\"";
        }
        busy_ = true;
        restoring_ = restore;
        SetControls();
        SetStatus(L"等待管理员授权…");
        SHELLEXECUTEINFOW execute{sizeof(execute)};
        execute.fMask = SEE_MASK_NOCLOSEPROCESS;
        execute.hwnd = hwnd_;
        execute.lpVerb = L"runas";
        execute.lpFile = application;
        execute.lpParameters = arguments.c_str();
        execute.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&execute) || !execute.hProcess) {
            const DWORD error = GetLastError();
            FinishChange(error == ERROR_CANCELLED ? L"已取消管理员授权。" :
                         L"无法启动管理员操作。（" + std::to_wstring(error) + L"）");
            return;
        }
        worker_.reset(execute.hProcess);
        if (!SetTimer(hwnd_, WorkerTimer, 100, nullptr)) {
            WaitForSingleObject(worker_.get(), INFINITE);
            CheckWorker();
        }
    }

    void CheckWorker() {
        if (!worker_) return;
        if (WaitForSingleObject(worker_.get(), 0) == WAIT_TIMEOUT) return;
        KillTimer(hwnd_, WorkerTimer);
        DWORD code = 1;
        GetExitCodeProcess(worker_.get(), &code);
        worker_.reset();
        DiscardStage();
        if (code) {
            FinishChange(L"操作失败，请查看管理员窗口中的错误信息。");
            return;
        }
        result_ = restoring_ ? L"已恢复首次替换前的角标设置。" : L"已保存新的角标设置。";
        if (SendMessageW(restart_, BM_GETCHECK, 0, 0) == BST_CHECKED) {
            SetStatus(result_ + L" 正在重启资源管理器…");
            const HWND owner = hwnd_;
            try {
                std::thread([owner] {
                    bool success = true;
                    try { RestartExplorer(); } catch (...) { success = false; NotifyExplorer(); }
                    PostMessageW(owner, RestartDone, success, 0);
                }).detach();
            } catch (const std::exception&) {
                NotifyExplorer();
                FinishChange(result_ + L" 若桌面尚未更新，请注销并重新登录。");
            }
        } else {
            NotifyExplorer();
            FinishChange(result_ + L" 若桌面尚未更新，请注销并重新登录。");
        }
    }

    void DiscardStage() {
        if (!staged_.empty()) {
            DeleteFileW(staged_.c_str());
            staged_.clear();
        }
    }

    void FinishChange(std::wstring message) {
        DiscardStage();
        busy_ = false;
        UpdateCurrent(false);
        SetControls();
        SetStatus(std::move(message));
    }

    HINSTANCE instance_;
    HWND hwnd_ = nullptr;
    HWND choose_ = nullptr, slider_ = nullptr, restart_ = nullptr, apply_ = nullptr, restore_ = nullptr;
    HFONT font_ = nullptr, heading_ = nullptr;
    HBRUSH background_ = nullptr;
    UINT dpi_ = 96;
    int percent_ = 50;
    bool busy_ = false, hasBackup_ = false, restoring_ = false;
    Image example_, current_, selected_;
    fs::path staged_;
    Handle worker_;
    std::wstring source_ = L"尚未选择文件　·　* WebP 需要系统解码器";
    std::wstring status_, result_;
};

int Run(HINSTANCE instance) {
    int count = 0;
    const std::unique_ptr<PWSTR, LocalDeleter> args(CommandLineToArgvW(GetCommandLineW(), &count));
    if (!args) Fail(L"无法读取启动参数。", GetLastError());
    if (count == 2 && std::wstring_view(args.get()[1]) == L"--restore") {
        ChangeSettings(true, {});
        return 0;
    }
    if (count == 3 && std::wstring_view(args.get()[1]) == L"--apply") {
        ChangeSettings(false, args.get()[2]);
        return 0;
    }
    if (count != 1) throw Error{L"启动参数无效。"};

    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(initialized)) Fail(L"无法初始化 Windows 图像服务。", static_cast<DWORD>(initialized));
    struct ComScope { ~ComScope() { CoUninitialize(); } } com;
    Gdiplus::GdiplusStartupInput input;
    ULONG_PTR token = 0;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) throw Error{L"无法初始化图像预览。"};
    struct GraphicsScope {
        ULONG_PTR token;
        ~GraphicsScope() { Gdiplus::GdiplusShutdown(token); }
    } graphics{token};
    INITCOMMONCONTROLSEX controls{sizeof(controls), ICC_BAR_CLASSES | ICC_STANDARD_CLASSES};
    if (!InitCommonControlsEx(&controls)) throw Error{L"无法初始化 Windows 控件。"};
    return Window(instance).Run();
}
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    try {
        return badge::Run(instance);
    } catch (const badge::Error& error) {
        MessageBoxW(nullptr, error.message.c_str(), L"快捷方式角标 · 操作失败", MB_OK | MB_ICONERROR);
    } catch (const std::exception&) {
        MessageBoxW(nullptr, L"无法完成操作，请检查文件权限与可用磁盘空间。",
                    L"快捷方式角标 · 操作失败", MB_OK | MB_ICONERROR);
    }
    return 1;
}
