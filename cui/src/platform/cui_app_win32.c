/* Win32 后端（Windows 7 及更高版本）。按显示器 DPI 感知、WGL OpenGL 3.3 并带
 * GDI 软件回退、UTF-16 文本输入且输入法窗口定位在插入符处、剪贴板、深色标题栏与
 * 平滑的实时缩放。 */
#include "cui_platform.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <imm.h>

#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif
#ifndef WM_MOUSEHWHEEL
#define WM_MOUSEHWHEEL 0x020E
#endif

typedef HGLRC (WINAPI *PFN_wglCreateContextAttribsARB)(HDC, HGLRC, const int *);
typedef BOOL (WINAPI *PFN_wglSwapIntervalEXT)(int);
typedef BOOL (WINAPI *PFN_SetProcessDpiAwarenessContext)(HANDLE);
typedef HRESULT (WINAPI *PFN_SetProcessDpiAwareness)(int);
typedef UINT (WINAPI *PFN_GetDpiForWindow)(HWND);
typedef BOOL (WINAPI *PFN_AdjustWindowRectExForDpi)(LPRECT, DWORD, BOOL, DWORD, UINT);
typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
typedef HANDLE (WINAPI *PFN_CreateWaitableTimerExW)(LPSECURITY_ATTRIBUTES, LPCWSTR, DWORD, DWORD);

#define WGL_CONTEXT_MAJOR_VERSION_ARB_ 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB_ 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB_ 0x9126
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB_ 0x0001

typedef struct {
    HWND hwnd;
    HDC hdc;
    HGLRC glrc;
    int width, height;     /* 客户区像素 */
    float scale;
    bool tracking;
    WCHAR high_surrogate;
    RECT ime_caret;        /* 焦点文本框的插入符位置（客户区像素），输入法窗口在此打开 */
    bool ime_caret_set;
    int sys_caret_h;       /* 隐藏的系统插入符的高度，没有插入符时为 0 */
    HCURSOR cursors[CUI_CURSOR_COUNT];
    cui_cursor cursor;
    bool in_size_move;
    bool title_dark;          /* 已经发给 DWM 的标题栏明暗 */
    bool title_dark_set;      /* title_dark 是否已经发过（第一次总得发） */
    double transition_until;   /* DWM 最大化、最小化或还原动画运行到此时为止 */
    bool swap_fast, vsync;     /* 该动画期间交换间隔为 0；之后按应用要求恢复垂直同步 */
    PFN_wglSwapIntervalEXT set_swap_interval;
    BITMAPINFO bmi;
    /* 持久 DIB section（零拷贝软件表面 + 局部 BitBlt）：软件渲染器直接画进 alpha_bits，
     * 呈现时 BitBlt 到窗口 DC，避免每帧 SetDIBitsToDevice 的全量拷贝。 */
    HDC alpha_dc;
    HBITMAP alpha_bmp;
    HGDIOBJ alpha_oldbmp;
    uint8_t *alpha_bits;
    int alpha_width, alpha_height;
    struct {
        bool on, leaving;          /* leaving：下面的 placement 已换算到其显示器像素 */
        LONG_PTR style;            /* 全屏时窗口回退到的样式、placement 与保存的 placement */
        WINDOWPLACEMENT placement;
        cui_window_placement saved;
    } full;
    HANDLE timer;          /* 定时等待：在 Windows 支持的地方使用高精度计时（10 1803 及更高版本） */
} cui__win32;

static HMODULE cui__opengl32;
static PFN_GetDpiForWindow cui__GetDpiForWindow;
static PFN_AdjustWindowRectExForDpi cui__AdjustWindowRectExForDpi;

static cui__win32 *cui__w(cui_app *app) { return app->plat; }

static bool cui__win32_alpha_dib(cui_app *app, int width, int height);
static void cui__win32_alpha_free(cui__win32 *w);
static void *cui__win32_sw_surface(cui_app *app, int width, int height, int *stride);
static void cui__win32_cover_monitor(HWND hwnd);

double cui__plat_now(void) {
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (!freq.QuadPart) QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq.QuadPart;
}

const char *cui__plat_name(void) { return "win32"; }

int cui__plat_system_dark(void) {
    HKEY key;
    DWORD value = 1, size = sizeof value;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_READ, &key) != ERROR_SUCCESS)
        return -1;
    LONG r = RegQueryValueExW(key, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&value, &size);
    RegCloseKey(key);
    if (r != ERROR_SUCCESS) return -1;
    return value == 0 ? 1 : 0;
}

static void cui__win32_dpi_awareness(void) {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    PFN_SetProcessDpiAwarenessContext ctx = user32 ? (PFN_SetProcessDpiAwarenessContext)(void *)GetProcAddress(user32, "SetProcessDpiAwarenessContext") : NULL;
    if (user32) {
        cui__GetDpiForWindow = (PFN_GetDpiForWindow)(void *)GetProcAddress(user32, "GetDpiForWindow");
        cui__AdjustWindowRectExForDpi = (PFN_AdjustWindowRectExForDpi)(void *)GetProcAddress(user32, "AdjustWindowRectExForDpi");
    }
    if (ctx && ctx((HANDLE)-4 /* PER_MONITOR_AWARE_V2 */)) return;
    HMODULE shcore = LoadLibraryW(L"shcore.dll");
    if (shcore) {
        PFN_SetProcessDpiAwareness f = (PFN_SetProcessDpiAwareness)(void *)GetProcAddress(shcore, "SetProcessDpiAwareness");
        if (f && SUCCEEDED(f(2))) return;
    }
    SetProcessDPIAware();
}

static float cui__win32_window_scale(HWND hwnd) {
    const char *env = getenv("CUI_SCALE");
    if (env) { float s = (float)atof(env); if (s > 0.25f && s < 8) return s; }
    UINT dpi = 96;
    if (cui__GetDpiForWindow && hwnd) dpi = cui__GetDpiForWindow(hwnd);
    else {
        HDC dc = GetDC(NULL);
        dpi = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(NULL, dc);
    }
    return dpi > 0 ? (float)dpi / 96.0f : 1.0f;
}

