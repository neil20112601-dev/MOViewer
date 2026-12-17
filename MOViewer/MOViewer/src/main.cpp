// Win32 + WebView2 外殼。
// 所有「計算」都在 engine.*（可攜 C++）；這裡只負責：視窗、檔案對話框、WebView2 訊息收發、
// 以及把耗時工作丟到單一背景執行緒，避免卡住 UI。
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <psapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wrl.h>

#include <condition_variable>
#include <deque>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "WebView2.h"
#include "WebView2EnvironmentOptions.h"
#include "engine.hpp"
#include "resource.h"

using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;
using Microsoft::WRL::Make;
namespace fs = std::filesystem;

namespace {

constexpr UINT WM_APP_POST = WM_APP + 1;  // 背景執行緒 → UI：送訊息給網頁
constexpr UINT WM_APP_CMD = WM_APP + 2;   // WebView 訊息 → 主視窗訊息迴圈處理

HWND g_hwnd = nullptr;
ComPtr<ICoreWebView2Controller> g_controller;
ComPtr<ICoreWebView2> g_webview;
mo::Engine g_engine;      // 只會在 g_worker 執行緒上被使用
fs::path g_lastDir;

// ───────── 字串轉換 ─────────
std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// ───────── 單一背景執行緒（依序執行；同時保證 g_engine 不會被並行存取）─────────
class Worker {
public:
    Worker() : th_([this] { loop(); }) {}
    ~Worker() {
        { std::lock_guard<std::mutex> l(m_); stop_ = true; }
        cv_.notify_all();
        th_.join();
    }
    void post(std::function<void()> f) {
        { std::lock_guard<std::mutex> l(m_); q_.push_back(std::move(f)); }
        cv_.notify_one();
    }

private:
    void loop() {
        for (;;) {
            std::function<void()> f;
            {
                std::unique_lock<std::mutex> l(m_);
                cv_.wait(l, [this] { return stop_ || !q_.empty(); });
                if (q_.empty()) return;  // stop_ 且已清空
                f = std::move(q_.front());
                q_.pop_front();
            }
            f();
        }
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> q_;
    bool stop_ = false;
    std::thread th_;  // 必須最後宣告
};
Worker g_worker;

// ───────── 回覆網頁 ─────────
size_t PrivateKB() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
        return pmc.PrivateUsage / 1024;  // 只計私有記憶體，不含 mmap 的檔案頁
    return 0;
}
void PostToPage(const std::string& utf8Json) {  // 任何執行緒都可呼叫
    auto* w = new std::wstring(Widen(utf8Json));
    if (!g_hwnd || !PostMessageW(g_hwnd, WM_APP_POST, 0, reinterpret_cast<LPARAM>(w))) delete w;
}
void ReplyOk(int id, const std::string& dataJson) {
    PostToPage("{\"id\":" + std::to_string(id) + ",\"ok\":true,\"mem\":" + std::to_string(PrivateKB()) +
               ",\"data\":" + dataJson + "}");
}
void ReplyErr(int id, const std::string& msg) {
    std::string m;
    mo::jsonAppendString(m, msg);
    PostToPage("{\"id\":" + std::to_string(id) + ",\"ok\":false,\"mem\":" + std::to_string(PrivateKB()) +
               ",\"error\":" + m + "}");
}
void RunEngine(int id, std::function<std::string()> fn) {
    g_worker.post([id, fn = std::move(fn)] {
        try { ReplyOk(id, fn()); }
        catch (const std::exception& e) { ReplyErr(id, e.what()); }
        catch (...) { ReplyErr(id, "未知錯誤"); }
    });
}

// ───────── 檔案對話框（UI 執行緒）─────────
fs::path PickOpenPath() {
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return {};
    COMDLG_FILTERSPEC types[] = {{L"Gaussian 輸出檔 (*.log;*.out)", L"*.log;*.out"}, {L"所有檔案", L"*.*"}};
    dlg->SetFileTypes(2, types);
    dlg->SetTitle(L"選擇 Gaussian 輸出檔");
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST | FOS_PATHMUSTEXIST);
    if (!g_lastDir.empty()) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(g_lastDir.c_str(), nullptr, IID_PPV_ARGS(&folder)))) dlg->SetFolder(folder.Get());
    }
    if (FAILED(dlg->Show(g_hwnd))) return {};
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return {};
    PWSTR p = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) return {};
    fs::path r(p);
    CoTaskMemFree(p);
    return r;
}
fs::path PickSavePath(const std::wstring& defaultName) {
    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return {};
    COMDLG_FILTERSPEC types[] = {{L"Excel 活頁簿 (*.xlsx)", L"*.xlsx"}};
    dlg->SetFileTypes(1, types);
    dlg->SetDefaultExtension(L"xlsx");
    dlg->SetFileName(defaultName.c_str());
    dlg->SetTitle(L"匯出 Excel");
    DWORD opts = 0;
    dlg->GetOptions(&opts);
    dlg->SetOptions(opts | FOS_FORCEFILESYSTEM | FOS_OVERWRITEPROMPT);
    if (!g_lastDir.empty()) {
        ComPtr<IShellItem> folder;
        if (SUCCEEDED(SHCreateItemFromParsingName(g_lastDir.c_str(), nullptr, IID_PPV_ARGS(&folder)))) dlg->SetFolder(folder.Get());
    }
    if (FAILED(dlg->Show(g_hwnd))) return {};
    ComPtr<IShellItem> item;
    if (FAILED(dlg->GetResult(&item))) return {};
    PWSTR p = nullptr;
    if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &p))) return {};
    fs::path r(p);
    CoTaskMemFree(p);
    return r;
}

