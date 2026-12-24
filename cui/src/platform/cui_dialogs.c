/* 原生文件对话框与打开 URL，由同一操作系统上的各后端共享：Win32 通用对话框、
 * macOS 上的 AppleScript，以及 Linux 与 BSD 上的 zenity 或 kdialog。Android
 * （后端无对话框、无 URL）与 iOS（由各自的 delegate 提供两者）在后端文件中定
 * 义这些。 */
#include "cui_platform.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

#if defined(__ANDROID__) || TARGET_OS_IPHONE
/* 两个函数都在 android / ios 后端中 */
#elif defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <wchar.h>

/* UTF-8 转 UTF-16；始终以终止符结尾，失败时为空。 */
static bool cui__to_wide(const char *s, WCHAR *out, int cap) {
    if (cap <= 0) return false;
    int n = MultiByteToWideChar(CP_UTF8, 0, s ? s : "", -1, out, cap);
    if (n <= 0) { out[0] = 0; return false; }
    out[cap - 1] = 0;
    return true;
}

/* 在 *n 处追加一个以 NUL 结尾的 UTF-16 字符串；放不下时返回 false。 */
static bool cui__w_append(WCHAR *buf, int cap, int *n, const char *s) {
    if (*n >= cap) return false;
    int k = MultiByteToWideChar(CP_UTF8, 0, s, -1, buf + *n, cap - *n);
    if (k <= 0) return false;
    *n += k;
    return true;
}

typedef struct {
    HWND owner;
    const WCHAR *title;
    WCHAR *path;
} cui__folder_dialog;

/* 选择文件系统路径时返回 S_OK，取消时返回 S_FALSE，否则返回 COM 失败码。
 * 用资源管理器风格的 IFileOpenDialog（FOS_PICKFOLDERS），带地址栏、新建文件夹
 * 和文件名输入框——用户可以直接把完整目录路径粘贴到文件名框或地址栏里回车选择，
 * 不再用老的 SHBrowseForFolder 目录树（没有路径编辑框，粘贴路径很不方便）。 */
static DWORD WINAPI cui__browse_folder(void *data) {
    cui__folder_dialog *dialog = data;
    HRESULT com = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(com)) return (DWORD)com;

    BOOL selected = FALSE;
    IFileOpenDialog *dlg = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IFileOpenDialog, (void **)&dlg);
    if (SUCCEEDED(hr) && dlg) {
        DWORD opts = 0;
        if (SUCCEEDED(dlg->lpVtbl->GetOptions(dlg, &opts))) {
            opts |= FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST | FOS_NOCHANGEDIR;
            /* 文件名框留出来给用户粘贴/输入路径（不加 FOS_NO... 限制） */
            dlg->lpVtbl->SetOptions(dlg, opts);
        }
        if (dialog->title && dialog->title[0])
            dlg->lpVtbl->SetTitle(dlg, dialog->title);
        hr = dlg->lpVtbl->Show(dlg, dialog->owner);
        if (SUCCEEDED(hr)) {
            IShellItem *item = NULL;
            if (SUCCEEDED(dlg->lpVtbl->GetResult(dlg, &item)) && item) {
                PWSTR path = NULL;
                if (SUCCEEDED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &path)) && path) {
                    wcsncpy(dialog->path, path, MAX_PATH * 4 - 1);
                    dialog->path[MAX_PATH * 4 - 1] = 0;
                    selected = TRUE;
                    CoTaskMemFree(path);
                }
                item->lpVtbl->Release(item);
            }
        }
        dlg->lpVtbl->Release(dlg);
    }
    CoUninitialize();
    return selected ? S_OK : S_FALSE;
}

/* 模态调用期间 Shell 会向所有者发送同步消息。
 * 分发这些消息时不消耗已排队的输入，也不运行应用的定时器。 */