static void cui__win32_dark_titlebar(HWND hwnd, bool dark) {
    static PFN_DwmSetWindowAttribute set;
    static bool tried;
    if (!tried) {
        tried = true;
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) set = (PFN_DwmSetWindowAttribute)(void *)GetProcAddress(dwm, "DwmSetWindowAttribute");
    }
    if (!set) return;
    BOOL v = dark ? TRUE : FALSE;
    if (FAILED(set(hwnd, 20, &v, sizeof v))) set(hwnd, 19, &v, sizeof v);
}

/* 标题栏跟着主题走。
 *
 * 非客户区是 DWM 画的，`cui_set_theme` 管不到它，所以这里在每帧画完之后比一次
 * "当前主题的明暗是否已经发给 DWM"。只在真的变了那一帧发属性——DwmSetWindowAttribute
 * 会让 DWM 重新合成一次窗口，每帧都发等于每帧闪一下。
 *
 * Win10 部分版本收到属性后不会自己重绘非客户区（标题栏颜色要等下次激活/缩放才变），
 * 所以再补一次 SWP_FRAMECHANGED 把非客户区重算一遍。只对窗口尺寸位置做 NOMOVE/
 * NOSIZE，不动客户区内容。 */
void cui__plat_sync_theme(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->hwnd) return;
    bool dark = app->ui && app->ui->mode == CUI_THEME_DARK;
    if (w->title_dark_set && w->title_dark == dark) return;
    w->title_dark = dark;
    w->title_dark_set = true;
    cui__win32_dark_titlebar(w->hwnd, dark);
    SetWindowPos(w->hwnd, NULL, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static int cui__win32_mods(void) {
    int m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= CUI_MOD_SHIFT;
    if (GetKeyState(VK_CONTROL) & 0x8000) m |= CUI_MOD_CTRL;
    if (GetKeyState(VK_MENU) & 0x8000) m |= CUI_MOD_ALT;
    if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) m |= CUI_MOD_SUPER;
    return m;
}

static cui_key cui__win32_key(WPARAM vk) {
    if (vk >= 'A' && vk <= 'Z') return (cui_key)(CUI_KEY_A + (int)(vk - 'A'));
    if (vk >= '0' && vk <= '9') return (cui_key)(CUI_KEY_0 + (int)(vk - '0'));
    if (vk >= VK_F1 && vk <= VK_F12) return (cui_key)(CUI_KEY_F1 + (int)(vk - VK_F1));
    switch (vk) {
    case VK_TAB: return CUI_KEY_TAB;
    case VK_RETURN: return CUI_KEY_ENTER;
    case VK_ESCAPE: return CUI_KEY_ESCAPE;
    case VK_BACK: return CUI_KEY_BACKSPACE;
    case VK_DELETE: return CUI_KEY_DELETE;
    case VK_SPACE: return CUI_KEY_SPACE;
    case VK_LEFT: return CUI_KEY_LEFT;
    case VK_RIGHT: return CUI_KEY_RIGHT;
    case VK_UP: return CUI_KEY_UP;
    case VK_DOWN: return CUI_KEY_DOWN;
    case VK_HOME: return CUI_KEY_HOME;
    case VK_END: return CUI_KEY_END;
    case VK_PRIOR: return CUI_KEY_PAGE_UP;
    case VK_NEXT: return CUI_KEY_PAGE_DOWN;
    case VK_OEM_MINUS: return CUI_KEY_MINUS;
    case VK_OEM_PLUS: return CUI_KEY_EQUAL;
    case VK_OEM_COMMA: return CUI_KEY_COMMA;
    case VK_OEM_PERIOD: return CUI_KEY_PERIOD;
    case VK_OEM_2: return CUI_KEY_SLASH;
    default: return CUI_KEY_NONE;
    }
}

static void cui__win32_set_cursor(void *user, cui_cursor c) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    if ((int)c < 0 || c >= CUI_CURSOR_COUNT) return;
    w->cursor = c;
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(w->hwnd, &p);
    if (p.x >= 0 && p.y >= 0 && p.x < w->width && p.y < w->height) SetCursor(w->cursors[c]);
}

static void cui__win32_set_clip(void *user, const char *utf8) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    int n = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
    if (n <= 0 || !OpenClipboard(w->hwnd)) return;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (SIZE_T)n * sizeof(WCHAR));
    if (mem) {
        WCHAR *dst = GlobalLock(mem);
        MultiByteToWideChar(CP_UTF8, 0, utf8, -1, dst, n);
        GlobalUnlock(mem);
        if (!SetClipboardData(CF_UNICODETEXT, mem)) GlobalFree(mem);
    }
    CloseClipboard();
}