// ───────── 網頁指令（在主視窗訊息迴圈中處理）─────────
struct UiCmd {
    std::string json;
    fs::path dropped;  // 若訊息帶有拖放的 File 物件，這裡是它的實際路徑
};

void HandleUiCommand(const UiCmd& c) {
    mo::Json msg;
    try { msg = mo::Json::parse(c.json); }
    catch (...) { return; }
    const int id = msg["id"].asInt();
    const std::string cmd = msg["cmd"].asString();

    if (cmd == "pickLog" || cmd == "dropFile") {
        fs::path p = (cmd == "pickLog") ? PickOpenPath() : c.dropped;
        if (p.empty()) {
            if (cmd == "pickLog") ReplyOk(id, "{\"cancelled\":true}");
            else ReplyErr(id, "無法取得拖放檔案的路徑");
            return;
        }
        g_lastDir = p.parent_path();
        RunEngine(id, [p] { return g_engine.openFile(p); });
    } else if (cmd == "export") {
        fs::path out = PickSavePath(Widen(msg["defaultName"].asString()));
        if (out.empty()) { ReplyOk(id, "{\"cancelled\":true}"); return; }
        const int bs = msg["blockSize"].asInt(5);
        RunEngine(id, [out, bs] { return g_engine.exportXlsx(out, bs); });
    } else if (cmd == "reveal") {
        std::wstring args = L"/select,\"" + Widen(msg["path"].asString()) + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
        ReplyOk(id, "{}");
    } else {
        RunEngine(id, [cmd, msg] { return g_engine.handle(cmd, msg); });
    }
}

// ───────── WebView2 ─────────
std::wstring LoadHtml() {
#ifndef NDEBUG  // Debug 版：若 exe 旁有 ui\index.html 就直接用，改 UI 不用重新編譯
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    fs::path dev = fs::path(exe).parent_path() / L"ui" / L"index.html";
    if (fs::exists(dev)) {
        HANDLE f = CreateFileW(dev.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f != INVALID_HANDLE_VALUE) {
            DWORD n = GetFileSize(f, nullptr), got = 0;
            std::string s(n, '\0');
            ReadFile(f, s.data(), n, &got, nullptr);
            CloseHandle(f);
            return Widen(s);
        }
    }
#endif
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(IDR_INDEX_HTML), RT_RCDATA);
    if (!r) return L"<h1>missing UI resource</h1>";
    HGLOBAL g = LoadResource(nullptr, r);
    return Widen(std::string(static_cast<const char*>(LockResource(g)), SizeofResource(nullptr, r)));
}

bool SystemUsesDark() {
    DWORD v = 1, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v == 0;
}