static bool cui__choose_folder(HWND owner, const WCHAR *title, WCHAR *path) {
    cui__folder_dialog dialog = { owner, title, path };
    DWORD result = cui__browse_folder(&dialog);
    if (result != (DWORD)RPC_E_CHANGED_MODE) return result == S_OK;
    HANDLE thread = CreateThread(NULL, 0, cui__browse_folder, &dialog, 0, NULL);
    if (!thread) return false;
    while (MsgWaitForMultipleObjects(1, &thread, FALSE, INFINITE, QS_SENDMESSAGE) == WAIT_OBJECT_0 + 1) {
        MSG message;
        PeekMessageW(&message, NULL, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
    }
    WaitForSingleObject(thread, INFINITE);
    BOOL finished = GetExitCodeThread(thread, &result);
    CloseHandle(thread);
    return finished && result == S_OK;
}

bool cui__plat_file_dialog(cui_app *app, const cui_file_dialog_opts *o, char *out, size_t cap) {
    (void)app;
    HWND owner = GetActiveWindow();
    WCHAR title[256];
    cui__to_wide(o->title ? o->title : (o->kind == CUI_FILE_SAVE ? "Save" : "Open"), title, 256);
    WCHAR path[MAX_PATH * 4] = { 0 };
    if (o->kind == CUI_FILE_FOLDER) {
        if (!cui__choose_folder(owner, title, path)) return false;
    } else {
        /* filter: "Images\0*.png;*.jpg\0All files\0*.*\0\0" */
        WCHAR filter[512];
        int n = 0;
        bool fit = true;
        if (o->filter && *o->filter) {
            char spec[400];
            size_t k = 0;
            for (const char *p = o->filter; *p && k + 8 < sizeof spec;) {
                const char *e = strchr(p, ';');
                size_t l = e ? (size_t)(e - p) : strlen(p);
                k += (size_t)snprintf(spec + k, sizeof spec - k, "%s*.%.*s", k ? ";" : "", (int)l, p);
                p = e ? e + 1 : p + l;
            }
            fit = cui__w_append(filter, 511, &n, o->filter_name ? o->filter_name : "Files") && cui__w_append(filter, 511, &n, spec);
        }
        if (!fit) n = 0;
        if (!cui__w_append(filter, 511, &n, "All files") || !cui__w_append(filter, 511, &n, "*.*")) n = 0;
        filter[n] = 0;   /* 列表以空字符串结尾 */
        if (o->default_name) cui__to_wide(o->default_name, path, MAX_PATH * 4);
        OPENFILENAMEW ofn;
        memset(&ofn, 0, sizeof ofn);
        ofn.lStructSize = sizeof ofn;
        ofn.hwndOwner = owner;
        ofn.lpstrFilter = filter;
        ofn.lpstrFile = path;
        ofn.nMaxFile = MAX_PATH * 4;
        ofn.lpstrTitle = title;
        ofn.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | (o->kind == CUI_FILE_SAVE ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
        WCHAR directory[MAX_PATH * 4];
        if (o->kind == CUI_FILE_SAVE) {
            ofn.Flags |= OFN_NOTESTFILECREATE;
            if (wcspbrk(path, L"\\/")) {
                WCHAR *name = NULL;
                DWORD length = GetFullPathNameW(path, MAX_PATH * 4, directory, &name);
                if (length && length < MAX_PATH * 4) {
                    if (name) {
                        wmemcpy(path, name, wcslen(name) + 1);
                        *name = 0;
                    } else {
                        path[0] = 0;
                    }
                    ofn.lpstrInitialDir = directory;
                }
            }
        }
        /* OFN_NOCHANGEDIR 对 GetOpenFileName 无效，而在 lpstrInitialDir 中打开
         * 的保存对话框返回时当前目录可能就在那里。 */
        WCHAR cwd[MAX_PATH * 4];
        DWORD cwd_len = GetCurrentDirectoryW(MAX_PATH * 4, cwd);
        BOOL ok = o->kind == CUI_FILE_SAVE ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
        if (cwd_len && cwd_len < MAX_PATH * 4) SetCurrentDirectoryW(cwd);
        if (!ok) return false;
    }
    return WideCharToMultiByte(CP_UTF8, 0, path, -1, out, (int)cap, NULL, NULL) > 0;
}

bool cui__plat_open_url(const char *url) {
    WCHAR w[4096];
    if (!cui__to_wide(url, w, 4096)) return false;
    return (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) > 32;
}

#else
#include <errno.h>
#include <sys/wait.h>
#include <unistd.h>

static void cui__shell_quote(char *dst, size_t cap, const char *src) {
    size_t o = 0;
    if (o + 1 < cap) dst[o++] = '\'';
    for (const char *p = src ? src : ""; *p && o + 5 < cap; p++) {
        if (*p == '\'') { dst[o++] = '\''; dst[o++] = '\\'; dst[o++] = '\''; dst[o++] = '\''; }
        else dst[o++] = *p;
    }
    if (o + 1 < cap) dst[o++] = '\'';
    dst[o] = 0;
}

/* 运行命令并读取其输出的第一行（去掉换行符）。 */
static bool cui__run_line(const char *cmd, char *out, size_t cap) {
    FILE *f = popen(cmd, "r");
    if (!f) return false;
    if (!fgets(out, (int)cap, f)) out[0] = 0;
    int status = pclose(f);
    size_t n = strlen(out);
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r')) out[--n] = 0;
    return status == 0 && n > 0;
}

/* 启动程序而不等待它，也不留下僵尸进程：
 * 中间子进程立即退出，孙进程被重新托管。 */
static bool cui__spawn_detached(const char *prog, const char *arg) {
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        pid_t g = fork();
        if (g == 0) { execlp(prog, prog, arg, (char *)NULL); _exit(127); }
        _exit(g < 0 ? 1 : 0);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) { if (errno != EINTR) return false; }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

#if !defined(__APPLE__)
/* 1 表示存在，0 表示缺失，-1 表示未知；每个工具只查找一次。 */
static bool cui__have(const char *tool) {
    static int zenity = -1, kdialog = -1, xdg = -1;
    int *slot = strcmp(tool, "zenity") == 0 ? &zenity : strcmp(tool, "kdialog") == 0 ? &kdialog : &xdg;
    if (*slot < 0) {
        char cmd[256];
        snprintf(cmd, sizeof cmd, "command -v %s >/dev/null 2>&1", tool);
        *slot = system(cmd) == 0;
    }
    return *slot == 1;
}
#endif


#if defined(__APPLE__) && !TARGET_OS_IPHONE
static void cui__applescript_quote(char *dst, size_t cap, const char *src) {
    size_t o = 0;
    for (const char *p = src ? src : ""; *p && o + 3 < cap; p++) {
        if (*p == '"' || *p == '\\') dst[o++] = '\\';
        dst[o++] = *p;
    }
    dst[o] = 0;
}

static bool cui__posix_file_dialog(const cui_file_dialog_opts *o, char *out, size_t cap) {
    char title[300], name[300], script[1400], quoted[1600], cmd[1800];
    cui__applescript_quote(title, sizeof title, o->title ? o->title : (o->kind == CUI_FILE_SAVE ? "Save" : "Open"));
    cui__applescript_quote(name, sizeof name, o->default_name ? o->default_name : "Untitled");
    if (o->kind == CUI_FILE_FOLDER) snprintf(script, sizeof script, "POSIX path of (choose folder with prompt \"%s\")", title);
    else if (o->kind == CUI_FILE_SAVE) snprintf(script, sizeof script, "POSIX path of (choose file name with prompt \"%s\" default name \"%s\")", title, name);
    else {
        char types[300] = "";
        if (o->filter && *o->filter) {
            size_t k = (size_t)snprintf(types, sizeof types, " of type {");
            for (const char *p = o->filter; *p;) {
                const char *e = strchr(p, ';');
                size_t l = e ? (size_t)(e - p) : strlen(p);
                /* 分隔符、带引号的名称、右花括号与终止符都必须放得下 */
                size_t need = (p == o->filter ? 0 : 2) + 1 + l + 1 + 1 + 1;
                if (k + need > sizeof types) { types[0] = 0; break; }   /* 宁可省略过滤器，也不发送损坏的脚本 */
                k += (size_t)snprintf(types + k, sizeof types - k, "%s\"%.*s\"", p == o->filter ? "" : ", ", (int)l, p);
                p = e ? e + 1 : p + l;
            }
            if (types[0]) snprintf(types + k, sizeof types - k, "}");
        }
        snprintf(script, sizeof script, "POSIX path of (choose file with prompt \"%s\"%s)", title, types);
    }
    cui__shell_quote(quoted, sizeof quoted, script);
    snprintf(cmd, sizeof cmd, "osascript -e %s 2>/dev/null", quoted);
    return cui__run_line(cmd, out, cap);
}

bool cui__plat_open_url(const char *url) { return cui__spawn_detached("open", url); }
#else
static bool cui__posix_file_dialog(const cui_file_dialog_opts *o, char *out, size_t cap) {
    char cmd[2048], title[300], name[600], filter[400];
    cui__shell_quote(title, sizeof title, o->title ? o->title : (o->kind == CUI_FILE_SAVE ? "Save" : "Open"));
    cui__shell_quote(name, sizeof name, o->default_name ? o->default_name : "");
    filter[0] = 0;
    if (cui__have("zenity")) {
        size_t n = (size_t)snprintf(cmd, sizeof cmd, "zenity --file-selection --title=%s", title);
        if (o->kind == CUI_FILE_SAVE) n += (size_t)snprintf(cmd + n, sizeof cmd - n, " --save --confirm-overwrite");
        if (o->kind == CUI_FILE_FOLDER) n += (size_t)snprintf(cmd + n, sizeof cmd - n, " --directory");
        if (o->kind == CUI_FILE_SAVE && o->default_name) n += (size_t)snprintf(cmd + n, sizeof cmd - n, " --filename=%s", name);
        if (o->filter && *o->filter && o->kind != CUI_FILE_FOLDER) {
            char spec[360];
            size_t k = (size_t)snprintf(spec, sizeof spec, "%s |", o->filter_name ? o->filter_name : "Files");
            for (const char *p = o->filter; *p && k + 8 < sizeof spec;) {
                const char *e = strchr(p, ';');
                size_t l = e ? (size_t)(e - p) : strlen(p);
                k += (size_t)snprintf(spec + k, sizeof spec - k, " *.%.*s", (int)l, p);
                p = e ? e + 1 : p + l;
            }
            cui__shell_quote(filter, sizeof filter, spec);
            n += (size_t)snprintf(cmd + n, sizeof cmd - n, " --file-filter=%s", filter);
        }
        snprintf(cmd + n, sizeof cmd - n, " 2>/dev/null");
    } else if (cui__have("kdialog")) {
        const char *mode = o->kind == CUI_FILE_SAVE ? "--getsavefilename" : o->kind == CUI_FILE_FOLDER ? "--getexistingdirectory" : "--getopenfilename";
        char spec[360] = "";
        if (o->filter && *o->filter && o->kind != CUI_FILE_FOLDER) {
            size_t k = 0;
            for (const char *p = o->filter; *p && k + 8 < sizeof spec;) {
                const char *e = strchr(p, ';');
                size_t l = e ? (size_t)(e - p) : strlen(p);
                k += (size_t)snprintf(spec + k, sizeof spec - k, "%s*.%.*s", k ? " " : "", (int)l, p);
                p = e ? e + 1 : p + l;
            }
            if (k >= sizeof spec) k = sizeof spec - 1;   /* snprintf 返回它想要的长度，该长度可能超出末尾 */
            snprintf(spec + k, sizeof spec - k, "|%s", o->filter_name ? o->filter_name : "Files");
            cui__shell_quote(filter, sizeof filter, spec);
        }
        snprintf(cmd, sizeof cmd, "kdialog %s %s %s --title %s 2>/dev/null", mode, o->default_name ? name : "'.'", filter, title);
    } else {
        fprintf(stderr, "cui: install zenity or kdialog for file dialogs\n");
        return false;
    }
    return cui__run_line(cmd, out, cap);
}

bool cui__plat_open_url(const char *url) {
    if (!cui__have("xdg-open")) return false;
    return cui__spawn_detached("xdg-open", url);
}

#endif

bool cui__plat_file_dialog(cui_app *app, const cui_file_dialog_opts *o, char *out, size_t cap) {
    (void)app;
    return cui__posix_file_dialog(o, out, cap);
}
#endif