static const char *cui__win32_get_clip(void *user) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    if (!OpenClipboard(w->hwnd)) return NULL;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    const char *result = NULL;
    if (h) {
        const WCHAR *src = GlobalLock(h);
        if (src) {
            int n = WideCharToMultiByte(CP_UTF8, 0, src, -1, NULL, 0, NULL, NULL);
            if (n > 0) {
                char *buf = malloc((size_t)n);
                if (buf) {
                    WideCharToMultiByte(CP_UTF8, 0, src, -1, buf, n, NULL, NULL);
                    /* 去掉回车符 */
                    char *o = buf;
                    for (char *p = buf; *p; p++) if (*p != '\r') *o++ = *p;
                    *o = 0;
                    cui__app_set_clipboard_cache(app, buf);
                    free(buf);
                    result = app->clipboard;
                }
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return result;
}

/* 告知输入法插入符的位置：组合窗口从插入符处开始，候选列表在该行下方打开且不遮
 * 挡该行。各输入法读取的信息不同，因此每种形式都要设置。经 TSF 运行的中文输入法
 * 读取候选位置，日文与韩文输入法读取排除矩形，而较旧的输入法、放大镜与屏幕阅读
 * 器跟随系统插入符，该系统插入符始终隐藏：CUI 自己绘制插入符。 */
static void cui__win32_place_ime(cui__win32 *w) {
    if (!w->ime_caret_set) return;
    RECT c = w->ime_caret;
    if (GetFocus() == w->hwnd) {
        int h = (int)(c.bottom - c.top);
        if (w->sys_caret_h != h) {
            if (w->sys_caret_h) DestroyCaret();
            w->sys_caret_h = CreateCaret(w->hwnd, NULL, 1, h) ? h : 0;
        }
        if (w->sys_caret_h) SetCaretPos(c.left, c.top);
    }
    HIMC imc = ImmGetContext(w->hwnd);
    if (!imc) return;   /* 此窗口或此键盘布局没有输入法 */
    COMPOSITIONFORM comp;
    memset(&comp, 0, sizeof comp);
    comp.dwStyle = CFS_POINT;
    comp.ptCurrentPos.x = c.left;
    comp.ptCurrentPos.y = c.top;
    ImmSetCompositionWindow(imc, &comp);
    CANDIDATEFORM cand;
    memset(&cand, 0, sizeof cand);
    cand.dwIndex = 0;
    cand.dwStyle = CFS_CANDIDATEPOS;
    cand.ptCurrentPos.x = c.left;
    cand.ptCurrentPos.y = c.bottom;
    ImmSetCandidateWindow(imc, &cand);
    cand.dwStyle = CFS_EXCLUDE;
    cand.ptCurrentPos.y = c.top;
    cand.rcArea = c;
    ImmSetCandidateWindow(imc, &cand);
    ImmReleaseContext(w->hwnd, imc);
}

/* 文本框获得焦点的每一帧 CUI 都会调用它，插入符以窗口坐标点表示；只有插入符移动
 * 时才通知输入法。 */
static void cui__win32_text_input_rect(void *user, cui_rect caret) {
    cui_app *app = user;
    cui__win32 *w = cui__w(app);
    float s = w->scale;
    RECT r;
    r.left = (LONG)floorf(caret.x * s);
    r.top = (LONG)floorf(caret.y * s);
    r.right = r.left + CUI_MAX(1, (LONG)ceilf(caret.w * s));
    r.bottom = r.top + CUI_MAX(1, (LONG)ceilf(caret.h * s));
    if (w->ime_caret_set && EqualRect(&r, &w->ime_caret)) return;
    w->ime_caret = r;
    w->ime_caret_set = true;
    cui__win32_place_ime(w);
}

/* 最大化、最小化与还原会播放一段 DWM 动画并占用交换链：其中的垂直同步交换会在整
 * 个动画期间阻塞消息循环，约一秒。动画运行期间以不等待垂直同步的方式呈现，使帧
 * 持续到来，由 DWM 对最新一帧做动画；之后的第一次交换恢复垂直同步
 * （cui__plat_gl_swap）。见 issue 117。 */
static void cui__win32_transition(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->vsync || !w->set_swap_interval) return;
    w->transition_until = cui__plat_now() + 0.32;
    if (!w->swap_fast) { w->set_swap_interval(0); w->swap_fast = true; app->present_fast = true; }
}

static LRESULT CALLBACK cui__win32_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    cui_app *app = (cui_app *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (!app) {
        if (msg == WM_NCCREATE) {
            CREATESTRUCTW *cs = (CREATESTRUCTW *)lp;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    cui__win32 *w = cui__w(app);
    cui_ctx *ui = app->ui;
    float s = w ? w->scale : 1.0f;
    switch (msg) {
    case WM_CLOSE:
        cui__app_request_close(app);
        return 0;
    case WM_SIZE:
        if (w) {
            w->width = LOWORD(lp);
            w->height = HIWORD(lp);
            cui_request_redraw(ui);
            if (w->in_size_move && w->width > 0 && w->height > 0) cui__app_live_frame(app);
        }
        return 0;
    case WM_ENTERSIZEMOVE: if (w) w->in_size_move = true; return 0;
    case WM_SYSCOMMAND: {   /* 标题栏的按钮与双击、任务栏 */
        UINT cmd = (UINT)wp & 0xFFF0;
        if (w && w->full.on && (cmd == SC_MAXIMIZE || cmd == SC_MOVE || cmd == SC_SIZE)) return 0;   /* Alt+Space 菜单 */
        if (cmd == SC_MAXIMIZE || cmd == SC_MINIMIZE || cmd == SC_RESTORE) cui__win32_transition(app);
        break;   /* 由 DefWindowProc 执行该命令 */
    }
    case WM_EXITSIZEMOVE: if (w) w->in_size_move = false; return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        if (w && w->in_size_move) cui__app_live_frame(app);
        cui_request_redraw(ui);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DPICHANGED: {
        if (w) w->scale = (float)HIWORD(wp) / 96.0f;
        RECT *r = (RECT *)lp;
        if (w && w->full.on) cui__win32_cover_monitor(hwnd);
        else if (!w || !w->full.leaving)
            SetWindowPos(hwnd, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        cui_request_redraw(ui);
        return 0;
    }
    case WM_DISPLAYCHANGE:   /* 分辨率改变或减少了一台显示器 */
        if (w && w->full.on && !IsIconic(hwnd)) cui__win32_cover_monitor(hwnd);
        break;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *mm = (MINMAXINFO *)lp;
        if (w && w->full.on) return 0;   /* 用 monitor 尺寸，即使低于应用最小尺寸 */
        float sc = w ? w->scale : cui__win32_window_scale(hwnd);
        RECT r = { 0, 0, (LONG)(app->desc.min_width * sc), (LONG)(app->desc.min_height * sc) };
        AdjustWindowRectEx(&r, (DWORD)GetWindowLongW(hwnd, GWL_STYLE), FALSE, 0);
        mm->ptMinTrackSize.x = r.right - r.left;
        mm->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_MOUSEMOVE:
        if (w && !w->tracking) {
            TRACKMOUSEEVENT tme = { sizeof tme, TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            w->tracking = true;
        }
        cui_input_mouse_move(ui, (float)GET_X_LPARAM(lp) / s, (float)GET_Y_LPARAM(lp) / s);
        return 0;
    case WM_MOUSELEAVE:
        if (w) w->tracking = false;
        cui_input_mouse_leave(ui);
        return 0;
    case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN:
    case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: {
        bool down = msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN;
        cui_mouse_button b = (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP) ? CUI_MOUSE_LEFT
                           : (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP) ? CUI_MOUSE_RIGHT : CUI_MOUSE_MIDDLE;
        cui_input_mouse_move(ui, (float)GET_X_LPARAM(lp) / s, (float)GET_Y_LPARAM(lp) / s);
        cui_input_mouse_button(ui, b, down);
        if (down) SetCapture(hwnd);
        else if (!(wp & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON))) ReleaseCapture();
        return 0;
    }
    case WM_MOUSEWHEEL:
        cui_input_scroll(ui, 0, (float)GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA);
        return 0;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        UINT n = DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0);
        if (n > 64) n = 64;
        POINT pt = { 0, 0 };
        DragQueryPoint(drop, &pt);
        char *paths[64] = { 0 };   /* 清零：MinGW 无法判断只读取了前 `got` 个 */
        int got = 0;
        for (UINT i = 0; i < n; i++) {
            UINT len = DragQueryFileW(drop, i, NULL, 0);
            WCHAR *wbuf = (WCHAR *)malloc(sizeof(WCHAR) * (len + 1));
            if (!wbuf) continue;
            DragQueryFileW(drop, i, wbuf, len + 1);
            int u = WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, NULL, 0, NULL, NULL);
            char *ubuf = u > 0 ? (char *)malloc((size_t)u) : NULL;
            if (ubuf) { WideCharToMultiByte(CP_UTF8, 0, wbuf, -1, ubuf, u, NULL, NULL); paths[got++] = ubuf; }
            free(wbuf);
        }
        DragFinish(drop);
        cui_input_file_drop(ui, (const char *const *)paths, got, (float)pt.x / s, (float)pt.y / s);
        for (int i = 0; i < got; i++) free(paths[i]);
        SetForegroundWindow(hwnd);
        return 0;
    }
    case WM_MOUSEHWHEEL:
        cui_input_scroll(ui, -(float)GET_WHEEL_DELTA_WPARAM(wp) / (float)WHEEL_DELTA, 0);
        return 0;
    case WM_KEYDOWN: case WM_SYSKEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: {
        bool down = msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN;
        cui_key k = cui__win32_key(wp);
        if (k) cui_input_key(ui, k, down, cui__win32_mods());
        else if (wp == VK_SHIFT || wp == VK_CONTROL || wp == VK_MENU || wp == VK_LWIN || wp == VK_RWIN)
            cui_input_key(ui, CUI_KEY_NONE, down, cui__win32_mods());   /* 单独的修饰键：快捷键之后释放 Ctrl 必须被记录 */
        if (msg == WM_SYSKEYDOWN && wp == VK_F4) break;
        if (msg == WM_SYSKEYDOWN || msg == WM_SYSKEYUP) return 0;
        return 0;
    }
    case WM_CHAR: {
        WCHAR c = (WCHAR)wp;
        if (c >= 0xD800 && c <= 0xDBFF) { if (w) w->high_surrogate = c; return 0; }
        uint32_t cp = c;
        if (c >= 0xDC00 && c <= 0xDFFF) {
            if (!w || !w->high_surrogate) return 0;
            cp = 0x10000 + (((uint32_t)w->high_surrogate - 0xD800) << 10) + ((uint32_t)c - 0xDC00);
            w->high_surrogate = 0;
        }
        if (cp < 32 || cp == 127) return 0;
        char buf[8];
        int n = cui__utf8_encode(cp, buf);
        buf[n] = 0;
        cui_input_text(ui, buf);
        return 0;
    }
    /* 输入法提交的文本以 WM_CHAR 到达，每次一个 UTF-16 单元：
     * DefWindowProcW 把 WM_IME_COMPOSITION 的结果字符串转换为
     * WM_IME_CHAR，再转换为 WM_CHAR，因此这里两者都不读取。 */
    case WM_IME_STARTCOMPOSITION:
        if (w) cui__win32_place_ime(w);
        break;
    case WM_SETFOCUS:
        if (w) cui__win32_place_ime(w);
        cui_input_focus(ui, true);
        return 0;
    case WM_KILLFOCUS:
        if (w && w->sys_caret_h) { DestroyCaret(); w->sys_caret_h = 0; }
        cui_input_focus(ui, false);
        return 0;
    case WM_SETCURSOR:
        if (w && LOWORD(lp) == HTCLIENT) { SetCursor(w->cursors[w->cursor]); return TRUE; }
        break;
    case WM_SETTINGCHANGE:
        if (app->desc.follow_system_theme && lp && lstrcmpW((LPCWSTR)lp, L"ImmersiveColorSet") == 0) {
            int dark = cui__plat_system_dark();
            if (dark >= 0) {
                cui_set_theme(ui, dark ? CUI_THEME_DARK : CUI_THEME_LIGHT);
                cui__plat_sync_theme(app);   /* 标题栏跟客户区同一时刻换 */
            }
        }
        break;
    default:
        /* 应用登记过的原生消息（WM_DEVICECHANGE、WM_POWERBROADCAST…）。后端自己
         * 处理的消息不会走到这里，所以热路径上只多这一处比较；没有登记项时
         * 连表都不看。 */
        if (app->msg_hook_count > 0) {
            intptr_t result = 0;
            if (cui__app_dispatch_msg(app, msg, (uintptr_t)wp, (uintptr_t)lp, &result)) return (LRESULT)result;
        }
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* 窗口 DPI 下内容四周的边框；left 与 top 为负值。 */
static RECT cui__win32_frame(HWND hwnd) {
    RECT r = { 0, 0, 0, 0 };
    DWORD style = (DWORD)GetWindowLongW(hwnd, GWL_STYLE);
    if (cui__AdjustWindowRectExForDpi && cui__GetDpiForWindow) cui__AdjustWindowRectExForDpi(&r, style, FALSE, 0, cui__GetDpiForWindow(hwnd));
    else AdjustWindowRectEx(&r, style, FALSE, 0);
    return r;
}

bool cui__plat_init(cui_app *app) {
    cui__win32_dpi_awareness();
    cui__win32 *w = calloc(1, sizeof *w);
    if (!w) return false;
    HINSTANCE inst = GetModuleHandleW(NULL);
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_OWNDC | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = cui__win32_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)IDI_APPLICATION);
    wc.lpszClassName = L"CUIWindow";
    RegisterClassExW(&wc);
    DWORD style = WS_OVERLAPPEDWINDOW;
    if (app->desc.fixed_size) style &= ~(DWORD)(WS_THICKFRAME | WS_MAXIMIZEBOX);
    float scale = cui__win32_window_scale(NULL);
    RECT r = { 0, 0, (LONG)(app->desc.width * scale), (LONG)(app->desc.height * scale) };
    AdjustWindowRectEx(&r, style, FALSE, 0);
    WCHAR title[256];
    MultiByteToWideChar(CP_UTF8, 0, app->title, -1, title, 256);
    app->plat = w;
    const cui_window_placement *pl = app->desc.placement;
    int left = CW_USEDEFAULT, top = CW_USEDEFAULT;
    if (pl && pl->has_position) {
        /* 只记录标题栏位于某台显示器上的位置：显示器已拔出的位置交给 Windows 处
         * 理 */
        RECT caption = { pl->x + r.left, pl->y + r.top, pl->x + r.right, pl->y };
        if (MonitorFromRect(&caption, MONITOR_DEFAULTTONULL)) { left = caption.left; top = caption.top; }
    }
    w->hwnd = CreateWindowExW(0, wc.lpszClassName, title, style, left, top, r.right - r.left, r.bottom - r.top,
                              NULL, NULL, inst, app);
    if (!w->hwnd) { free(w); app->plat = NULL; return false; }
    DragAcceptFiles(w->hwnd, TRUE);   /* 从资源管理器拖入的文件以 WM_DROPFILES 到达 */
    w->scale = cui__win32_window_scale(w->hwnd);
    if (w->scale != scale) {
        /* 按窗口打开时所在显示器的 DPI 计算的边框，保存的位置可能使它不是主显示
         * 器 */
        RECT f = cui__win32_frame(w->hwnd);
        int fw = (int)(app->desc.width * w->scale) + (f.right - f.left);
        int fh = (int)(app->desc.height * w->scale) + (f.bottom - f.top);
        SetWindowPos(w->hwnd, NULL, 0, 0, fw, fh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    /* 边框是按主显示器 DPI 测量的：精确放置内容 */
    if (left != CW_USEDEFAULT) cui__plat_set_position(app, pl->x, pl->y);
    RECT cr;
    GetClientRect(w->hwnd, &cr);
    w->width = cr.right; w->height = cr.bottom;
    w->hdc = GetDC(w->hwnd);
    LPCWSTR ids[CUI_CURSOR_COUNT] = { (LPCWSTR)IDC_ARROW, (LPCWSTR)IDC_HAND, (LPCWSTR)IDC_IBEAM, (LPCWSTR)IDC_SIZEWE,
                                      (LPCWSTR)IDC_SIZENS, (LPCWSTR)IDC_SIZEALL, (LPCWSTR)IDC_NO };
    for (int i = 0; i < CUI_CURSOR_COUNT; i++) w->cursors[i] = LoadCursorW(NULL, ids[i]);
    /* 标题栏的明暗与客户区一致：这一步之后 app->ui->mode 变化时都会由
     * cui__plat_sync_theme 跟上（见 cui__app_render）。 */
    cui__plat_sync_theme(app);
    cui_platform_iface pi;
    memset(&pi, 0, sizeof pi);
    pi.user = app;
    pi.set_clipboard = cui__win32_set_clip;
    pi.get_clipboard = cui__win32_get_clip;
    pi.set_cursor = cui__win32_set_cursor;
    pi.set_text_input_rect = cui__win32_text_input_rect;
    cui_set_platform(app->ui, &pi);
    app->sw_surface = cui__win32_sw_surface;
    return true;
}

void cui__plat_show(cui_app *app) {
    cui__win32 *w = cui__w(app);
    const cui_window_placement *pl = app->desc.placement;
    bool maximized = pl && pl->state == CUI_WINDOW_MAXIMIZED;
    if (app->desc.fullscreen) {
        cui__plat_set_fullscreen(app, true);
        if (maximized) {   /* 仍隐藏：下层窗口此前并非最大化 */
            w->full.saved.state = CUI_WINDOW_MAXIMIZED;
            w->full.placement.showCmd = SW_SHOWMAXIMIZED;
        }
        ShowWindow(w->hwnd, SW_SHOW);
    } else {
        ShowWindow(w->hwnd, maximized ? SW_SHOWMAXIMIZED : SW_SHOWDEFAULT);
    }
    UpdateWindow(w->hwnd);
}

void cui__plat_shutdown(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (!w) return;
    if (w->glrc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(w->glrc); }
    cui__win32_alpha_free(w);
    if (w->hdc) ReleaseDC(w->hwnd, w->hdc);
    if (w->timer) CloseHandle(w->timer);
    SetWindowLongPtrW(w->hwnd, GWLP_USERDATA, 0);   /* 不再有发往应用的消息 */
    DestroyWindow(w->hwnd);
    free(w);
    app->plat = NULL;
}

void *cui__plat_gl_proc(const char *name) {
    void *p = (void *)wglGetProcAddress(name);
    if (p == NULL || p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1) {
        if (!cui__opengl32) cui__opengl32 = LoadLibraryW(L"opengl32.dll");
        p = cui__opengl32 ? (void *)GetProcAddress(cui__opengl32, name) : NULL;
    }
    return p;
}

bool cui__plat_gl_create(cui_app *app, bool vsync) {
    cui__win32 *w = cui__w(app);
    PIXELFORMATDESCRIPTOR pfd;
    memset(&pfd, 0, sizeof pfd);
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cAlphaBits = 8;
    pfd.iLayerType = PFD_MAIN_PLANE;
    int pf = ChoosePixelFormat(w->hdc, &pfd);
    if (!pf || !SetPixelFormat(w->hdc, pf, &pfd)) return false;
    HGLRC legacy = wglCreateContext(w->hdc);
    if (!legacy) return false;
    wglMakeCurrent(w->hdc, legacy);
    PFN_wglCreateContextAttribsARB create = (PFN_wglCreateContextAttribsARB)(void *)wglGetProcAddress("wglCreateContextAttribsARB");
    if (!create) { wglMakeCurrent(NULL, NULL); wglDeleteContext(legacy); return false; }
    int attrs[] = { WGL_CONTEXT_MAJOR_VERSION_ARB_, 3, WGL_CONTEXT_MINOR_VERSION_ARB_, 3,
                    WGL_CONTEXT_PROFILE_MASK_ARB_, WGL_CONTEXT_CORE_PROFILE_BIT_ARB_, 0 };
    HGLRC ctx = create(w->hdc, NULL, attrs);
    wglMakeCurrent(NULL, NULL);
    wglDeleteContext(legacy);
    if (!ctx) return false;
    if (!wglMakeCurrent(w->hdc, ctx)) { wglDeleteContext(ctx); return false; }
    w->glrc = ctx;
    PFN_wglSwapIntervalEXT swap = (PFN_wglSwapIntervalEXT)(void *)wglGetProcAddress("wglSwapIntervalEXT");
    if (swap) swap(vsync ? 1 : 0);
    w->set_swap_interval = swap;
    w->vsync = vsync;
    return true;
}

void cui__plat_gl_swap(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (w->swap_fast && cui__plat_now() >= w->transition_until) {   /* 窗口动画已结束 */
        w->set_swap_interval(1);
        w->swap_fast = false;
        app->present_fast = false;
        cui_request_redraw(app->ui);
    }
    SwapBuffers(w->hdc);
}

/* 创建/复用与窗口同尺寸的自上而下 32bpp DIB section。尺寸不变时直接复用。 */
static bool cui__win32_alpha_dib(cui_app *app, int width, int height) {
    cui__win32 *w = cui__w(app);
    if (!w || !w->hdc || width <= 0 || height <= 0) return false;
    if (w->alpha_dc && w->alpha_width == width && w->alpha_height == height) return true;
    if (w->alpha_dc) {
        if (w->alpha_oldbmp) SelectObject(w->alpha_dc, w->alpha_oldbmp);
        DeleteDC(w->alpha_dc); w->alpha_dc = NULL; w->alpha_oldbmp = NULL;
    }
    if (w->alpha_bmp) { DeleteObject(w->alpha_bmp); w->alpha_bmp = NULL; }
    w->alpha_bits = NULL; w->alpha_width = w->alpha_height = 0;
    BITMAPINFO bmi;
    memset(&bmi, 0, sizeof bmi);
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height;   /* 自上而下 */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP bmp = CreateDIBSection(w->hdc, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bmp || !bits) { if (bmp) DeleteObject(bmp); return false; }
    HDC dc = CreateCompatibleDC(w->hdc);
    if (!dc) { DeleteObject(bmp); return false; }
    w->alpha_oldbmp = SelectObject(dc, bmp);
    w->alpha_dc = dc; w->alpha_bmp = bmp; w->alpha_bits = (uint8_t *)bits;
    w->alpha_width = width; w->alpha_height = height;
    return true;
}

static void cui__win32_alpha_free(cui__win32 *w) {
    if (w->alpha_dc) {
        if (w->alpha_oldbmp) SelectObject(w->alpha_dc, w->alpha_oldbmp);
        DeleteDC(w->alpha_dc); w->alpha_dc = NULL; w->alpha_oldbmp = NULL;
    }
    if (w->alpha_bmp) { DeleteObject(w->alpha_bmp); w->alpha_bmp = NULL; }
    w->alpha_bits = NULL; w->alpha_width = w->alpha_height = 0;
}

/* 零拷贝软件表面：仅在不透明软件渲染（无 GL/GPU）时交出 DIB，让渲染器直接画进去。 */
static void *cui__win32_sw_surface(cui_app *app, int width, int height, int *stride) {
    cui__win32 *w = cui__w(app);
    if (!w || !app->software || app->gl || app->gpu || width <= 0 || height <= 0) return NULL;
    if (!cui__win32_alpha_dib(app, width, height)) return NULL;
    if (stride) *stride = width * 4;
    return w->alpha_bits;
}

void cui__plat_present(cui_app *app, const void *bgra, int width, int height, int stride) {
    cui__win32 *w = cui__w(app);
    if (cui__win32_alpha_dib(app, width, height)) {
        if (bgra != w->alpha_bits) {
            const uint8_t *src = (const uint8_t *)bgra;
            uint8_t *dst = w->alpha_bits;
            for (int y = 0; y < height; y++)
                memcpy(dst + (size_t)y * (size_t)width * 4, src + (size_t)y * (size_t)stride, (size_t)width * 4);
        }
        BitBlt(w->hdc, 0, 0, width, height, w->alpha_dc, 0, 0, SRCCOPY);
        GdiFlush();   /* GDI 可能批处理拷贝；下一帧会直接写 alpha_bits */
        return;
    }
    BITMAPINFO *bmi = &w->bmi;
    memset(bmi, 0, sizeof *bmi);
    bmi->bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi->bmiHeader.biWidth = stride / 4;
    bmi->bmiHeader.biHeight = -height;   /* 自上而下 */
    bmi->bmiHeader.biPlanes = 1;
    bmi->bmiHeader.biBitCount = 32;
    bmi->bmiHeader.biCompression = BI_RGB;
    SetDIBitsToDevice(w->hdc, 0, 0, (DWORD)width, (DWORD)height, 0, 0, 0, (UINT)height, bgra, bmi, DIB_RGB_COLORS);
}

void cui__plat_metrics(cui_app *app, float *wpt, float *hpt, float *scale, int *fb_w, int *fb_h) {
    cui__win32 *w = cui__w(app);
    *scale = w->scale;
    *fb_w = w->width; *fb_h = w->height;
    *wpt = (float)w->width / w->scale;
    *hpt = (float)w->height / w->scale;
}

void cui__plat_set_title(cui_app *app, const char *title) {
    WCHAR buf[512];
    MultiByteToWideChar(CP_UTF8, 0, title, -1, buf, 512);
    SetWindowTextW(cui__w(app)->hwnd, buf);
}

void cui__plat_set_size(cui_app *app, int width, int height) {
    cui__win32 *w = cui__w(app);
    RECT r = { 0, 0, (LONG)(width * w->scale), (LONG)(height * w->scale) };
    AdjustWindowRectEx(&r, (DWORD)GetWindowLongW(w->hwnd, GWL_STYLE), FALSE, 0);
    SetWindowPos(w->hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
}

void *cui__plat_native(cui_app *app) { return cui__w(app)->hwnd; }

/* 任意线程叫醒事件循环：投递一条 WM_NULL。
 * MsgWaitForMultipleObjectsEx 的掩码里有 QS_POSTMESSAGE，消息一到等待就返回，
 * cui_app_frame 随即开始新的一帧；WM_NULL 本身在消息循环里什么都不做。
 * PostMessage 对已销毁的窗口只会失败，不会崩，所以不需要额外同步。 */
void cui__plat_wake(cui_app *app) {
    if (!app) return;
    cui__win32 *w = cui__w(app);
    if (w && w->hwnd) PostMessageW(w->hwnd, WM_NULL, 0, 0);
}

void cui__plat_wait(cui_app *app, double timeout) {
    if (timeout != 0) {
        /* QS_ALLINPUT 去掉 QS_RAWINPUT：CUI 不注册原始输入，而 Wine 会保留该位，
         * 导致每次等待都立即返回 */
        DWORD mask = QS_KEY | QS_MOUSE | QS_POSTMESSAGE | QS_TIMER | QS_PAINT | QS_SENDMESSAGE | QS_HOTKEY | QS_ALLPOSTMESSAGE;
        cui__win32 *w = cui__w(app);
        if (timeout > 0 && !w->timer) {
            /* 普通的定时等待会向上取整到 15.6 ms 的系统时钟节拍，使 60 Hz 的节
             * 奏变成 30 至 50 */
            PFN_CreateWaitableTimerExW cwt = (PFN_CreateWaitableTimerExW)(void *)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "CreateWaitableTimerExW");
            if (cwt) w->timer = cwt(NULL, NULL, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
            if (!w->timer) w->timer = CreateWaitableTimerW(NULL, TRUE, NULL);
        }
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(timeout * 1e7);   /* 相对时间，单位 100 ns */
        if (timeout > 0 && w->timer && SetWaitableTimer(w->timer, &due, 0, NULL, NULL, FALSE))
            MsgWaitForMultipleObjectsEx(1, &w->timer, INFINITE, mask, MWMO_INPUTAVAILABLE);
        else
            MsgWaitForMultipleObjectsEx(0, NULL, timeout < 0 ? INFINITE : (DWORD)(timeout * 1000.0 + 0.5), mask, MWMO_INPUTAVAILABLE);
    }
    MSG msg;
    while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) { app->running = false; break; }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

bool cui__plat_present_part(cui_app *app, const void *bgra, int width, int height, int stride, int x, int y, int pw, int ph) {
    cui__win32 *w = cui__w(app);
    if (!w) return false;
    if (x < 0) { pw += x; x = 0; }
    if (y < 0) { ph += y; y = 0; }
    if (x + pw > width) pw = width - x;
    if (y + ph > height) ph = height - y;
    if (pw <= 0 || ph <= 0) return true;
    if (!w->alpha_dc || !w->alpha_bits || w->alpha_width != width || w->alpha_height != height) return false;
    if (bgra != w->alpha_bits) {
        const uint8_t *src = (const uint8_t *)bgra;
        uint8_t *dst = w->alpha_bits;
        size_t row_bytes = (size_t)pw * 4;
        size_t dst_stride = (size_t)width * 4;
        for (int r = 0; r < ph; r++) {
            size_t sy = (size_t)(y + r);
            memcpy(dst + sy * dst_stride + (size_t)x * 4, src + sy * (size_t)stride + (size_t)x * 4, row_bytes);
        }
    }
    BitBlt(w->hdc, x, y, pw, ph, w->alpha_dc, x, y, SRCCOPY);
    GdiFlush();   /* 同 cui__plat_present：下一帧直接写 alpha_bits */
    return true;
}

double cui__plat_refresh_hz(cui_app *app) {
    return GetDeviceCaps(cui__w(app)->hdc, VREFRESH);   /* 0 或 1 表示硬件默认值：未知 */
}

void cui__plat_gl_release(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (w->glrc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(w->glrc); w->glrc = NULL; }
}

void cui__plat_maximize(cui_app *app) {
    cui__win32 *w = cui__w(app);
    if (w && w->hwnd) { cui__win32_transition(app); ShowWindow(w->hwnd, SW_SHOWMAXIMIZED); }
}

void cui__plat_minimize(cui_app *app) { cui__win32_transition(app); ShowWindow(cui__w(app)->hwnd, SW_MINIMIZE); }
void cui__plat_restore(cui_app *app) { cui__win32_transition(app); ShowWindow(cui__w(app)->hwnd, SW_RESTORE); }

cui_window_state cui__plat_window_state(cui_app *app) {
    HWND hwnd = cui__w(app)->hwnd;
    return IsIconic(hwnd) ? CUI_WINDOW_MINIMIZED : IsZoomed(hwnd) ? CUI_WINDOW_MAXIMIZED : CUI_WINDOW_NORMAL;
}

/* 窗口位置使用工作区坐标：屏幕坐标减去窗口所在显示器顶部和左侧的任务栏。这里是
 * 某台显示器的该偏移量。 */
static POINT cui__win32_work_offset(HMONITOR monitor) {
    POINT o = { 0, 0 };
    MONITORINFO mi;
    mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(monitor, &mi)) {
        o.x = mi.rcWork.left - mi.rcMonitor.left;
        o.y = mi.rcWork.top - mi.rcMonitor.top;
    }
    return o;
}

typedef struct cui__win32_workspace_search {
    RECT workspace;     /* 工作区坐标中的矩形 */
    POINT offset;
    bool found;
} cui__win32_workspace_search;

/* 取工作区矩形用该显示器自身偏移量换算后落到的显示器：无法直接从工作区坐标读出
 * 所属显示器。 */
static BOOL CALLBACK cui__win32_workspace_monitor(HMONITOR monitor, HDC dc, LPRECT bounds, LPARAM data) {
    (void)dc; (void)bounds;
    cui__win32_workspace_search *search = (cui__win32_workspace_search *)data;
    POINT o = cui__win32_work_offset(monitor);
    RECT screen = search->workspace;
    OffsetRect(&screen, o.x, o.y);
    if (MonitorFromRect(&screen, MONITOR_DEFAULTTONEAREST) != monitor) return TRUE;
    search->offset = o;
    search->found = true;
    return FALSE;
}

/* 工作区坐标中的矩形从工作区坐标转到屏幕坐标的偏移量。 */
static POINT cui__win32_workspace_offset(const RECT *workspace) {
    cui__win32_workspace_search search;
    memset(&search, 0, sizeof search);
    search.workspace = *workspace;
    EnumDisplayMonitors(NULL, NULL, cui__win32_workspace_monitor, (LPARAM)&search);
    return search.found ? search.offset : cui__win32_work_offset(MonitorFromRect(workspace, MONITOR_DEFAULTTONEAREST));
}

void cui__plat_set_position(cui_app *app, int x, int y) {
    HWND hwnd = cui__w(app)->hwnd;
    RECT f = cui__win32_frame(hwnd);
    if (!IsIconic(hwnd) && !IsZoomed(hwnd)) {
        SetWindowPos(hwnd, NULL, x + f.left, y + f.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        return;
    }
    /* 移动正常矩形：窗口保持其状态，还原时移到该处 */
    WINDOWPLACEMENT wp;
    wp.length = sizeof wp;
    if (!GetWindowPlacement(hwnd, &wp)) return;
    RECT r = wp.rcNormalPosition;
    RECT moved = { x + f.left, y + f.top, x + f.left + (r.right - r.left), y + f.top + (r.bottom - r.top) };
    POINT o = cui__win32_work_offset(MonitorFromRect(&moved, MONITOR_DEFAULTTONEAREST));
    OffsetRect(&moved, -o.x, -o.y);
    wp.rcNormalPosition = moved;
    wp.showCmd = IsIconic(hwnd) ? SW_SHOWMINNOACTIVE : SW_SHOWMAXIMIZED;
    SetWindowPlacement(hwnd, &wp);
}

/* 把窗口铺满其所在显示器的整个 monitor 矩形。 */
static void cui__win32_cover_monitor(HWND hwnd) {
    MONITORINFO mi = { .cbSize = sizeof mi };
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
    RECT r = mi.rcMonitor;
    SetWindowPos(hwnd, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
}

/* 全屏 = 无边框且铺满 monitor；Windows 会把任务栏留在其后。显示器模式不变。
 * 去掉的样式含 WS_MAXIMIZE：否则最大化窗口会被重新_fit_到工作区。系统菜单与最小化框保留（任务栏）。 */
#define CUI__WIN32_FRAME_STYLE ((LONG_PTR)(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX))

void cui__plat_set_fullscreen(cui_app *app, bool on) {
    cui__win32 *w = cui__w(app);
    HWND hwnd = w->hwnd;
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if (on) {
        WINDOWPLACEMENT placement = { .length = sizeof placement };
        if (!GetWindowPlacement(hwnd, &placement)) return;
        cui__plat_placement(app, &w->full.saved);
        placement.flags = 0;
        placement.showCmd = IsZoomed(hwnd) ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        w->full.placement = placement;
        w->full.style = style;
        w->full.on = true;   /* 下面的消息处理据此判断 */
        cui__win32_transition(app);
        SetWindowLongPtrW(hwnd, GWL_STYLE, style & ~(CUI__WIN32_FRAME_STYLE | (LONG_PTR)WS_MAXIMIZE));
        cui__win32_cover_monitor(hwnd);
    } else {
        w->full.on = false;
        w->full.leaving = true;
        cui__win32_transition(app);
        SetWindowLongPtrW(hwnd, GWL_STYLE, (style & ~CUI__WIN32_FRAME_STYLE) | (w->full.style & CUI__WIN32_FRAME_STYLE));
        if (!IsWindowVisible(hwnd)) w->full.placement.showCmd = SW_HIDE;
        SetWindowPlacement(hwnd, &w->full.placement);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        w->full.leaving = false;
    }
    app->force_present = true;
    cui_request_redraw(app->ui);
}

bool cui__plat_is_fullscreen(cui_app *app) { return cui__w(app)->full.on; }

void cui__plat_placement(cui_app *app, cui_window_placement *out) {
    cui__win32 *w = cui__w(app);
    if (w->full.on) { *out = w->full.saved; return; }
    /* 正常矩形，它还能在一次贴靠到半屏后保留下来，正如 Windows 自身的窗口所记录
     * 的那样 */
    WINDOWPLACEMENT wp;
    wp.length = sizeof wp;
    if (!GetWindowPlacement(w->hwnd, &wp)) return;
    RECT r = wp.rcNormalPosition, f = cui__win32_frame(w->hwnd);
    POINT o = cui__win32_workspace_offset(&r);
    out->x = r.left + o.x - f.left;
    out->y = r.top + o.y - f.top;
    out->width = (int)((float)(r.right - r.left - (f.right - f.left)) / w->scale + 0.5f);
    out->height = (int)((float)(r.bottom - r.top - (f.bottom - f.top)) / w->scale + 0.5f);
    out->has_position = true;
    bool maximized = IsZoomed(w->hwnd) || (IsIconic(w->hwnd) && (wp.flags & WPF_RESTORETOMAXIMIZED));
    out->state = maximized ? CUI_WINDOW_MAXIMIZED : CUI_WINDOW_NORMAL;
}