void SetMemoryLevel(bool low) {
    if (!g_webview) return;
    ComPtr<ICoreWebView2_19> w19;
    if (SUCCEEDED(g_webview.As(&w19)))
        w19->put_MemoryUsageTargetLevel(low ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW
                                            : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
}

void ResizeWebView() {
    if (!g_controller) return;
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    g_controller->put_Bounds(rc);
}

void ConfigureWebView() {
    ComPtr<ICoreWebView2Settings> st;
    g_webview->get_Settings(&st);
    st->put_IsStatusBarEnabled(FALSE);
    st->put_IsZoomControlEnabled(FALSE);
    st->put_IsBuiltInErrorPageEnabled(FALSE);
#ifdef NDEBUG
    st->put_AreDefaultContextMenusEnabled(FALSE);
    st->put_AreDevToolsEnabled(FALSE);
    ComPtr<ICoreWebView2Settings3> s3;
    if (SUCCEEDED(st.As(&s3))) s3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
#endif
    ComPtr<ICoreWebView2Settings4> s4;
    if (SUCCEEDED(st.As(&s4))) { s4->put_IsPasswordAutosaveEnabled(FALSE); s4->put_IsGeneralAutofillEnabled(FALSE); }

    // 背景色與網頁一致，避免啟動瞬間白閃
    ComPtr<ICoreWebView2Controller2> c2;
    if (SUCCEEDED(g_controller.As(&c2))) {
        COREWEBVIEW2_COLOR c = SystemUsesDark() ? COREWEBVIEW2_COLOR{255, 15, 20, 32} : COREWEBVIEW2_COLOR{255, 238, 241, 245};
        c2->put_DefaultBackgroundColor(c);
    }

    EventRegistrationToken tok;
    // 只放行內嵌頁面本身（NavigateToString 的 data: 與 about:blank）；其他導覽一律取消，
    // 例如不小心把檔案拖到網頁上，WebView2 預設會跳去開那個檔案。
    g_webview->add_NavigationStarting(
        Callback<ICoreWebView2NavigationStartingEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NavigationStartingEventArgs* a) -> HRESULT {
                LPWSTR uri = nullptr;
                a->get_Uri(&uri);
                std::wstring u = uri ? uri : L"";
                CoTaskMemFree(uri);
                if (u.rfind(L"data:", 0) != 0 && u != L"about:blank") a->put_Cancel(TRUE);
                return S_OK;
            }).Get(), &tok);
    g_webview->add_NewWindowRequested(
        Callback<ICoreWebView2NewWindowRequestedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* a) -> HRESULT {
                a->put_Handled(TRUE);
                return S_OK;
            }).Get(), &tok);

    g_webview->add_WebMessageReceived(
        Callback<ICoreWebView2WebMessageReceivedEventHandler>(
            [](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                LPWSTR js = nullptr;
                if (FAILED(args->get_WebMessageAsJson(&js)) || !js) return S_OK;
                auto cmd = std::make_unique<UiCmd>();
                cmd->json = Narrow(js);
                CoTaskMemFree(js);

                // 拖放：JS 以 postMessageWithAdditionalObjects 附上 File，這裡取出真實路徑
                ComPtr<ICoreWebView2WebMessageReceivedEventArgs2> a2;
                if (SUCCEEDED(args->QueryInterface(IID_PPV_ARGS(&a2)))) {
                    ComPtr<ICoreWebView2ObjectCollectionView> objs;
                    UINT32 count = 0;
                    if (SUCCEEDED(a2->get_AdditionalObjects(&objs)) && objs && SUCCEEDED(objs->get_Count(&count)) && count > 0) {
                        ComPtr<IUnknown> u;
                        if (SUCCEEDED(objs->GetValueAtIndex(0, &u))) {
                            ComPtr<ICoreWebView2File> file;
                            if (SUCCEEDED(u.As(&file))) {
                                LPWSTR path = nullptr;
                                if (SUCCEEDED(file->get_Path(&path)) && path) { cmd->dropped = fs::path(path); CoTaskMemFree(path); }
                            }
                        }
                    }
                }
                // 不在事件回呼裡開對話框：丟回主視窗訊息迴圈再處理
                if (!PostMessageW(g_hwnd, WM_APP_CMD, 0, reinterpret_cast<LPARAM>(cmd.get()))) return S_OK;
                cmd.release();
                return S_OK;
            }).Get(), &tok);

    g_webview->NavigateToString(LoadHtml().c_str());  // 內嵌 HTML（上限 2 MB）
}

void InitWebView(HWND hwnd) {
    auto options = Make<CoreWebView2EnvironmentOptions>();
    // 可依需要調整；這些旗標不影響功能，只是少做背景工作
    options->put_AdditionalBrowserArguments(
        L"--disable-background-networking --disable-component-update --disable-sync --no-first-run "
        L"--renderer-process-limit=1 --js-flags=--max-old-space-size=192");

    PWSTR local = nullptr;
    SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local);
    std::wstring udf = std::wstring(local) + L"\\MOViewer\\WebView2";
    CoTaskMemFree(local);
    SHCreateDirectoryExW(nullptr, udf.c_str(), nullptr);

    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, udf.c_str(), options.Get(),
        Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [hwnd](HRESULT res, ICoreWebView2Environment* env) -> HRESULT {
                if (FAILED(res) || !env) {
                    MessageBoxW(hwnd, L"無法建立 WebView2 環境。\n請安裝 Microsoft Edge WebView2 Runtime（Windows 11 已內建）。",
                                L"Gaussian MO Viewer", MB_ICONERROR);
                    return res;
                }
                env->CreateCoreWebView2Controller(
                    hwnd, Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
                              [hwnd](HRESULT res2, ICoreWebView2Controller* ctl) -> HRESULT {
                                  if (FAILED(res2) || !ctl) return res2;
                                  g_controller = ctl;
                                  g_controller->get_CoreWebView2(&g_webview);
                                  ResizeWebView();
                                  ConfigureWebView();
                                  return S_OK;
                              }).Get());
                return S_OK;
            }).Get());
    if (FAILED(hr))
        MessageBoxW(hwnd, L"找不到 WebView2 Runtime。\n請到 Microsoft 網站安裝 Evergreen Runtime 後再開啟。",
                    L"Gaussian MO Viewer", MB_ICONERROR);
}

// ───────── 視窗 ─────────
LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
        case WM_SIZE:
            if (w == SIZE_MINIMIZED) {
                SetMemoryLevel(true);                 // 縮小時請 WebView2 降低記憶體
                EmptyWorkingSet(GetCurrentProcess()); // 本程序工作集也一併修剪
            } else {
                SetMemoryLevel(false);
                ResizeWebView();
            }
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mm = reinterpret_cast<MINMAXINFO*>(l);
            UINT dpi = GetDpiForWindow(h);
            mm->ptMinTrackSize.x = MulDiv(900, dpi, 96);
            mm->ptMinTrackSize.y = MulDiv(600, dpi, 96);
            return 0;
        }
        case WM_DPICHANGED: {
            auto* r = reinterpret_cast<RECT*>(l);
            SetWindowPos(h, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (l && lstrcmpW(reinterpret_cast<LPCWSTR>(l), L"ImmersiveColorSet") == 0) {
                BOOL dark = SystemUsesDark();
                DwmSetWindowAttribute(h, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
            }
            return 0;
        case WM_APP_POST: {
            std::unique_ptr<std::wstring> msg(reinterpret_cast<std::wstring*>(l));
            if (g_webview) g_webview->PostWebMessageAsJson(msg->c_str());
            return 0;
        }
        case WM_APP_CMD: {
            std::unique_ptr<UiCmd> cmd(reinterpret_cast<UiCmd*>(l));
            HandleUiCommand(*cmd);
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nShow) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(SystemUsesDark() ? RGB(15, 20, 32) : RGB(238, 241, 245));
    wc.lpszClassName = L"MOViewerWnd";
    RegisterClassExW(&wc);

    UINT dpi = GetDpiForSystem();
    g_hwnd = CreateWindowExW(0, wc.lpszClassName, L"Gaussian MO Viewer", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             MulDiv(1360, dpi, 96), MulDiv(860, dpi, 96), nullptr, nullptr, hInst, nullptr);
    if (!g_hwnd) return 1;
    BOOL dark = SystemUsesDark();
    DwmSetWindowAttribute(g_hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof(dark));
    ShowWindow(g_hwnd, nShow);
    UpdateWindow(g_hwnd);

    InitWebView(g_hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_controller.Reset();
    g_webview.Reset();
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
