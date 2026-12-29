#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define COBJMACROS
#define CINTERFACE

#include <windows.h>
#include <bcrypt.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <tlhelp32.h>
#include <winhttp.h>
#include <stdbool.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <zlib.h>

#define COLO_STR2(x) #x
#define COLO_STR(x) COLO_STR2(x)
#ifdef APP_VERSION_RAW
#define APP_VERSION COLO_STR(APP_VERSION_RAW)
#endif
#ifndef APP_VERSION
#define APP_VERSION ""
#endif

#define APP_WNAME L"Colosseum"
#define UNINST_REG_KEY L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\Colosseum"
#define RELEASE_API_URL L"https://api.github.com/repos/pka-human/Colosseum/releases/latest"
#define SFX_MAGIC "COLOSFX1"
#define WM_APP_PROGRESS (WM_APP + 1)
#define WM_APP_FINISHED (WM_APP + 2)
#define WM_APP_META     (WM_APP + 3)
#define TIMER_INTRO     101
#define INTRO_STAGE1_MS 860.0f
#define INTRO_TOTAL_MS  1380.0f

// ---------- Minimal Flat C GDI+ Declarations (no C++ runtime required) ----------

typedef int GpStatus;
typedef uint32_t ARGB;
typedef void GpGraphics;
typedef void GpBrush;
typedef void GpSolidFill;
typedef void GpPen;
typedef void GpPath;

typedef struct {
    UINT32 GdiplusVersion;
    void *DebugEventCallback;
    BOOL SuppressBackgroundThread;
    BOOL SuppressExternalCodecs;
} GdiplusStartupInput;

extern GpStatus __stdcall GdiplusStartup(ULONG_PTR *token, const GdiplusStartupInput *input,
                                         void *output);
extern void __stdcall GdiplusShutdown(ULONG_PTR token);
extern GpStatus __stdcall GdipCreateFromHDC(HDC hdc, GpGraphics **graphics);
extern GpStatus __stdcall GdipDeleteGraphics(GpGraphics *graphics);
extern GpStatus __stdcall GdipSetSmoothingMode(GpGraphics *graphics, int smoothingMode);
extern GpStatus __stdcall GdipCreateSolidFill(ARGB color, GpSolidFill **brush);
extern GpStatus __stdcall GdipDeleteBrush(GpBrush *brush);
extern GpStatus __stdcall GdipCreatePen1(ARGB color, float width, int unit, GpPen **pen);
extern GpStatus __stdcall GdipDeletePen(GpPen *pen);
extern GpStatus __stdcall GdipCreatePath(int fillMode, GpPath **path);
extern GpStatus __stdcall GdipDeletePath(GpPath *path);
extern GpStatus __stdcall GdipAddPathArc(GpPath *path, float x, float y, float w, float h,
                                         float startAngle, float sweepAngle);
extern GpStatus __stdcall GdipAddPathLine(GpPath *path, float x1, float y1, float x2, float y2);
extern GpStatus __stdcall GdipAddPathEllipse(GpPath *path, float x, float y, float w, float h);
extern GpStatus __stdcall GdipClosePathFigure(GpPath *path);
extern GpStatus __stdcall GdipStartPathFigure(GpPath *path);
extern GpStatus __stdcall GdipFillPath(GpGraphics *graphics, GpBrush *brush, GpPath *path);
extern GpStatus __stdcall GdipDrawPath(GpGraphics *graphics, GpPen *pen, GpPath *path);
extern GpStatus __stdcall GdipFillEllipse(GpGraphics *graphics, GpBrush *brush, float x, float y,
                                          float w, float h);
extern GpStatus __stdcall GdipDrawEllipse(GpGraphics *graphics, GpPen *pen, float x, float y,
                                          float w, float h);
extern GpStatus __stdcall GdipSetClipPath(GpGraphics *graphics, GpPath *path, int combineMode);
extern GpStatus __stdcall GdipResetClip(GpGraphics *graphics);
extern GpStatus __stdcall GdipDrawLine(GpGraphics *graphics, GpPen *pen, float x1, float y1,
                                       float x2, float y2);
extern GpStatus __stdcall GdipFillRectangle(GpGraphics *graphics, GpBrush *brush, float x, float y,
                                            float w, float h);
extern GpStatus __stdcall GdipDrawArc(GpGraphics *graphics, GpPen *pen, float x, float y, float w,
                                      float h, float startAngle, float sweepAngle);
extern GpStatus __stdcall GdipSetPenStartCap(GpPen *pen, int startCap);
extern GpStatus __stdcall GdipSetPenEndCap(GpPen *pen, int endCap);

static inline ARGB argb(uint8_t a, uint32_t rgb) {
    return ((ARGB)a << 24) | (rgb & 0x00FFFFFFu);
}

static inline COLORREF rgb_to_cr(uint32_t rgb) {
    return RGB((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
}

// ---------- Vesper Theme Tokens (exact match to web/styles.css) ----------

#define V_INK        0x101010u
#define V_PANEL      0x161616u
#define V_RAISED     0x1F1F1Fu
#define V_BORDER     0x2A2A2Au
#define V_HAIRLINE   0x232323u
#define V_MUTED      0x7E7E7Eu
#define V_TEXT_SOFT  0xC6C6C6u
#define V_TEXT       0xFFFFFFu
#define V_ACCENT     0xFFC799u
#define V_ADDED      0x99FFE4u
#define V_REMOVED    0xFF8080u
#define V_DANGER_BG  0x261717u
#define V_DANGER_HOV 0x351E1Eu
#define V_DANGER_BD  0x4A2626u

// ---------- SFX Trailer & ZIP Structures ----------

#pragma pack(push, 1)
typedef struct {
    char magic[8];
    uint64_t payload_offset;
    uint64_t payload_size;
} SfxFooter;

typedef struct {
    uint32_t sig; // 0x06054b50
    uint16_t disk_num;
    uint16_t cd_disk;
    uint16_t disk_entries;
    uint16_t total_entries;
    uint32_t cd_size;
    uint32_t cd_offset;
    uint16_t comment_len;
} ZipEocd;

typedef struct {
    uint32_t sig; // 0x02014b50
    uint16_t ver_made;
    uint16_t ver_need;
    uint16_t flags;
    uint16_t method;
    uint16_t mod_time;
    uint16_t mod_date;
    uint32_t crc32;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint16_t name_len;
    uint16_t extra_len;
    uint16_t comment_len;
    uint16_t disk_start;
    uint16_t int_attr;
    uint32_t ext_attr;
    uint32_t local_offset;
} ZipCentralHdr;

typedef struct {
    uint32_t sig; // 0x04034b50
    uint16_t ver_need;
    uint16_t flags;
    uint16_t method;
    uint16_t mod_time;
    uint16_t mod_date;
    uint32_t crc32;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint16_t name_len;
    uint16_t extra_len;
} ZipLocalHdr;
#pragma pack(pop)

// ---------- Application State ----------

typedef enum {
    SCREEN_INSTALL = 0,
    SCREEN_MANAGE,
    SCREEN_UNINSTALL,
    SCREEN_PROGRESS,
    SCREEN_DONE
} ScreenMode;

typedef enum {
    OP_NONE = 0,
    OP_INSTALL,
    OP_UPDATE,
    OP_UNINSTALL
} OperationKind;

typedef enum {
    HIT_NONE = 0,
    HIT_BROWSE,
    HIT_TOGGLE_PATH,
    HIT_TOGGLE_STARTMENU,
    HIT_TOGGLE_DESKTOP,
    HIT_TOGGLE_REMOVE_SETTINGS,
    HIT_TOGGLE_LAUNCH,
    HIT_BTN_CANCEL,
    HIT_BTN_PRIMARY,
    HIT_BTN_UNINSTALL,
    HIT_BTN_FINISH
} HitId;

typedef struct {
    HitId id;
    RECT rc;
} HitRegion;

typedef struct {
    HWND hwnd;
    int dpi;
    int win_w;
    int win_h;
    ScreenMode screen;
    OperationKind active_op;
    bool has_payload;
    uint64_t payload_offset;
    uint64_t payload_size;
    wchar_t exe_path[MAX_PATH];

    bool already_installed;
    wchar_t installed_ver[64];
    wchar_t app_ver[64];
    wchar_t install_dir[MAX_PATH];
    wchar_t settings_dir[MAX_PATH];
    wchar_t roaming_settings_dir[MAX_PATH];

    // Online release / override source
    wchar_t override_zip[MAX_PATH];
    wchar_t override_url[1024];
    wchar_t remote_ver[64];
    wchar_t remote_zip_url[1024];
    wchar_t remote_zip_name[256];
    wchar_t remote_sums_url[1024];
    bool remote_checked;
    bool remote_resolved;
    wchar_t remote_err[256];

    // Options
    bool opt_path;
    bool opt_startmenu;
    bool opt_desktop;
    bool opt_remove_settings;
    bool opt_launch_webui;
    bool self_delete;
    bool console_mode;
    bool silent_mode;
    bool verbose_mode;
    bool assume_yes;
    bool con_attached;
    int last_con_pct;

    // Progress & result (guarded by cs)
    CRITICAL_SECTION cs;
    int progress_pct;
    wchar_t progress_text[256];
    bool op_ok;
    wchar_t op_error[512];

    // UI hit regions & hover
    HitRegion hits[16];
    int hit_count;
    HitId hover_hit;

    // Fonts
    HFONT f_title;
    HFONT f_intro_title;
    HFONT f_sub;
    HFONT f_h2;
    HFONT f_body;
    HFONT f_body_bold;
    HFONT f_small;
    HFONT f_mono;
    HFONT f_mono_sm;

    HANDLE probe_thread;

    // Launch animation state
    bool intro_active;
    ULONGLONG intro_start_ms;
    bool layered_active;
} AppState;

static AppState g_app;

static int S(int dip) {
    return MulDiv(dip, g_app.dpi, 96);
}

static bool utf8_to_wide(const char *s, wchar_t *out, int cap) {
    if (!out || cap <= 0) {
        return false;
    }
    out[0] = L'\0';
    if (!s || !*s) {
        return true;
    }
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, out, cap);
    out[cap - 1] = L'\0';
    return n > 0;
}

static bool wfmt(wchar_t *out, size_t cap, const wchar_t *fmt, ...) {
    if (!out || cap == 0) {
        return false;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnwprintf(out, cap, fmt, ap);
    va_end(ap);
    out[cap - 1] = L'\0';
    return n >= 0 && (size_t)n < cap;
}

static bool app_get_ver_snapshot(wchar_t *out, size_t cap, bool *remote_checked_out) {
    EnterCriticalSection(&g_app.cs);
    bool rc = g_app.remote_checked;
    if (out && cap > 0) {
        wcsncpy(out, g_app.app_ver, cap - 1);
        out[cap - 1] = L'\0';
    }
    LeaveCriticalSection(&g_app.cs);
    if (remote_checked_out) {
        *remote_checked_out = rc;
    }
    return out && out[0] != L'\0';
}

// ---------- Filesystem & System Helpers ----------

static bool dir_exists(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

static bool file_exists(const wchar_t *path) {
    DWORD a = GetFileAttributesW(path);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

static bool ensure_dir_recursive(const wchar_t *dir) {
    if (!dir || !*dir) return false;
    if (dir_exists(dir)) return true;
    wchar_t buf[MAX_PATH];
    wcsncpy(buf, dir, MAX_PATH - 1);
    buf[MAX_PATH - 1] = L'\0';
    for (wchar_t *p = buf; *p; p++) {
        if (*p == L'/') *p = L'\\';
    }
    size_t len = wcslen(buf);
    while (len > 3 && buf[len - 1] == L'\\') {
        buf[--len] = L'\0';
    }
    for (wchar_t *p = buf + 3; *p; p++) {
        if (*p == L'\\') {
            *p = L'\0';
            CreateDirectoryW(buf, NULL);
            *p = L'\\';
        }
    }
    return CreateDirectoryW(buf, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}

static bool remove_dir_recursive(const wchar_t *dir) {
    if (!dir || !*dir || !dir_exists(dir)) return true;
    wchar_t pattern[MAX_PATH];
    _snwprintf(pattern, MAX_PATH, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) {
                continue;
            }
            wchar_t child[MAX_PATH];
            _snwprintf(child, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                remove_dir_recursive(child);
            } else {
                SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child);
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(dir, FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(dir) != 0;
}

static uint64_t calc_dir_size_kb(const wchar_t *dir) {
    uint64_t total = 0;
    wchar_t pattern[MAX_PATH];
    _snwprintf(pattern, MAX_PATH, L"%ls\\*", dir);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            wchar_t child[MAX_PATH];
            _snwprintf(child, MAX_PATH, L"%ls\\%ls", dir, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                total += calc_dir_size_kb(child) * 1024ULL;
            } else {
                total += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return total / 1024ULL;
}

static void stop_running_colo_in_dir(const wchar_t *inst_dir) {
    if (!inst_dir || !*inst_dir) return;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe = {.dwSize = sizeof pe};
    size_t dlen = wcslen(inst_dir);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, L"colo.exe") != 0) continue;
            HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE |
                                          SYNCHRONIZE,
                                      FALSE, pe.th32ProcessID);
            if (!proc) continue;
            wchar_t img[MAX_PATH];
            DWORD sz = MAX_PATH;
            if (QueryFullProcessImageNameW(proc, 0, img, &sz)) {
                if (_wcsnicmp(img, inst_dir, dlen) == 0 &&
                    (img[dlen] == L'\\' || img[dlen] == L'/' || img[dlen] == L'\0')) {
                    TerminateProcess(proc, 0);
                    WaitForSingleObject(proc, 1500);
                }
            }
            CloseHandle(proc);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

// ---------- User PATH Registry Helpers (Zero PowerShell Popups) ----------

static void trim_trailing_slash(wchar_t *s) {
    size_t n = wcslen(s);
    while (n > 3 && (s[n - 1] == L'\\' || s[n - 1] == L'/')) {
        s[--n] = L'\0';
    }
}

static bool user_path_modify(const wchar_t *target_dir, bool add) {
    if (!target_dir || !*target_dir) {
        return false;
    }
    HKEY hk = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Environment", 0, NULL, 0, KEY_READ | KEY_WRITE, NULL,
                        &hk, NULL) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = REG_EXPAND_SZ, bytes = 0;
    wchar_t *existing = NULL;
    LONG qrc = RegQueryValueExW(hk, L"Path", NULL, &type, NULL, &bytes);
    if (qrc == ERROR_FILE_NOT_FOUND) {
        type = REG_EXPAND_SZ;
    } else if (qrc == ERROR_SUCCESS && bytes > 0) {
        for (int attempt = 0; attempt < 4; attempt++) {
            size_t wcap = (size_t)bytes / sizeof(wchar_t) + 4;
            wchar_t *buf = (wchar_t *)calloc(wcap, sizeof(wchar_t));
            if (!buf) {
                free(existing);
                RegCloseKey(hk);
                return false;
            }
            DWORD qbytes = (DWORD)((wcap - 1) * sizeof(wchar_t));
            qrc = RegQueryValueExW(hk, L"Path", NULL, &type, (LPBYTE)buf, &qbytes);
            if (qrc == ERROR_SUCCESS) {
                buf[wcap - 1] = L'\0';
                free(existing);
                existing = buf;
                break;
            }
            free(buf);
            if (qrc == ERROR_MORE_DATA && qbytes > bytes) {
                bytes = qbytes;
                continue;
            }
            free(existing);
            RegCloseKey(hk);
            return false;
        }
        if (!existing) {
            RegCloseKey(hk);
            return false;
        }
    } else if (qrc != ERROR_SUCCESS) {
        RegCloseKey(hk);
        return false;
    }

    wchar_t norm_target[MAX_PATH];
    wcsncpy(norm_target, target_dir, MAX_PATH - 1);
    norm_target[MAX_PATH - 1] = L'\0';
    trim_trailing_slash(norm_target);

    size_t out_cap = (existing ? wcslen(existing) : 0) + wcslen(norm_target) + 64;
    wchar_t *out = (wchar_t *)calloc(out_cap, sizeof(wchar_t));
    if (!out) {
        free(existing);
        RegCloseKey(hk);
        return false;
    }
    bool already = false;
    if (existing) {
        wchar_t *ctx = NULL;
        for (wchar_t *tok = wcstok(existing, L";", &ctx); tok; tok = wcstok(NULL, L";", &ctx)) {
            while (*tok == L' ') tok++;
            if (!*tok) continue;
            wchar_t cmp[MAX_PATH];
            wcsncpy(cmp, tok, MAX_PATH - 1);
            cmp[MAX_PATH - 1] = L'\0';
            trim_trailing_slash(cmp);
            if (_wcsicmp(cmp, norm_target) == 0) {
                already = true;
                if (!add) continue; // Remove entry on uninstall!
            }
            if (out[0]) wcscat(out, L";");
            wcscat(out, tok);
        }
    }
    if (add && !already) {
        if (out[0]) wcscat(out, L";");
        wcscat(out, norm_target);
    }

    DWORD write_type = (type == REG_SZ || type == REG_EXPAND_SZ) ? type : REG_EXPAND_SZ;
    LONG rc = RegSetValueExW(hk, L"Path", 0, write_type, (const BYTE *)out,
                             (DWORD)((wcslen(out) + 1) * sizeof(wchar_t)));
    RegCloseKey(hk);
    free(existing);
    free(out);

    if (rc == ERROR_SUCCESS) {
        DWORD_PTR res = 0;
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"Environment",
                            SMTO_ABORTIFHUNG, 1500, &res);
        return true;
    }
    return false;
}

// ---------- COM Shortcut Creator ----------

static bool create_shortcut(const wchar_t *lnk_path, const wchar_t *target_exe,
                            const wchar_t *args, const wchar_t *desc, const wchar_t *icon_path) {
    IShellLinkW *psl = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW,
                                  (void **)&psl);
    if (FAILED(hr) || !psl) return false;
    IShellLinkW_SetPath(psl, target_exe);
    if (args && *args) IShellLinkW_SetArguments(psl, args);
    if (desc && *desc) IShellLinkW_SetDescription(psl, desc);
    if (icon_path && *icon_path) IShellLinkW_SetIconLocation(psl, icon_path, 0);
    wchar_t user_home[MAX_PATH] = {0};
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PROFILE, NULL, 0, user_home)) && user_home[0]) {
        IShellLinkW_SetWorkingDirectory(psl, user_home);
    }

    IPersistFile *ppf = NULL;
    hr = IShellLinkW_QueryInterface(psl, &IID_IPersistFile, (void **)&ppf);
    bool ok = false;
    if (SUCCEEDED(hr) && ppf) {
        ok = SUCCEEDED(IPersistFile_Save(ppf, lnk_path, TRUE));
        IPersistFile_Release(ppf);
    }
    IShellLinkW_Release(psl);
    return ok;
}

static void get_startmenu_dir(wchar_t *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = L'\0';
    wchar_t programs[MAX_PATH] = {0};
    if (!SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_PROGRAMS, NULL, 0, programs)) || !programs[0]) {
        return;
    }
    wfmt(out, (size_t)cap, L"%ls\\Colosseum", programs);
}

static void get_desktop_shortcut_path(wchar_t *out, int cap) {
    if (!out || cap <= 0) return;
    out[0] = L'\0';
    wchar_t desktop[MAX_PATH] = {0};
    if (!SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, desktop)) || !desktop[0]) {
        return;
    }
    wfmt(out, (size_t)cap, L"%ls\\Colosseum Web UI.lnk", desktop);
}

// ---------- SFX Payload Detection & ZIP Extraction ----------

static bool detect_sfx_payload(AppState *st) {
    HANDLE hf = CreateFileW(st->exe_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER fsz = {0};
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart < (LONGLONG)sizeof(SfxFooter)) {
        CloseHandle(hf);
        return false;
    }
    LARGE_INTEGER pos = {.QuadPart = fsz.QuadPart - (LONGLONG)sizeof(SfxFooter)};
    SetFilePointerEx(hf, pos, NULL, FILE_BEGIN);
    SfxFooter foot = {0};
    DWORD got = 0;
    bool ok = ReadFile(hf, &foot, sizeof foot, &got, NULL) && got == sizeof foot &&
              memcmp(foot.magic, SFX_MAGIC, 8) == 0 &&
              foot.payload_offset < (uint64_t)fsz.QuadPart &&
              foot.payload_size > 22 &&
              foot.payload_offset + foot.payload_size + sizeof(SfxFooter) <= (uint64_t)fsz.QuadPart;
    CloseHandle(hf);
    if (ok) {
        st->has_payload = true;
        st->payload_offset = foot.payload_offset;
        st->payload_size = foot.payload_size;
    }
    return ok;
}

static bool con_handle_valid(HANDLE h) {
    return h != NULL && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
}

static void con_init(void) {
    HANDLE ho = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE he = GetStdHandle(STD_ERROR_HANDLE);
    if (!con_handle_valid(ho) && !con_handle_valid(he)) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) {
            g_app.con_attached = true;
        }
    }
}

static void con_write_raw(bool is_err, const wchar_t *text) {
    if (!text || !*text) return;
    HANDLE h = GetStdHandle(is_err ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE);
    if (!con_handle_valid(h)) return;
    DWORD mode = 0;
    DWORD len = (DWORD)wcslen(text);
    if (GetConsoleMode(h, &mode)) {
        DWORD wr = 0;
        WriteConsoleW(h, text, len, &wr, NULL);
    } else {
        int u8len = WideCharToMultiByte(CP_UTF8, 0, text, (int)len, NULL, 0, NULL, NULL);
        if (u8len > 0) {
            char *buf = (char *)malloc((size_t)u8len);
            if (buf) {
                WideCharToMultiByte(CP_UTF8, 0, text, (int)len, buf, u8len, NULL, NULL);
                DWORD wr = 0;
                WriteFile(h, buf, (DWORD)u8len, &wr, NULL);
                free(buf);
            }
        }
    }
}

static void con_printf(bool is_err, const wchar_t *fmt, ...) {
    wchar_t buf[2048];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 2048, fmt, ap);
    va_end(ap);
    buf[2047] = L'\0';
    con_write_raw(is_err, buf);
}

static bool con_confirm_yes(const wchar_t *prompt) {
    con_write_raw(false, prompt);
    HANDLE hi = GetStdHandle(STD_INPUT_HANDLE);
    if (!con_handle_valid(hi)) {
        con_write_raw(false, L"\n");
        return false;
    }
    DWORD mode = 0;
    wchar_t ans[64] = {0};
    if (GetConsoleMode(hi, &mode)) {
        DWORD rd = 0;
        if (!ReadConsoleW(hi, ans, 63, &rd, NULL)) return false;
        ans[rd < 63 ? rd : 63] = L'\0';
    } else {
        char raw[64] = {0};
        DWORD rd = 0;
        if (!ReadFile(hi, raw, 63, &rd, NULL) || rd == 0) return false;
        raw[rd < 63 ? rd : 63] = '\0';
        MultiByteToWideChar(CP_UTF8, 0, raw, -1, ans, 64);
    }
    const wchar_t *p = ans;
    while (*p == L' ' || *p == L'\t') p++;
    return *p == L'y' || *p == L'Y';
}

static void con_print_usage(bool is_uninstaller) {
    const wchar_t *ver = g_app.app_ver[0] ? g_app.app_ver : L"latest";
    if (is_uninstaller) {
        con_printf(false,
                   L"Colosseum Uninstaller (%ls)\n\n"
                   L"Usage:\n"
                   L"  Uninstall.exe [options]\n\n"
                   L"Options:\n"
                   L"  --console, -c          Run uninstall in console mode\n"
                   L"  --silent, --quiet, /S  Unattended uninstall (no GUI/prompts)\n"
                   L"  --verbose, -v          Print step progress during silent uninstall\n"
                   L"  --yes, -y              Skip confirmation prompt in console mode\n"
                   L"  --purge, --remove-settings  Also delete config, providers & sessions\n"
                   L"  --dir <path>, /D=<path>     Override installation directory\n"
                   L"  --version, -V          Print version and exit\n"
                   L"  --help, -h, /?         Show this help and exit\n",
                   ver);
    } else {
        con_printf(false,
                   L"Colosseum Setup (%ls)\n\n"
                   L"Usage:\n"
                   L"  colosseum-setup.exe [options]\n\n"
                   L"Options:\n"
                   L"  --console, -c          Run install/update/uninstall in console mode\n"
                   L"  --silent, --quiet, /S  Unattended mode (no GUI/prompts)\n"
                   L"  --verbose, -v          Print step progress during silent mode\n"
                   L"  --yes, -y              Skip confirmation prompt in console uninstall\n"
                   L"  --install              Force install/update mode\n"
                   L"  --uninstall, -u        Run uninstaller mode\n"
                   L"  --dir <path>, /D=<path>     Set install directory\n"
                   L"  --no-path              Do not add bin directory to User PATH\n"
                   L"  --no-startmenu         Do not create Start Menu shortcuts\n"
                   L"  --desktop              Create Desktop shortcut for Web UI\n"
                   L"  --no-desktop           Do not create Desktop shortcut\n"
                   L"  --purge, --remove-settings  Remove config & sessions on uninstall\n"
                   L"  --launch               Launch Colosseum Web UI after install\n"
                   L"  --zip <path>           Install from a local ZIP archive\n"
                   L"  --url <url>            Download archive from custom URL\n"
                   L"  --version [ver]        Print version (standalone) or override version\n"
                   L"  --help, -h, /?         Show this help and exit\n",
                   ver);
    }
}

static void set_progress(int pct, const wchar_t *msg) {
    EnterCriticalSection(&g_app.cs);
    g_app.progress_pct = pct;
    if (msg) {
        wcsncpy(g_app.progress_text, msg, 255);
        g_app.progress_text[255] = L'\0';
    }
    bool show_con = g_app.console_mode || (g_app.silent_mode && g_app.verbose_mode);
    int prev_pct = g_app.last_con_pct;
    if (show_con) {
        g_app.last_con_pct = pct;
    }
    LeaveCriticalSection(&g_app.cs);
    if (show_con && (pct != prev_pct || pct == 100)) {
        con_printf(false, L"[%3d%%] %ls\n", pct, msg ? msg : L"Working...");
    }
    if (g_app.hwnd) {
        PostMessageW(g_app.hwnd, WM_APP_PROGRESS, (WPARAM)pct, 0);
    }
}

// ---------- WinHTTP Online Downloader & CNG SHA-256 Verification ----------

static bool winhttp_open_request(const wchar_t *url, HINTERNET *hSessionOut, HINTERNET *hConnOut,
                                 HINTERNET *hReqOut, DWORD *statusOut, uint64_t *contentLenOut,
                                 wchar_t *err, int err_cap) {
    *hSessionOut = *hConnOut = *hReqOut = NULL;
    if (statusOut) *statusOut = 0;
    if (contentLenOut) *contentLenOut = 0;

    URL_COMPONENTSW uc = {0};
    wchar_t host[256] = {0};
    wchar_t path[1024] = {0};
    uc.dwStructSize = sizeof uc;
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1024;
    if (!WinHttpCrackUrl(url, 0, 0, &uc) || !host[0]) {
        wcsncpy(err, L"Invalid download URL.", err_cap);
        return false;
    }

    HINTERNET hSession =
        WinHttpOpen(L"Colosseum-Setup/1.6", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) {
        hSession = WinHttpOpen(L"Colosseum-Setup/1.6", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!hSession) {
        wcsncpy(err, L"Failed to initialize Windows networking (WinHTTP).", err_cap);
        return false;
    }
    DWORD protos = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | 0x00002000 /*TLS1_3*/;
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &protos, sizeof protos);
    WinHttpSetTimeouts(hSession, 15000, 15000, 30000, 60000);

    HINTERNET hConn = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConn) {
        WinHttpCloseHandle(hSession);
        wcsncpy(err, L"Could not connect to download host.", err_cap);
        return false;
    }
    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hReq = WinHttpOpenRequest(hConn, L"GET", path[0] ? path : L"/", NULL,
                                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hReq) {
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        wcsncpy(err, L"Could not open HTTP request.", err_cap);
        return false;
    }
    WinHttpAddRequestHeaders(hReq, L"Accept: application/vnd.github+json, */*\r\n", (DWORD)-1,
                             WINHTTP_ADDREQ_FLAG_ADD);
    if (!WinHttpSendRequest(hReq, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0,
                            0) ||
        !WinHttpReceiveResponse(hReq, NULL)) {
        DWORD le = GetLastError();
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        _snwprintf(err, err_cap, L"Network error connecting to GitHub (WinHTTP %lu).",
                   (unsigned long)le);
        return false;
    }

    DWORD status = 0, ssz = sizeof status;
    WinHttpQueryHeaders(hReq, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &ssz, WINHTTP_NO_HEADER_INDEX);
    if (statusOut) *statusOut = status;

    wchar_t clen_s[64] = {0};
    DWORD csz = sizeof clen_s;
    if (WinHttpQueryHeaders(hReq, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                            clen_s, &csz, WINHTTP_NO_HEADER_INDEX)) {
        if (contentLenOut) *contentLenOut = _wcstoui64(clen_s, NULL, 10);
    }

    if (status < 200 || status >= 300) {
        WinHttpCloseHandle(hReq);
        WinHttpCloseHandle(hConn);
        WinHttpCloseHandle(hSession);
        _snwprintf(err, err_cap, L"Download server returned HTTP %lu.", (unsigned long)status);
        return false;
    }

    *hSessionOut = hSession;
    *hConnOut = hConn;
    *hReqOut = hReq;
    return true;
}

static bool winhttp_fetch_utf8(const wchar_t *url, char **buf_out, size_t *len_out, wchar_t *err,
                               int err_cap) {
    *buf_out = NULL;
    if (len_out) *len_out = 0;
    HINTERNET hs = NULL, hc = NULL, hr = NULL;
    if (!winhttp_open_request(url, &hs, &hc, &hr, NULL, NULL, err, err_cap)) {
        return false;
    }
    size_t cap = 65536, len = 0;
    char *buf = (char *)malloc(cap);
    bool ok = (buf != NULL);
    while (ok) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(hr, &avail)) {
            ok = false;
            break;
        }
        if (avail == 0) break;
        if (len + avail + 1 > 4 * 1024 * 1024) {
            ok = false;
            break;
        }
        if (len + avail + 1 > cap) {
            while (len + avail + 1 > cap) cap *= 2;
            char *nb = (char *)realloc(buf, cap);
            if (!nb) {
                ok = false;
                break;
            }
            buf = nb;
        }
        DWORD got = 0;
        if (!WinHttpReadData(hr, buf + len, avail, &got)) {
            ok = false;
            break;
        }
        if (got == 0) break;
        len += got;
    }
    WinHttpCloseHandle(hr);
    WinHttpCloseHandle(hc);
    WinHttpCloseHandle(hs);
    if (!ok) {
        free(buf);
        if (!err[0]) wcsncpy(err, L"Failed reading server response.", err_cap);
        return false;
    }
    buf[len] = '\0';
    *buf_out = buf;
    if (len_out) *len_out = len;
    return true;
}

static bool winhttp_download_file_sha256(const wchar_t *url, const wchar_t *dest_path,
                                         const wchar_t *ver_label, int pct_lo, int pct_hi,
                                         char sha256_hex_out[65], wchar_t *err, int err_cap) {
    sha256_hex_out[0] = '\0';
    HINTERNET hs = NULL, hc = NULL, hr = NULL;
    uint64_t total_len = 0;
    if (!winhttp_open_request(url, &hs, &hc, &hr, NULL, &total_len, err, err_cap)) {
        return false;
    }

    HANDLE outf = CreateFileW(dest_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (outf == INVALID_HANDLE_VALUE) {
        WinHttpCloseHandle(hr);
        WinHttpCloseHandle(hc);
        WinHttpCloseHandle(hs);
        wcsncpy(err, L"Could not create temporary download file.", err_cap);
        return false;
    }

    BCRYPT_ALG_HANDLE hAlg = NULL;
    BCRYPT_HASH_HANDLE hHash = NULL;
    DWORD obj_len = 0, cb_data = 0;
    uint8_t *hash_obj = NULL;
    bool has_hash = false;
    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 &&
        BCryptGetProperty(hAlg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&obj_len, sizeof obj_len, &cb_data,
                          0) == 0) {
        hash_obj = (uint8_t *)malloc(obj_len);
        if (hash_obj && BCryptCreateHash(hAlg, &hHash, hash_obj, obj_len, NULL, 0, 0) == 0) {
            has_hash = true;
        }
    }

    uint8_t chunk[32768];
    uint64_t done = 0;
    bool ok = true;
    int last_pct = -1;
    while (ok) {
        DWORD got = 0;
        if (!WinHttpReadData(hr, chunk, sizeof chunk, &got)) {
            ok = false;
            wcsncpy(err, L"Connection interrupted while downloading release archive.", err_cap);
            break;
        }
        if (got == 0) break;
        DWORD written = 0;
        if (!WriteFile(outf, chunk, got, &written, NULL) || written != got) {
            ok = false;
            wcsncpy(err, L"Disk write error while downloading release archive.", err_cap);
            break;
        }
        if (has_hash) {
            BCryptHashData(hHash, chunk, got, 0);
        }
        done += got;

        int pct = pct_lo;
        wchar_t msg[256];
        if (total_len > 0) {
            pct = pct_lo + (int)(((done * (uint64_t)(pct_hi - pct_lo)) / total_len));
            if (pct > pct_hi) pct = pct_hi;
            _snwprintf(msg, 256, L"Downloading Colosseum v%ls (%.1f / %.1f MB)...",
                       ver_label ? ver_label : L"", (double)done / (1024.0 * 1024.0),
                       (double)total_len / (1024.0 * 1024.0));
        } else {
            pct = pct_lo + (int)((done / (256 * 1024)) % (uint64_t)(pct_hi - pct_lo + 1));
            _snwprintf(msg, 256, L"Downloading Colosseum v%ls (%.1f MB)...",
                       ver_label ? ver_label : L"", (double)done / (1024.0 * 1024.0));
        }
        if (pct != last_pct || (done % (256 * 1024)) < sizeof chunk) {
            last_pct = pct;
            set_progress(pct, msg);
        }
    }

    if (ok && has_hash) {
        uint8_t digest[32];
        if (BCryptFinishHash(hHash, digest, sizeof digest, 0) == 0) {
            static const char HEX[] = "0123456789abcdef";
            for (int i = 0; i < 32; i++) {
                sha256_hex_out[i * 2] = HEX[(digest[i] >> 4) & 0xF];
                sha256_hex_out[i * 2 + 1] = HEX[digest[i] & 0xF];
            }
            sha256_hex_out[64] = '\0';
        }
    }

    if (hHash) BCryptDestroyHash(hHash);
    if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    free(hash_obj);
    CloseHandle(outf);
    WinHttpCloseHandle(hr);
    WinHttpCloseHandle(hc);
    WinHttpCloseHandle(hs);
    if (!ok) {
        DeleteFileW(dest_path);
    }
    return ok;
}

// Extract a JSON string value for a given key starting from `pos` (handles simple backslash escapes).
static const char *json_find_str_after(const char *pos, const char *key, char *out, size_t cap) {
    if (!pos || !key || !out || !cap) return NULL;
    char pat[128];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char *p = strstr(pos, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return NULL;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) {
            p++;
        }
        if (n + 1 < cap) out[n++] = *p;
        p++;
    }
    out[n] = '\0';
    return *p == '"' ? p + 1 : p;
}

static bool resolve_latest_release(wchar_t *ver_out, int ver_cap, wchar_t *zip_url_out,
                                   int zip_url_cap, wchar_t *zip_name_out, int zip_name_cap,
                                   wchar_t *sums_url_out, int sums_url_cap, wchar_t *err,
                                   int err_cap) {
    char *json = NULL;
    size_t jlen = 0;
    if (!winhttp_fetch_utf8(RELEASE_API_URL, &json, &jlen, err, err_cap)) {
        return false;
    }

    char tag[64] = {0};
    if (!json_find_str_after(json, "tag_name", tag, sizeof tag) || !tag[0]) {
        free(json);
        wcsncpy(err, L"Could not read latest release tag from GitHub.", err_cap);
        return false;
    }
    const char *ver_s = (tag[0] == 'v' || tag[0] == 'V') ? tag + 1 : tag;

    char zip_url[1024] = {0};
    char zip_name[1024] = {0};
    char sums_url[1024] = {0};
    const char *scan = json;
    char cand[1024];
    while ((scan = json_find_str_after(scan, "browser_download_url", cand, sizeof cand)) != NULL) {
        const char *leaf = strrchr(cand, '/');
        leaf = leaf ? leaf + 1 : cand;
        if (!zip_url[0] && strncmp(leaf, "colosseum-", 10) == 0 &&
            strstr(leaf, "windows-x64.zip") && !strstr(leaf, "setup") &&
            !strstr(leaf, "server")) {
            snprintf(zip_url, sizeof zip_url, "%s", cand);
            snprintf(zip_name, sizeof zip_name, "%s", leaf);
        } else if (!sums_url[0] && _stricmp(leaf, "SHA256SUMS.txt") == 0) {
            snprintf(sums_url, sizeof sums_url, "%s", cand);
        }
    }
    free(json);

    if (!zip_url[0]) {
        wcsncpy(err, L"No Windows x64 archive found in latest GitHub release.", err_cap);
        return false;
    }
    if (!utf8_to_wide(ver_s, ver_out, ver_cap) || !utf8_to_wide(zip_url, zip_url_out, zip_url_cap) ||
        !utf8_to_wide(zip_name, zip_name_out, zip_name_cap) ||
        !utf8_to_wide(sums_url, sums_url_out, sums_url_cap)) {
        wcsncpy(err, L"Invalid UTF-8 metadata in GitHub release response.", err_cap);
        return false;
    }
    return true;
}

static bool verify_sha256_against_sums(const wchar_t *sums_url, const wchar_t *asset_name_w,
                                       const char *actual_hex, wchar_t *err, int err_cap) {
    if (!sums_url || !*sums_url || !actual_hex || !*actual_hex) {
        return true; // No checksum manifest published for this release
    }
    char *txt = NULL;
    wchar_t ferr[256] = {0};
    if (!winhttp_fetch_utf8(sums_url, &txt, NULL, ferr, 256)) {
        return true; // Non-fatal if SHA256SUMS.txt unavailable
    }
    char asset_utf8[256] = {0};
    WideCharToMultiByte(CP_UTF8, 0, asset_name_w, -1, asset_utf8, sizeof asset_utf8, NULL, NULL);

    char expected[65] = {0};
    const char *p = txt;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        if (llen > 65) {
            char line[512];
            size_t cp = llen < sizeof(line) - 1 ? llen : sizeof(line) - 1;
            memcpy(line, p, cp);
            line[cp] = '\0';
            while (cp > 0 && (line[cp - 1] == '\r' || line[cp - 1] == ' ')) line[--cp] = '\0';
            if (strstr(line, asset_utf8)) {
                memcpy(expected, line, 64);
                expected[64] = '\0';
                break;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(txt);
    if (expected[0] && _stricmp(expected, actual_hex) != 0) {
        wcsncpy(err, L"SHA-256 checksum mismatch on downloaded archive. Please retry.", err_cap);
        return false;
    }
    return true;
}

static DWORD WINAPI version_probe_thread(LPVOID param) {
    (void)param;
    wchar_t ver[64] = {0}, zurl[1024] = {0}, zname[256] = {0}, surl[1024] = {0}, err[256] = {0};
    bool ok = resolve_latest_release(ver, 64, zurl, 1024, zname, 256, surl, 1024, err, 256);
    EnterCriticalSection(&g_app.cs);
    g_app.remote_checked = true;
    g_app.remote_resolved = ok;
    if (ok) {
        wcsncpy(g_app.remote_ver, ver, 63);
        wcsncpy(g_app.app_ver, ver, 63);
        wcsncpy(g_app.remote_zip_url, zurl, 1023);
        wcsncpy(g_app.remote_zip_name, zname, 255);
        wcsncpy(g_app.remote_sums_url, surl, 1023);
        g_app.remote_err[0] = L'\0';
    } else {
        wcsncpy(g_app.remote_err, err, 255);
    }
    LeaveCriticalSection(&g_app.cs);
    if (g_app.hwnd) {
        PostMessageW(g_app.hwnd, WM_APP_META, ok ? 1 : 0, 0);
    }
    return 0;
}

static bool extract_zip_range(const wchar_t *zip_file, uint64_t base, uint64_t zsize, int pct_lo,
                              int pct_hi, const wchar_t *dest_dir, wchar_t *err, int err_cap) {
    HANDLE hf = CreateFileW(zip_file, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) {
        wcsncpy(err, L"Could not open release archive file.", err_cap);
        return false;
    }
    if (zsize == 0) {
        LARGE_INTEGER fsz = {0};
        if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart < 22) {
            CloseHandle(hf);
            wcsncpy(err, L"Release archive is empty or invalid.", err_cap);
            return false;
        }
        zsize = (uint64_t)fsz.QuadPart;
    }

    // Locate EOCD in last 64KB of payload
    DWORD tail_len = (DWORD)(zsize < 65560 ? zsize : 65560);
    uint8_t *tail = (uint8_t *)malloc(tail_len);
    if (!tail) {
        CloseHandle(hf);
        wcsncpy(err, L"Out of memory reading payload.", err_cap);
        return false;
    }
    LARGE_INTEGER seek_pos = {.QuadPart = (LONGLONG)(base + zsize - tail_len)};
    SetFilePointerEx(hf, seek_pos, NULL, FILE_BEGIN);
    DWORD got = 0;
    if (!ReadFile(hf, tail, tail_len, &got, NULL) || got != tail_len) {
        free(tail);
        CloseHandle(hf);
        wcsncpy(err, L"Failed to read ZIP directory.", err_cap);
        return false;
    }

    int eocd_pos = -1;
    for (int i = (int)tail_len - (int)sizeof(ZipEocd); i >= 0; i--) {
        uint32_t sig = 0;
        memcpy(&sig, tail + i, 4);
        if (sig == 0x06054b50u) {
            eocd_pos = i;
            break;
        }
    }
    if (eocd_pos < 0) {
        free(tail);
        CloseHandle(hf);
        wcsncpy(err, L"Corrupt installer payload (ZIP EOCD not found).", err_cap);
        return false;
    }
    ZipEocd eocd;
    memcpy(&eocd, tail + eocd_pos, sizeof eocd);
    free(tail);

    if (eocd.cd_size == 0 || (uint64_t)eocd.cd_offset > zsize ||
        (uint64_t)eocd.cd_size > zsize - (uint64_t)eocd.cd_offset ||
        eocd.cd_size > 64u * 1024u * 1024u) {
        CloseHandle(hf);
        wcsncpy(err, L"Corrupt ZIP central directory bounds.", err_cap);
        return false;
    }
    uint8_t *cd = (uint8_t *)malloc(eocd.cd_size);
    if (!cd) {
        CloseHandle(hf);
        wcsncpy(err, L"Out of memory loading ZIP central directory.", err_cap);
        return false;
    }
    seek_pos.QuadPart = (LONGLONG)(base + eocd.cd_offset);
    SetFilePointerEx(hf, seek_pos, NULL, FILE_BEGIN);
    if (!ReadFile(hf, cd, eocd.cd_size, &got, NULL) || got != eocd.cd_size) {
        free(cd);
        CloseHandle(hf);
        wcsncpy(err, L"Failed to read ZIP central directory.", err_cap);
        return false;
    }

    // Detect if all entries share a single top-level wrapper folder (e.g. "colosseum-v1.4.0-windows-x64/")
    char common_prefix[256] = {0};
    bool has_common = true;
    size_t pos = 0;
    for (uint16_t i = 0; i < eocd.total_entries && pos + sizeof(ZipCentralHdr) <= eocd.cd_size;
         i++) {
        ZipCentralHdr ch;
        memcpy(&ch, cd + pos, sizeof ch);
        if (ch.sig != 0x02014b50u) break;
        size_t rem = eocd.cd_size - (pos + sizeof ch);
        if ((size_t)ch.name_len + ch.extra_len + ch.comment_len > rem) {
            has_common = false;
            break;
        }
        const char *name = (const char *)(cd + pos + sizeof ch);
        const char *slash = memchr(name, '/', ch.name_len);
        if (!slash) {
            slash = memchr(name, '\\', ch.name_len);
        }
        if (!slash) {
            has_common = false;
            break;
        }
        size_t plen = (size_t)(slash - name) + 1;
        if (plen >= sizeof common_prefix) {
            has_common = false;
            break;
        }
        if (i == 0) {
            memcpy(common_prefix, name, plen);
            common_prefix[plen] = '\0';
        } else if (strncmp(common_prefix, name, plen) != 0 || common_prefix[plen] != '\0') {
            has_common = false;
            break;
        }
        pos += sizeof ch + ch.name_len + ch.extra_len + ch.comment_len;
    }
    size_t strip_len = has_common ? strlen(common_prefix) : 0;

    if (!ensure_dir_recursive(dest_dir)) {
        free(cd);
        CloseHandle(hf);
        wcsncpy(err, L"Failed to create installation directory.", err_cap);
        return false;
    }

    pos = 0;
    bool ok = true;
    for (uint16_t i = 0; i < eocd.total_entries && pos + sizeof(ZipCentralHdr) <= eocd.cd_size;
         i++) {
        ZipCentralHdr ch;
        memcpy(&ch, cd + pos, sizeof ch);
        if (ch.sig != 0x02014b50u) break;
        size_t rem = eocd.cd_size - (pos + sizeof ch);
        if ((size_t)ch.name_len + ch.extra_len + ch.comment_len > rem) {
            wcsncpy(err, L"Corrupt ZIP entry length.", err_cap);
            ok = false;
            break;
        }

        char rel_utf8[512] = {0};
        size_t nlen = ch.name_len < sizeof(rel_utf8) - 1 ? ch.name_len : sizeof(rel_utf8) - 1;
        memcpy(rel_utf8, cd + pos + sizeof ch, nlen);
        rel_utf8[nlen] = '\0';
        pos += sizeof ch + ch.name_len + ch.extra_len + ch.comment_len;

        const char *rel = rel_utf8;
        if (strip_len > 0 && strncmp(rel, common_prefix, strip_len) == 0) {
            rel += strip_len;
        }
        if (!*rel) continue;
        // Guard against path traversal
        if (strstr(rel, "..")) continue;

        wchar_t wrel[MAX_PATH];
        if (!utf8_to_wide(rel, wrel, MAX_PATH)) continue;
        for (wchar_t *p = wrel; *p; p++) {
            if (*p == L'/') *p = L'\\';
        }

        size_t wlen = wcslen(wrel);
        bool is_dir = (wlen > 0 && wrel[wlen - 1] == L'\\');
        wchar_t out_path[MAX_PATH];
        if (!wfmt(out_path, MAX_PATH, L"%ls\\%ls", dest_dir, wrel)) {
            wcsncpy(err, L"Output path exceeds MAX_PATH.", err_cap);
            ok = false;
            break;
        }

        int span = pct_hi > pct_lo ? (pct_hi - pct_lo) : 1;
        int pct = pct_lo + (int)(((uint64_t)(i + 1) * (uint64_t)span) /
                                 (eocd.total_entries ? eocd.total_entries : 1));
        wchar_t msg[256];
        wfmt(msg, 256, L"Extracting %ls...", wrel);
        set_progress(pct, msg);

        if (is_dir) {
            ensure_dir_recursive(out_path);
            continue;
        }

        // Ensure parent directory exists
        wchar_t parent[MAX_PATH];
        wcsncpy(parent, out_path, MAX_PATH - 1);
        parent[MAX_PATH - 1] = L'\0';
        wchar_t *bs = wcsrchr(parent, L'\\');
        if (bs) {
            *bs = L'\0';
            ensure_dir_recursive(parent);
        }

        // Read local file header to find exact data start
        if ((uint64_t)ch.local_offset > zsize ||
            sizeof(ZipLocalHdr) > zsize - (uint64_t)ch.local_offset) {
            wcsncpy(err, L"Corrupt ZIP entry offset.", err_cap);
            ok = false;
            break;
        }
        LARGE_INTEGER lpos = {.QuadPart = (LONGLONG)(base + ch.local_offset)};
        SetFilePointerEx(hf, lpos, NULL, FILE_BEGIN);
        ZipLocalHdr lh;
        if (!ReadFile(hf, &lh, sizeof lh, &got, NULL) || got != sizeof lh ||
            lh.sig != 0x04034b50u) {
            wcsncpy(err, L"Corrupt ZIP entry header.", err_cap);
            ok = false;
            break;
        }
        uint64_t data_rel = (uint64_t)ch.local_offset + sizeof lh + lh.name_len + lh.extra_len;
        if (data_rel > zsize || (uint64_t)ch.comp_size > zsize - data_rel) {
            wcsncpy(err, L"Corrupt ZIP entry data bounds.", err_cap);
            ok = false;
            break;
        }
        LARGE_INTEGER dpos = {.QuadPart = (LONGLONG)(base + data_rel)};
        SetFilePointerEx(hf, dpos, NULL, FILE_BEGIN);

        uint8_t *comp = ch.comp_size ? (uint8_t *)malloc(ch.comp_size) : NULL;
        if (ch.comp_size && (!comp || !ReadFile(hf, comp, ch.comp_size, &got, NULL) ||
                             got != ch.comp_size)) {
            free(comp);
            wcsncpy(err, L"Failed to read compressed file data.", err_cap);
            ok = false;
            break;
        }

        HANDLE outf = CreateFileW(out_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                                  FILE_ATTRIBUTE_NORMAL, NULL);
        if (outf == INVALID_HANDLE_VALUE) {
            free(comp);
            _snwprintf(err, err_cap, L"Could not write %ls (close running Colosseum instances).",
                       wrel);
            ok = false;
            break;
        }

        if (ch.method == 0) {
            DWORD written = 0;
            if (ch.comp_size > 0 &&
                (!WriteFile(outf, comp, ch.comp_size, &written, NULL) || written != ch.comp_size)) {
                ok = false;
                wcsncpy(err, L"Failed to write extracted file.", err_cap);
            }
        } else if (ch.method == 8) {
            z_stream zs = {0};
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
                ok = false;
                wcsncpy(err, L"zlib inflateInit2 failed.", err_cap);
            } else {
                zs.next_in = comp;
                zs.avail_in = ch.comp_size;
                uint8_t out_chunk[32768];
                int zrc = Z_OK;
                while (zrc == Z_OK) {
                    zs.next_out = out_chunk;
                    zs.avail_out = sizeof out_chunk;
                    zrc = inflate(&zs, Z_NO_FLUSH);
                    DWORD have = sizeof(out_chunk) - zs.avail_out;
                    if (have > 0) {
                        DWORD written = 0;
                        if (!WriteFile(outf, out_chunk, have, &written, NULL) || written != have) {
                            ok = false;
                            wcsncpy(err, L"Disk write error while extracting.", err_cap);
                            break;
                        }
                    }
                    if (zrc != Z_OK && zrc != Z_STREAM_END) {
                        ok = false;
                        wcsncpy(err, L"Decompression error in payload.", err_cap);
                        break;
                    }
                }
                inflateEnd(&zs);
            }
        } else {
            ok = false;
            wcsncpy(err, L"Unsupported ZIP compression method.", err_cap);
        }

        CloseHandle(outf);
        free(comp);
        if (!ok) break;
    }

    free(cd);
    CloseHandle(hf);
    return ok;
}

static bool write_uninstaller_stub(const wchar_t *dest_dir) {
    wchar_t uninst_path[MAX_PATH];
    _snwprintf(uninst_path, MAX_PATH, L"%ls\\Uninstall.exe", dest_dir);

    if (!g_app.has_payload) {
        // Online lightweight installer IS the ~200 KB uninstaller stub directly!
        return CopyFileW(g_app.exe_path, uninst_path, FALSE) != 0;
    }
    if (g_app.payload_offset == 0) return false;

    HANDLE src = CreateFileW(g_app.exe_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL, NULL);
    if (src == INVALID_HANDLE_VALUE) return false;
    HANDLE dst = CreateFileW(uninst_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, NULL);
    if (dst == INVALID_HANDLE_VALUE) {
        CloseHandle(src);
        return false;
    }
    uint64_t rem = g_app.payload_offset;
    uint8_t buf[32768];
    bool ok = true;
    while (rem > 0) {
        DWORD to_read = (DWORD)(rem < sizeof buf ? rem : sizeof buf);
        DWORD got = 0, written = 0;
        if (!ReadFile(src, buf, to_read, &got, NULL) || got == 0 ||
            !WriteFile(dst, buf, got, &written, NULL) || written != got) {
            ok = false;
            break;
        }
        rem -= got;
    }
    CloseHandle(dst);
    CloseHandle(src);
    return ok;
}

static void register_uninstall_entry(const wchar_t *dest_dir) {
    HKEY hk = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, UNINST_REG_KEY, 0, NULL, 0, KEY_WRITE, NULL, &hk,
                        NULL) != ERROR_SUCCESS) {
        return;
    }
    wchar_t disp_name[128], disp_icon[MAX_PATH], uninst_cmd[MAX_PATH + 32],
        quiet_cmd[MAX_PATH + 48];
    wchar_t cur_ver[64] = {0};
    app_get_ver_snapshot(cur_ver, 64, NULL);
    if (cur_ver[0]) {
        wfmt(disp_name, 128, L"Colosseum %ls", cur_ver);
    } else {
        wcsncpy(disp_name, L"Colosseum", 127);
        disp_name[127] = L'\0';
    }
    wfmt(disp_icon, MAX_PATH, L"%ls\\bin\\colo.exe,0", dest_dir);
    wfmt(uninst_cmd, MAX_PATH + 32, L"\"%ls\\Uninstall.exe\" --uninstall", dest_dir);
    wfmt(quiet_cmd, MAX_PATH + 48, L"\"%ls\\Uninstall.exe\" --uninstall --silent", dest_dir);

    RegSetValueExW(hk, L"DisplayName", 0, REG_SZ, (const BYTE *)disp_name,
                   (DWORD)((wcslen(disp_name) + 1) * sizeof(wchar_t)));
    if (cur_ver[0]) {
        RegSetValueExW(hk, L"DisplayVersion", 0, REG_SZ, (const BYTE *)cur_ver,
                       (DWORD)((wcslen(cur_ver) + 1) * sizeof(wchar_t)));
    }
    const wchar_t *pub = L"Colosseum";
    RegSetValueExW(hk, L"Publisher", 0, REG_SZ, (const BYTE *)pub,
                   (DWORD)((wcslen(pub) + 1) * sizeof(wchar_t)));
    RegSetValueExW(hk, L"DisplayIcon", 0, REG_SZ, (const BYTE *)disp_icon,
                   (DWORD)((wcslen(disp_icon) + 1) * sizeof(wchar_t)));
    RegSetValueExW(hk, L"InstallLocation", 0, REG_SZ, (const BYTE *)dest_dir,
                   (DWORD)((wcslen(dest_dir) + 1) * sizeof(wchar_t)));
    RegSetValueExW(hk, L"UninstallString", 0, REG_SZ, (const BYTE *)uninst_cmd,
                   (DWORD)((wcslen(uninst_cmd) + 1) * sizeof(wchar_t)));
    RegSetValueExW(hk, L"QuietUninstallString", 0, REG_SZ, (const BYTE *)quiet_cmd,
                   (DWORD)((wcslen(quiet_cmd) + 1) * sizeof(wchar_t)));
    const wchar_t *url = L"https://github.com/pka-human/Colosseum";
    RegSetValueExW(hk, L"URLInfoAbout", 0, REG_SZ, (const BYTE *)url,
                   (DWORD)((wcslen(url) + 1) * sizeof(wchar_t)));
    DWORD one = 1;
    RegSetValueExW(hk, L"NoModify", 0, REG_DWORD, (const BYTE *)&one, sizeof one);
    RegSetValueExW(hk, L"NoRepair", 0, REG_DWORD, (const BYTE *)&one, sizeof one);
    DWORD size_kb = (DWORD)calc_dir_size_kb(dest_dir);
    RegSetValueExW(hk, L"EstimatedSize", 0, REG_DWORD, (const BYTE *)&size_kb, sizeof size_kb);
    RegCloseKey(hk);
}

// ---------- Release Manifest Pruning ----------
// share/colosseum/manifest.txt lists every file shipped by the release (relative to the
// install root). On update, managed files present in the previous release but absent from
// the new one are deleted so renamed/removed assets do not linger forever.

typedef struct {
    wchar_t **items;
    size_t count;
    size_t cap;
} ManifestList;

static void manifest_free(ManifestList *m) {
    if (!m) return;
    for (size_t i = 0; i < m->count; i++) {
        free(m->items[i]);
    }
    free(m->items);
    memset(m, 0, sizeof *m);
}

static void manifest_append(ManifestList *m, const wchar_t *item) {
    if (!m || !item || !*item) return;
    if (m->count == m->cap) {
        size_t ncap = m->cap ? m->cap * 2 : 64;
        wchar_t **ni = (wchar_t **)realloc(m->items, ncap * sizeof *ni);
        if (!ni) return;
        m->items = ni;
        m->cap = ncap;
    }
    size_t len = wcslen(item);
    wchar_t *copy = (wchar_t *)malloc((len + 1) * sizeof *copy);
    if (!copy) return;
    memcpy(copy, item, (len + 1) * sizeof *copy);
    m->items[m->count++] = copy;
}

static bool manifest_read_file(const wchar_t *path, ManifestList *out) {
    memset(out, 0, sizeof *out);
    if (!path || !*path) return false;
    HANDLE hf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hf == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER fsz;
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart <= 0 || fsz.QuadPart > 4 * 1024 * 1024) {
        CloseHandle(hf);
        return false;
    }
    size_t want = (size_t)fsz.QuadPart;
    char *buf = (char *)malloc(want + 1);
    if (!buf) {
        CloseHandle(hf);
        return false;
    }
    DWORD got = 0;
    bool read_ok = ReadFile(hf, buf, (DWORD)want, &got, NULL) && got == want;
    CloseHandle(hf);
    if (!read_ok) {
        free(buf);
        return false;
    }
    buf[want] = '\0';
    char *p = buf;
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) {
        p += 3;
    }
    while (*p) {
        char *line = p;
        while (*p && *p != '\n' && *p != '\r') p++;
        if (*p) {
            *p++ = '\0';
            while (*p == '\n' || *p == '\r') p++;
        }
        while (*line == ' ' || *line == '\t') line++;
        size_t llen = strlen(line);
        while (llen > 0 && (line[llen - 1] == ' ' || line[llen - 1] == '\t')) {
            line[--llen] = '\0';
        }
        while (line[0] == '.' && line[1] == '/') line += 2;
        if (!*line || line[0] == '#') continue;
        if (strstr(line, "..")) continue;
        if (line[0] == '/' || line[0] == '\\') continue;
        if (strcmp(line, "share/colosseum/manifest.txt") == 0) continue;
        for (char *q = line; *q; q++) {
            if (*q == '\\') *q = '/';
        }
        wchar_t wline[MAX_PATH];
        if (!utf8_to_wide(line, wline, MAX_PATH)) continue;
        manifest_append(out, wline);
    }
    free(buf);
    return true;
}

static bool manifest_contains(const ManifestList *m, const wchar_t *item) {
    if (!m || !item) return false;
    for (size_t i = 0; i < m->count; i++) {
        if (wcscmp(m->items[i], item) == 0) return true;
    }
    return false;
}

static bool manifest_is_managed_path(const wchar_t *rel) {
    if (!rel || !*rel) return false;
    if (wcsncmp(rel, L"bin/", 4) == 0 || wcsncmp(rel, L"lib/", 4) == 0 ||
        wcsncmp(rel, L"share/colosseum/web/", 20) == 0) {
        return true;
    }
    static const wchar_t *const extras[] = {L"colo",       L"colo.exe",     L"colo-server",
                                            L"colo-server.exe", L"colo.cmd", L"colo-web.cmd",
                                            L"install.ps1", L"uninstall.ps1", L"README.md",
                                            L"LICENSE"};
    for (size_t i = 0; i < sizeof extras / sizeof extras[0]; i++) {
        if (wcscmp(rel, extras[i]) == 0) return true;
    }
    return false;
}

static void manifest_prune_stale(const wchar_t *install_dir, const ManifestList *oldm,
                                 const ManifestList *newm) {
    if (!install_dir || !*install_dir || !oldm || !newm) return;
    size_t root_len = wcslen(install_dir);
    for (size_t i = 0; i < oldm->count; i++) {
        const wchar_t *rel = oldm->items[i];
        if (manifest_contains(newm, rel)) continue;
        if (!manifest_is_managed_path(rel)) continue;
        wchar_t full[MAX_PATH];
        if (!wfmt(full, MAX_PATH, L"%ls\\%ls", install_dir, rel)) continue;
        for (wchar_t *q = full; *q; q++) {
            if (*q == L'/') *q = L'\\';
        }
        DWORD attr = GetFileAttributesW(full);
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
        SetFileAttributesW(full, FILE_ATTRIBUTE_NORMAL);
        DeleteFileW(full);

        wchar_t dir[MAX_PATH];
        wcsncpy(dir, full, MAX_PATH - 1);
        dir[MAX_PATH - 1] = L'\0';
        for (;;) {
            wchar_t *bs = wcsrchr(dir, L'\\');
            if (!bs) break;
            *bs = L'\0';
            if (wcslen(dir) <= root_len) break;
            const wchar_t *rel_dir = dir + root_len;
            while (*rel_dir == L'\\') rel_dir++;
            if (wcsncmp(rel_dir, L"bin", 3) != 0 && wcsncmp(rel_dir, L"lib", 3) != 0 &&
                wcsncmp(rel_dir, L"share\\colosseum", 15) != 0) {
                break;
            }
            if (!RemoveDirectoryW(dir)) break;
        }
    }
}

// ---------- Install / Update / Uninstall Execution ----------

static bool run_install_or_update(wchar_t *err, int err_cap) {
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    set_progress(2, L"Checking running Colosseum processes...");
    stop_running_colo_in_dir(g_app.install_dir);

    wchar_t manifest_path[MAX_PATH];
    wfmt(manifest_path, MAX_PATH, L"%ls\\share\\colosseum\\manifest.txt", g_app.install_dir);
    ManifestList old_manifest;
    manifest_read_file(manifest_path, &old_manifest);

    if (g_app.override_zip[0]) {
        if (!extract_zip_range(g_app.override_zip, 0, 0, 8, 84, g_app.install_dir, err, err_cap)) {
            manifest_free(&old_manifest);
            CoUninitialize();
            return false;
        }
    } else if (g_app.has_payload) {
        if (!extract_zip_range(g_app.exe_path, g_app.payload_offset, g_app.payload_size, 8, 84,
                               g_app.install_dir, err, err_cap)) {
            manifest_free(&old_manifest);
            CoUninitialize();
            return false;
        }
    } else {
        // Lightweight online installer: fetch latest release archive from GitHub Releases!
        wchar_t zurl[1024] = {0}, zname[256] = {0}, surl[1024] = {0}, rver[64] = {0};
        if (g_app.override_url[0]) {
            wcsncpy(zurl, g_app.override_url, 1023);
            wcsncpy(rver, g_app.app_ver, 63);
            const wchar_t *sl = wcsrchr(zurl, L'/');
            wcsncpy(zname, sl ? sl + 1 : L"colosseum.zip", 255);
        } else {
            EnterCriticalSection(&g_app.cs);
            bool have = g_app.remote_resolved && g_app.remote_zip_url[0];
            if (have) {
                wcsncpy(zurl, g_app.remote_zip_url, 1023);
                wcsncpy(zname, g_app.remote_zip_name, 255);
                wcsncpy(surl, g_app.remote_sums_url, 1023);
                wcsncpy(rver, g_app.remote_ver, 63);
            }
            LeaveCriticalSection(&g_app.cs);

            if (!have) {
                set_progress(4, L"Fetching latest release info from GitHub...");
                if (!resolve_latest_release(rver, 64, zurl, 1024, zname, 256, surl, 1024, err,
                                            err_cap)) {
                    manifest_free(&old_manifest);
                    CoUninitialize();
                    return false;
                }
                EnterCriticalSection(&g_app.cs);
                wcsncpy(g_app.app_ver, rver, 63);
                wcsncpy(g_app.remote_ver, rver, 63);
                LeaveCriticalSection(&g_app.cs);
            }
        }

        wchar_t tmp_dir[MAX_PATH] = {0}, tmp_zip[MAX_PATH] = {0};
        GetTempPathW(MAX_PATH, tmp_dir);
        _snwprintf(tmp_zip, MAX_PATH, L"%ls\\colosseum-dl-%lu.zip", tmp_dir,
                   (unsigned long)GetCurrentProcessId());

        char sha256_hex[65] = {0};
        if (!winhttp_download_file_sha256(zurl, tmp_zip, rver, 6, 62, sha256_hex, err, err_cap)) {
            manifest_free(&old_manifest);
            CoUninitialize();
            return false;
        }
        if (surl[0]) {
            set_progress(63, L"Verifying SHA-256 checksum...");
            if (!verify_sha256_against_sums(surl, zname, sha256_hex, err, err_cap)) {
                DeleteFileW(tmp_zip);
                manifest_free(&old_manifest);
                CoUninitialize();
                return false;
            }
        }
        bool ext_ok =
            extract_zip_range(tmp_zip, 0, 0, 65, 84, g_app.install_dir, err, err_cap);
        DeleteFileW(tmp_zip);
        if (!ext_ok) {
            manifest_free(&old_manifest);
            CoUninitialize();
            return false;
        }
    }

    // Remove files that belonged to the previous release but are absent from the new one.
    if (old_manifest.count > 0) {
        ManifestList new_manifest;
        if (manifest_read_file(manifest_path, &new_manifest)) {
            manifest_prune_stale(g_app.install_dir, &old_manifest, &new_manifest);
            manifest_free(&new_manifest);
        }
    }
    manifest_free(&old_manifest);

    set_progress(86, L"Installing uninstaller...");
    write_uninstaller_stub(g_app.install_dir);

    set_progress(90, L"Registering in Windows Apps & Features...");
    register_uninstall_entry(g_app.install_dir);

    wchar_t bin_dir[MAX_PATH];
    _snwprintf(bin_dir, MAX_PATH, L"%ls\\bin", g_app.install_dir);
    if (g_app.opt_path) {
        set_progress(93, L"Adding Colosseum bin directory to User PATH...");
        user_path_modify(bin_dir, true);
    }

    wchar_t colo_exe[MAX_PATH], uninst_exe[MAX_PATH];
    _snwprintf(colo_exe, MAX_PATH, L"%ls\\bin\\colo.exe", g_app.install_dir);
    _snwprintf(uninst_exe, MAX_PATH, L"%ls\\Uninstall.exe", g_app.install_dir);

    if (g_app.opt_startmenu) {
        set_progress(96, L"Creating Start Menu shortcuts...");
        wchar_t sm_dir[MAX_PATH], lnk[MAX_PATH];
        get_startmenu_dir(sm_dir, MAX_PATH);
        ensure_dir_recursive(sm_dir);
        _snwprintf(lnk, MAX_PATH, L"%ls\\Colosseum.lnk", sm_dir);
        create_shortcut(lnk, colo_exe, L"", L"Colosseum Terminal TUI", colo_exe);
        _snwprintf(lnk, MAX_PATH, L"%ls\\Colosseum Web UI.lnk", sm_dir);
        create_shortcut(lnk, colo_exe, L"serve --open", L"Launch Colosseum Web UI", colo_exe);
        _snwprintf(lnk, MAX_PATH, L"%ls\\Uninstall Colosseum.lnk", sm_dir);
        create_shortcut(lnk, uninst_exe, L"--uninstall", L"Uninstall Colosseum", uninst_exe);
    }

    if (g_app.opt_desktop) {
        set_progress(98, L"Creating Desktop shortcut...");
        wchar_t dlnk[MAX_PATH];
        get_desktop_shortcut_path(dlnk, MAX_PATH);
        create_shortcut(dlnk, colo_exe, L"serve --open", L"Launch Colosseum Web UI", colo_exe);
    }

    set_progress(100, L"Done.");
    CoUninitialize();
    return true;
}

static bool run_uninstall(wchar_t *err, int err_cap) {
    (void)err;
    (void)err_cap;
    set_progress(10, L"Stopping running Colosseum processes...");
    stop_running_colo_in_dir(g_app.install_dir);

    set_progress(28, L"Removing Colosseum from User PATH...");
    wchar_t bin_dir[MAX_PATH];
    _snwprintf(bin_dir, MAX_PATH, L"%ls\\bin", g_app.install_dir);
    user_path_modify(bin_dir, false);
    user_path_modify(g_app.install_dir, false);

    set_progress(45, L"Removing Start Menu and Desktop shortcuts...");
    wchar_t sm_dir[MAX_PATH], dlnk[MAX_PATH];
    get_startmenu_dir(sm_dir, MAX_PATH);
    remove_dir_recursive(sm_dir);
    get_desktop_shortcut_path(dlnk, MAX_PATH);
    DeleteFileW(dlnk);

    set_progress(68, L"Removing Colosseum installation files...");
    remove_dir_recursive(g_app.install_dir);

    set_progress(82, L"Cleaning up registry entries...");
    RegDeleteKeyW(HKEY_CURRENT_USER, UNINST_REG_KEY);

    if (g_app.opt_remove_settings) {
        set_progress(92, L"Removing user settings and session data...");
        if (g_app.settings_dir[0]) remove_dir_recursive(g_app.settings_dir);
        if (g_app.roaming_settings_dir[0]) remove_dir_recursive(g_app.roaming_settings_dir);
    }

    set_progress(100, L"Uninstall complete.");
    return true;
}

static DWORD WINAPI worker_thread_fn(LPVOID param) {
    (void)param;
    wchar_t err[512] = {0};
    bool ok = false;
    if (g_app.active_op == OP_UNINSTALL) {
        ok = run_uninstall(err, 512);
    } else {
        ok = run_install_or_update(err, 512);
    }
    EnterCriticalSection(&g_app.cs);
    g_app.op_ok = ok;
    wcsncpy(g_app.op_error, err, 511);
    g_app.op_error[511] = L'\0';
    LeaveCriticalSection(&g_app.cs);
    PostMessageW(g_app.hwnd, WM_APP_FINISHED, ok ? 1 : 0, 0);
    return 0;
}

// ---------- Existing Installation Detection ----------

static void detect_existing_install(AppState *st, const wchar_t *override_dir) {
    wchar_t local_app[MAX_PATH] = {0}, roaming_app[MAX_PATH] = {0};
    if (!SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, local_app)) || !local_app[0]) {
        GetTempPathW(MAX_PATH, local_app);
    }
    if (!SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_APPDATA, NULL, 0, roaming_app)) || !roaming_app[0]) {
        wcsncpy(roaming_app, local_app, MAX_PATH - 1);
    }
    wfmt(st->settings_dir, MAX_PATH, L"%ls\\colosseum", local_app);
    wfmt(st->roaming_settings_dir, MAX_PATH, L"%ls\\colosseum", roaming_app);
    wfmt(st->install_dir, MAX_PATH, L"%ls\\Programs\\Colosseum", local_app);

    HKEY hk = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, UNINST_REG_KEY, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        wchar_t loc[MAX_PATH] = {0}, ver[64] = {0};
        DWORD sz = sizeof loc;
        if (RegQueryValueExW(hk, L"InstallLocation", NULL, NULL, (LPBYTE)loc, &sz) ==
                ERROR_SUCCESS &&
            loc[0]) {
            trim_trailing_slash(loc);
            wcsncpy(st->install_dir, loc, MAX_PATH - 1);
        }
        sz = sizeof ver;
        if (RegQueryValueExW(hk, L"DisplayVersion", NULL, NULL, (LPBYTE)ver, &sz) ==
                ERROR_SUCCESS &&
            ver[0]) {
            wcsncpy(st->installed_ver, ver, 63);
        }
        RegCloseKey(hk);
    }

    if (override_dir && *override_dir) {
        wcsncpy(st->install_dir, override_dir, MAX_PATH - 1);
        trim_trailing_slash(st->install_dir);
    }

    wchar_t colo_exe[MAX_PATH];
    _snwprintf(colo_exe, MAX_PATH, L"%ls\\bin\\colo.exe", st->install_dir);
    if (file_exists(colo_exe) || st->installed_ver[0]) {
        st->already_installed = true;
        if (!st->installed_ver[0]) {
            wcsncpy(st->installed_ver, L"installed", 63);
        }
    }

    // Default toggle states (PATH ON by default, Start Menu ON, Desktop based on existing)
    st->opt_path = true;
    st->opt_startmenu = true;
    wchar_t dlnk[MAX_PATH];
    get_desktop_shortcut_path(dlnk, MAX_PATH);
    st->opt_desktop = file_exists(dlnk);
    st->opt_remove_settings = false;
    st->opt_launch_webui = true;
}

// ---------- Vesper GDI+ Drawing Primitives ----------

static void add_round_rect(GpPath *path, float x, float y, float w, float h, float r) {
    float d = r * 2.0f;
    if (d > w) d = w;
    if (d > h) d = h;
    GdipAddPathArc(path, x, y, d, d, 180.0f, 90.0f);
    GdipAddPathArc(path, x + w - d, y, d, d, 270.0f, 90.0f);
    GdipAddPathArc(path, x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    GdipAddPathArc(path, x, y + h - d, d, d, 90.0f, 90.0f);
    GdipClosePathFigure(path);
}

static void draw_round_box(GpGraphics *g, RECT rc, float radius, ARGB fill_col, ARGB border_col,
                           float border_w) {
    GpPath *p = NULL;
    GdipCreatePath(0, &p);
    add_round_rect(p, (float)rc.left, (float)rc.top, (float)(rc.right - rc.left),
                   (float)(rc.bottom - rc.top), radius);
    if ((fill_col >> 24) > 0) {
        GpSolidFill *br = NULL;
        GdipCreateSolidFill(fill_col, &br);
        GdipFillPath(g, br, p);
        GdipDeleteBrush(br);
    }
    if ((border_col >> 24) > 0 && border_w > 0.0f) {
        GpPen *pen = NULL;
        GdipCreatePen1(border_col, border_w, 2 /*UnitPixel*/, &pen);
        GdipDrawPath(g, pen, p);
        GdipDeletePen(pen);
    }
    GdipDeletePath(p);
}

static float clamp01(float v) {
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static float ease_out_cubic(float t) {
    t = clamp01(t);
    float u = 1.0f - t;
    return 1.0f - u * u * u;
}

static float ease_in_out_cubic(float t) {
    t = clamp01(t);
    return t < 0.5f ? 4.0f * t * t * t : 1.0f - ((-2.0f * t + 2.0f) * (-2.0f * t + 2.0f) * (-2.0f * t + 2.0f)) * 0.5f;
}

static float ease_out_back(float t) {
    t = clamp01(t);
    const float c1 = 1.35f;
    const float c3 = c1 + 1.0f;
    float u = t - 1.0f;
    return 1.0f + c3 * u * u * u + c1 * u * u;
}

static uint32_t lerp_rgb(uint32_t c0, uint32_t c1, float t) {
    t = clamp01(t);
    int r0 = (int)((c0 >> 16) & 0xFF), g0 = (int)((c0 >> 8) & 0xFF), b0 = (int)(c0 & 0xFF);
    int r1 = (int)((c1 >> 16) & 0xFF), g1 = (int)((c1 >> 8) & 0xFF), b1 = (int)(c1 & 0xFF);
    int r = r0 + (int)((float)(r1 - r0) * t + 0.5f);
    int g = g0 + (int)((float)(g1 - g0) * t + 0.5f);
    int b = b0 + (int)((float)(b1 - b0) * t + 0.5f);
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

// Anti-aliased Colosseum Emblem with animated sweeping arcs (matching web/mark.svg).
static void draw_colosseum_mark_animated(GpGraphics *g, float x, float y, float sz, ARGB color,
                                         float outer_sweep, float inner_sweep, uint8_t tile_alpha) {
    if (sz < 2.0f) return;
    float s = sz / 500.0f;
    float rim_w = 14.0f * s;
    if (rim_w < 1.0f) rim_w = 1.0f;
    float rim_pad = rim_w * 0.5f;
    float rim_d = 77.0f * s * 2.0f;

    GpPath *rim_path = NULL;
    GdipCreatePath(0, &rim_path);
    GdipAddPathArc(rim_path, x + rim_pad, y + rim_pad, rim_d, rim_d, 180.0f, 90.0f);
    GdipAddPathArc(rim_path, x + sz - rim_pad - rim_d, y + rim_pad, rim_d, rim_d, 270.0f, 90.0f);
    GdipAddPathArc(rim_path, x + sz - rim_pad - rim_d, y + sz - rim_pad - rim_d, rim_d, rim_d, 0.0f,
                   90.0f);
    GdipAddPathArc(rim_path, x + rim_pad, y + sz - rim_pad - rim_d, rim_d, rim_d, 90.0f, 90.0f);
    GdipClosePathFigure(rim_path);

    float tile_in = rim_w;
    float tile_sz = sz - 2.0f * tile_in;
    float ts = tile_sz / 500.0f;
    float tile_r = 70.0f * s;
    float tile_d = tile_r * 2.0f;
    GpPath *tile = NULL;
    GdipCreatePath(0, &tile);
    GdipAddPathArc(tile, x + tile_in, y + tile_in, tile_d, tile_d, 180.0f, 90.0f);
    GdipAddPathArc(tile, x + sz - tile_in - tile_d, y + tile_in, tile_d, tile_d, 270.0f, 90.0f);
    GdipAddPathArc(tile, x + sz - tile_in - tile_d, y + sz - tile_in - tile_d, tile_d, tile_d, 0.0f,
                   90.0f);
    GdipAddPathArc(tile, x + tile_in, y + sz - tile_in - tile_d, tile_d, tile_d, 90.0f, 90.0f);
    GdipClosePathFigure(tile);

    GpSolidFill *bg = NULL;
    GdipCreateSolidFill(argb(tile_alpha, V_INK), &bg);
    GdipFillPath(g, bg, tile);
    GdipDeleteBrush(bg);

    // Clip directly to the dark tile so the cropped rings keep their exact original full-bleed
    // proportions while the rounded-square rim stays strictly outside the tile.
    GdipSetClipPath(g, tile, 0 /*CombineModeReplace*/);
    GpPen *ring = NULL;
    GdipCreatePen1(color, 64.0f * ts, 2 /*UnitPixel*/, &ring);
    GdipSetPenStartCap(ring, 2 /*LineCapRound*/);
    GdipSetPenEndCap(ring, 2 /*LineCapRound*/);
    if (outer_sweep >= 359.5f) {
        GdipDrawEllipse(g, ring, x + tile_in + (310.0f - 255.0f) * ts,
                        y + tile_in + (250.0f - 190.0f) * ts, 510.0f * ts, 380.0f * ts);
    } else if (outer_sweep > 0.5f) {
        GdipDrawArc(g, ring, x + tile_in + (310.0f - 255.0f) * ts,
                    y + tile_in + (250.0f - 190.0f) * ts, 510.0f * ts, 380.0f * ts, -150.0f,
                    outer_sweep);
    }
    if (inner_sweep >= 359.5f) {
        GdipDrawEllipse(g, ring, x + tile_in + (310.0f - 135.0f) * ts,
                        y + tile_in + (250.0f - 90.0f) * ts, 270.0f * ts, 180.0f * ts);
    } else if (inner_sweep > 0.5f) {
        GdipDrawArc(g, ring, x + tile_in + (310.0f - 135.0f) * ts,
                    y + tile_in + (250.0f - 90.0f) * ts, 270.0f * ts, 180.0f * ts, 30.0f,
                    -inner_sweep);
    }
    GdipDeletePen(ring);
    GdipResetClip(g);

    uint8_t rim_a = (uint8_t)((92u * (unsigned)tile_alpha) / 255u);
    GpPen *rim = NULL;
    GdipCreatePen1(argb(rim_a, V_TEXT), rim_w, 2 /*UnitPixel*/, &rim);
    GdipDrawPath(g, rim, rim_path);
    GdipDeletePen(rim);
    GdipDeletePath(tile);
    GdipDeletePath(rim_path);
}

// Anti-aliased Colosseum Emblem matching web/mark.svg (cropped rings inside tile, outer rim).
static void draw_colosseum_mark(GpGraphics *g, float x, float y, float sz, ARGB color) {
    draw_colosseum_mark_animated(g, x, y, sz, color, 360.0f, 360.0f, 255);
}

static void add_hit(HitId id, RECT rc) {
    if (g_app.hit_count < 16) {
        g_app.hits[g_app.hit_count++] = (HitRegion){.id = id, .rc = rc};
    }
}

static void draw_text_rc(HDC hdc, HFONT font, uint32_t col, RECT rc, const wchar_t *txt,
                         UINT fmt) {
    HFONT old = (HFONT)SelectObject(hdc, font);
    SetTextColor(hdc, rgb_to_cr(col));
    SetBkMode(hdc, TRANSPARENT);
    DrawTextW(hdc, txt, -1, &rc, fmt | DT_NOPREFIX);
    SelectObject(hdc, old);
}

static void draw_toggle_row(HDC hdc, GpGraphics *g, HitId id, int x, int y, int w, bool on,
                            bool danger, const wchar_t *title, const wchar_t *sub) {
    int h = S(sub && *sub ? 44 : 30);
    RECT rc = {x, y, x + w, y + h};
    add_hit(id, rc);
    bool hov = (g_app.hover_hit == id);
    if (hov) {
        draw_round_box(g, rc, (float)S(6), argb(255, V_RAISED), 0, 0);
    }

    // Vesper pill switch on right side (matching web/styles.css .switch)
    int sw_w = S(36), sw_h = S(20);
    int sw_x = x + w - sw_w - S(8);
    int sw_y = y + (h - sw_h) / 2;
    RECT sw_rc = {sw_x, sw_y, sw_x + sw_w, sw_y + sw_h};
    uint32_t track_col = on ? (danger ? V_REMOVED : 0xD2D2D2u) : 0x2C2C2Cu;
    draw_round_box(g, sw_rc, (float)(sw_h / 2), argb(255, track_col), 0, 0);

    int knob = S(14);
    int kx = on ? (sw_x + sw_w - knob - S(3)) : (sw_x + S(3));
    int ky = sw_y + (sw_h - knob) / 2;
    GpSolidFill *kbr = NULL;
    GdipCreateSolidFill(argb(255, on ? V_INK : 0xA8A8A8u), &kbr);
    GdipFillEllipse(g, kbr, (float)kx, (float)ky, (float)knob, (float)knob);
    GdipDeleteBrush(kbr);

    RECT trc = {x + S(8), y + S(5), sw_x - S(10), y + S(23)};
    draw_text_rc(hdc, g_app.f_body, on && danger ? V_REMOVED : V_TEXT, trc, title,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (sub && *sub) {
        RECT src = {x + S(8), y + S(22), sw_x - S(10), y + h - S(4)};
        draw_text_rc(hdc, g_app.f_small, V_MUTED, src, sub,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
}

typedef enum { BTN_PRIMARY, BTN_GHOST, BTN_DANGER } BtnStyle;

static void draw_button(HDC hdc, GpGraphics *g, HitId id, RECT rc, BtnStyle style,
                        const wchar_t *label) {
    add_hit(id, rc);
    bool hov = (g_app.hover_hit == id);
    ARGB bg = 0, bd = 0;
    uint32_t fg = V_TEXT;
    if (style == BTN_PRIMARY) {
        bg = argb(255, hov ? 0xE6E6E6u : V_TEXT);
        fg = V_INK;
    } else if (style == BTN_DANGER) {
        bg = argb(255, hov ? V_DANGER_HOV : V_DANGER_BG);
        bd = argb(255, V_DANGER_BD);
        fg = V_REMOVED;
    } else {
        bg = argb(255, hov ? V_RAISED : V_PANEL);
        bd = argb(255, V_BORDER);
        fg = hov ? V_TEXT : V_TEXT_SOFT;
    }
    draw_round_box(g, rc, (float)S(6), bg, bd, bd ? 1.0f : 0.0f);
    draw_text_rc(hdc, style == BTN_PRIMARY ? g_app.f_body_bold : g_app.f_body, fg, rc, label,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void draw_header(HDC hdc, GpGraphics *g, int pad, int cw, const wchar_t *title,
                        const wchar_t *badge, uint32_t badge_col, const wchar_t *subtitle) {
    // During the intro animation the emblem is drawn only by the animated overlay.
    // Drawing the static header emblem underneath made a duplicate appear in its final
    // slot before the falling emblem arrived.
    if (!g_app.intro_active) {
        draw_colosseum_mark(g, (float)pad, (float)S(22), (float)S(34), argb(235, V_TEXT));
    }
    RECT trc = {pad + S(44), S(20), pad + cw - S(140), S(44)};
    draw_text_rc(hdc, g_app.f_title, V_TEXT, trc, title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    if (badge && *badge) {
        RECT mrc = {0, 0, S(220), S(24)};
        HFONT old = (HFONT)SelectObject(hdc, g_app.f_mono_sm);
        DrawTextW(hdc, badge, -1, &mrc, DT_CALCRECT | DT_SINGLELINE);
        SelectObject(hdc, old);
        int bw = (mrc.right - mrc.left) + S(16);
        int bh = S(22);
        RECT brc = {pad + cw - bw, S(24), pad + cw, S(24) + bh};
        draw_round_box(g, brc, (float)S(4), argb(255, V_PANEL), argb(255, V_BORDER), 1.0f);
        draw_text_rc(hdc, g_app.f_mono_sm, badge_col, brc, badge,
                     DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    RECT ssrc = {pad + S(44), S(45), pad + cw, S(64)};
    draw_text_rc(hdc, g_app.f_sub, V_MUTED, ssrc, subtitle,
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    GpPen *sep = NULL;
    GdipCreatePen1(argb(255, V_HAIRLINE), 1.0f, 2, &sep);
    GdipDrawLine(g, sep, (float)pad, (float)S(74), (float)(pad + cw), (float)S(74));
    GdipDeletePen(sep);
}

static void paint_ui(HDC hdc, int w, int h) {
    g_app.hit_count = 0;

    // Fill background with Vesper --ink (#101010)
    RECT full = {0, 0, w, h};
    HBRUSH bgbr = CreateSolidBrush(rgb_to_cr(V_INK));
    FillRect(hdc, &full, bgbr);
    DeleteObject(bgbr);

    GpGraphics *g = NULL;
    GdipCreateFromHDC(hdc, &g);
    GdipSetSmoothingMode(g, 4 /*SmoothingModeAntiAlias*/);

    int pad = S(24);
    int cw = w - pad * 2;

    if (g_app.screen == SCREEN_INSTALL) {
        wchar_t cur_ver[64] = {0};
        bool rchecked = false;
        app_get_ver_snapshot(cur_ver, 64, &rchecked);
        wchar_t ver_badge[48];
        if (cur_ver[0]) {
            wfmt(ver_badge, 48, L"v%ls", cur_ver);
        } else if (!g_app.has_payload && !g_app.override_zip[0] && !rchecked) {
            wcsncpy(ver_badge, L"Checking...", 47);
            ver_badge[47] = L'\0';
        } else {
            wcsncpy(ver_badge, L"Latest", 47);
            ver_badge[47] = L'\0';
        }
        draw_header(hdc, g, pad, cw, L"Colosseum", ver_badge, V_ACCENT,
                    L"Colosseum Harness  ·  Terminal TUI, Local Web UI & Autonomous Agents");

        // Card 1: Install Location
        RECT c1 = {pad, S(90), pad + cw, S(178)};
        draw_round_box(g, c1, (float)S(8), argb(255, V_PANEL), argb(255, V_HAIRLINE), 1.0f);
        RECT l1 = {pad + S(14), S(100), pad + cw - S(14), S(120)};
        draw_text_rc(hdc, g_app.f_h2, V_TEXT_SOFT, l1, L"Install Location",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        int bw = S(86);
        RECT path_rc = {pad + S(14), S(128), pad + cw - S(14) - bw - S(8), S(162)};
        draw_round_box(g, path_rc, (float)S(6), argb(255, V_INK), argb(255, V_BORDER), 1.0f);
        RECT path_txt = {path_rc.left + S(10), path_rc.top, path_rc.right - S(10), path_rc.bottom};
        draw_text_rc(hdc, g_app.f_mono, V_TEXT, path_txt, g_app.install_dir,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);
        RECT br_rc = {path_rc.right + S(8), S(128), pad + cw - S(14), S(162)};
        draw_button(hdc, g, HIT_BROWSE, br_rc, BTN_GHOST, L"Browse...");

        // Card 2: Options
        RECT c2 = {pad, S(192), pad + cw, S(374)};
        draw_round_box(g, c2, (float)S(8), argb(255, V_PANEL), argb(255, V_HAIRLINE), 1.0f);
        RECT l2 = {pad + S(14), S(202), pad + cw - S(14), S(222)};
        draw_text_rc(hdc, g_app.f_h2, V_TEXT_SOFT, l2, L"Installation Options",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        draw_toggle_row(hdc, g, HIT_TOGGLE_PATH, pad + S(8), S(226), cw - S(16), g_app.opt_path,
                        false, L"Add colo to User PATH",
                        L"Run 'colo' from any terminal (automatically removed on uninstall)");
        draw_toggle_row(hdc, g, HIT_TOGGLE_STARTMENU, pad + S(8), S(274), cw - S(16),
                        g_app.opt_startmenu, false, L"Create Start Menu shortcuts",
                        L"Colosseum Terminal, Colosseum Web UI, and Uninstall");
        draw_toggle_row(hdc, g, HIT_TOGGLE_DESKTOP, pad + S(8), S(322), cw - S(16),
                        g_app.opt_desktop, false, L"Create Desktop shortcut",
                        L"Quick launch shortcut for Colosseum Web UI");

        // Footer note + buttons
        RECT note = {pad, S(388), pad + cw, S(408)};
        const wchar_t *note_txt =
            (g_app.has_payload || g_app.override_zip[0])
                ? L"Installs Colosseum Harness per-user (no admin required)."
                : L"Downloads and verifies the latest release from GitHub per-user (no admin required).";
        draw_text_rc(hdc, g_app.f_small, V_MUTED, note, note_txt,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        int btn_y = h - S(58), btn_h = S(36);
        RECT b_pri = {pad + cw - S(156), btn_y, pad + cw, btn_y + btn_h};
        RECT b_can = {b_pri.left - S(96), btn_y, b_pri.left - S(10), btn_y + btn_h};
        draw_button(hdc, g, HIT_BTN_CANCEL, b_can, BTN_GHOST, L"Cancel");
        draw_button(hdc, g, HIT_BTN_PRIMARY, b_pri, BTN_PRIMARY, L"Install Colosseum");
    } else if (g_app.screen == SCREEN_MANAGE) {
        wchar_t cur_ver[64] = {0};
        bool has_target = app_get_ver_snapshot(cur_ver, 64, NULL);
        bool same_ver = has_target && g_app.installed_ver[0] &&
                        (_wcsicmp(g_app.installed_ver, cur_ver) == 0);
        wchar_t badge[96];
        if (same_ver) {
            wfmt(badge, 96, L"v%ls installed", cur_ver);
        } else if (has_target && g_app.installed_ver[0]) {
            wfmt(badge, 96, L"v%ls -> v%ls", g_app.installed_ver, cur_ver);
        } else if (g_app.installed_ver[0]) {
            wfmt(badge, 96, L"v%ls installed", g_app.installed_ver);
        } else {
            wcsncpy(badge, L"Installed", 95);
            badge[95] = L'\0';
        }
        draw_header(hdc, g, pad, cw, L"Colosseum", badge, same_ver ? V_ADDED : V_ACCENT,
                    g_app.install_dir);

        // Card 1: Update / Reinstall
        RECT c1 = {pad, S(88), pad + cw, S(284)};
        draw_round_box(g, c1, (float)S(8), argb(255, V_PANEL), argb(255, V_HAIRLINE), 1.0f);
        RECT l1 = {pad + S(14), S(98), pad + cw - S(14), S(118)};
        draw_text_rc(hdc, g_app.f_h2, V_TEXT, l1,
                     same_ver ? L"Repair / Reinstall" : L"Update Installation",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT s1 = {pad + S(14), S(118), pad + cw - S(14), S(136)};
        draw_text_rc(hdc, g_app.f_small, V_MUTED, s1,
                     L"Updates native binaries & runtime libraries while preserving your settings and sessions.",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_toggle_row(hdc, g, HIT_TOGGLE_PATH, pad + S(8), S(140), cw - S(16), g_app.opt_path,
                        false, L"Add colo to User PATH",
                        L"Keep 'colo' available from any terminal");
        draw_toggle_row(hdc, g, HIT_TOGGLE_STARTMENU, pad + S(8), S(188), cw - S(16),
                        g_app.opt_startmenu, false, L"Update Start Menu shortcuts",
                        L"Colosseum Terminal, Colosseum Web UI, and Uninstall");
        draw_toggle_row(hdc, g, HIT_TOGGLE_DESKTOP, pad + S(8), S(236), cw - S(16),
                        g_app.opt_desktop, false, L"Create Desktop shortcut",
                        L"Quick launch shortcut for Colosseum Web UI");

        // Card 2: Uninstall
        RECT c2 = {pad, S(298), pad + cw, S(408)};
        draw_round_box(g, c2, (float)S(8), argb(255, V_PANEL), argb(255, V_DANGER_BD), 1.0f);
        RECT l2 = {pad + S(14), S(308), pad + cw - S(14), S(328)};
        draw_text_rc(hdc, g_app.f_h2, V_REMOVED, l2, L"Uninstall Colosseum",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT s2 = {pad + S(14), S(328), pad + cw - S(14), S(346)};
        draw_text_rc(hdc, g_app.f_small, V_MUTED, s2,
                     L"Removes installed binaries, shortcuts, and automatically cleans up User PATH.",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_toggle_row(hdc, g, HIT_TOGGLE_REMOVE_SETTINGS, pad + S(8), S(352), cw - S(16),
                        g_app.opt_remove_settings, true, L"Also remove settings",
                        L"Delete config, providers, themes, custom packs, MCP & sessions (%LOCALAPPDATA%\\colosseum)");

        // Footer buttons
        int btn_y = h - S(58), btn_h = S(36);
        RECT b_un = {pad, btn_y, pad + S(116), btn_y + btn_h};
        wchar_t pri_lbl[64];
        if (same_ver) {
            wfmt(pri_lbl, 64, L"Reinstall v%ls", cur_ver);
        } else if (has_target) {
            wfmt(pri_lbl, 64, L"Update to v%ls", cur_ver);
        } else {
            wcsncpy(pri_lbl, L"Update to latest", 63);
            pri_lbl[63] = L'\0';
        }
        RECT b_pri = {pad + cw - S(156), btn_y, pad + cw, btn_y + btn_h};
        RECT b_can = {b_pri.left - S(94), btn_y, b_pri.left - S(10), btn_y + btn_h};
        draw_button(hdc, g, HIT_BTN_UNINSTALL, b_un, BTN_DANGER, L"Uninstall");
        draw_button(hdc, g, HIT_BTN_CANCEL, b_can, BTN_GHOST, L"Cancel");
        draw_button(hdc, g, HIT_BTN_PRIMARY, b_pri, BTN_PRIMARY, pri_lbl);
    } else if (g_app.screen == SCREEN_UNINSTALL) {
        wchar_t badge[64];
        if (g_app.installed_ver[0]) {
            _snwprintf(badge, 64, L"v%ls", g_app.installed_ver);
        } else if (g_app.app_ver[0]) {
            _snwprintf(badge, 64, L"v%ls", g_app.app_ver);
        } else {
            wcsncpy(badge, L"Installed", 63);
            badge[63] = L'\0';
        }
        draw_header(hdc, g, pad, cw, L"Uninstall Colosseum", badge, V_REMOVED, g_app.install_dir);

        RECT c1 = {pad, S(94), pad + cw, S(286)};
        draw_round_box(g, c1, (float)S(8), argb(255, V_PANEL), argb(255, V_DANGER_BD), 1.0f);
        RECT l1 = {pad + S(16), S(108), pad + cw - S(16), S(130)};
        draw_text_rc(hdc, g_app.f_h2, V_TEXT, l1, L"The following items will be removed:",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT i1 = {pad + S(16), S(136), pad + cw - S(16), S(156)};
        draw_text_rc(hdc, g_app.f_body, V_TEXT_SOFT, i1,
                     L"•  Colosseum binaries, libcolocore, OpenTUI & LuaJIT runtime libraries",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT i2 = {pad + S(16), S(160), pad + cw - S(16), S(180)};
        draw_text_rc(hdc, g_app.f_body, V_TEXT_SOFT, i2,
                     L"•  User PATH entry, Start Menu & Desktop shortcuts",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT i3 = {pad + S(16), S(184), pad + cw - S(16), S(204)};
        draw_text_rc(hdc, g_app.f_body, V_TEXT_SOFT, i3,
                     L"•  Windows Installed Apps registration",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        GpPen *sep = NULL;
        GdipCreatePen1(argb(255, V_HAIRLINE), 1.0f, 2, &sep);
        GdipDrawLine(g, sep, (float)(pad + S(14)), (float)S(216), (float)(pad + cw - S(14)),
                     (float)S(216));
        GdipDeletePen(sep);

        draw_toggle_row(hdc, g, HIT_TOGGLE_REMOVE_SETTINGS, pad + S(8), S(228), cw - S(16),
                        g_app.opt_remove_settings, true, L"Also remove settings",
                        L"Delete config.ini, providers, themes, custom packs, MCP & sessions");

        RECT note = {pad, S(300), pad + cw, S(320)};
        draw_text_rc(hdc, g_app.f_mono_sm, V_MUTED, note, g_app.settings_dir,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);

        int btn_y = h - S(58), btn_h = S(36);
        RECT b_un = {pad + cw - S(168), btn_y, pad + cw, btn_y + btn_h};
        RECT b_can = {b_un.left - S(94), btn_y, b_un.left - S(10), btn_y + btn_h};
        draw_button(hdc, g, HIT_BTN_CANCEL, b_can, BTN_GHOST, L"Cancel");
        draw_button(hdc, g, HIT_BTN_UNINSTALL, b_un, BTN_DANGER, L"Uninstall Colosseum");
    } else if (g_app.screen == SCREEN_PROGRESS) {
        const wchar_t *ht = g_app.active_op == OP_UNINSTALL ? L"Uninstalling Colosseum"
                            : g_app.active_op == OP_UPDATE  ? L"Updating Colosseum"
                                                            : L"Installing Colosseum";
        draw_header(hdc, g, pad, cw, ht, L"working", V_ACCENT, g_app.install_dir);

        int pct = 0;
        wchar_t status[256] = {0};
        EnterCriticalSection(&g_app.cs);
        pct = g_app.progress_pct;
        wcsncpy(status, g_app.progress_text, 255);
        LeaveCriticalSection(&g_app.cs);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;

        RECT card = {pad, S(130), pad + cw, S(268)};
        draw_round_box(g, card, (float)S(8), argb(255, V_PANEL), argb(255, V_HAIRLINE), 1.0f);

        wchar_t pct_str[16];
        _snwprintf(pct_str, 16, L"%d%%", pct);
        RECT st_rc = {pad + S(18), S(156), pad + cw - S(80), S(180)};
        RECT pc_rc = {pad + cw - S(76), S(156), pad + cw - S(18), S(180)};
        draw_text_rc(hdc, g_app.f_body, V_TEXT, st_rc, status[0] ? status : L"Preparing...",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        draw_text_rc(hdc, g_app.f_mono, V_ACCENT, pc_rc, pct_str,
                     DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

        RECT bar_bg = {pad + S(18), S(196), pad + cw - S(18), S(206)};
        draw_round_box(g, bar_bg, (float)S(5), argb(255, V_RAISED), 0, 0);
        int fill_w = ((bar_bg.right - bar_bg.left) * pct) / 100;
        if (fill_w > S(6)) {
            RECT bar_fg = {bar_bg.left, bar_bg.top, bar_bg.left + fill_w, bar_bg.bottom};
            uint32_t col = g_app.active_op == OP_UNINSTALL ? V_REMOVED : V_ACCENT;
            draw_round_box(g, bar_fg, (float)S(5), argb(255, col), 0, 0);
        }

        RECT hint = {pad + S(18), S(222), pad + cw - S(18), S(244)};
        draw_text_rc(hdc, g_app.f_small, V_MUTED, hint, L"Please wait while files are processed...",
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    } else if (g_app.screen == SCREEN_DONE) {
        bool ok = g_app.op_ok;
        const wchar_t *title = L"Colosseum";
        const wchar_t *badge = ok ? L"complete" : L"error";
        if (ok) {
            title = g_app.active_op == OP_UNINSTALL ? L"Colosseum Uninstalled"
                    : g_app.active_op == OP_UPDATE  ? L"Colosseum Updated"
                                                    : L"Colosseum Installed";
        } else {
            title = L"Setup Failed";
        }
        draw_header(hdc, g, pad, cw, title, badge, ok ? V_ADDED : V_REMOVED, g_app.install_dir);

        RECT card = {pad, S(104), pad + cw, S(312)};
        draw_round_box(g, card, (float)S(8), argb(255, V_PANEL),
                       argb(255, ok ? V_HAIRLINE : V_DANGER_BD), 1.0f);

        if (ok && g_app.active_op != OP_UNINSTALL) {
            wchar_t cur_ver[64] = {0};
            app_get_ver_snapshot(cur_ver, 64, NULL);
            wchar_t s1[128];
            if (cur_ver[0]) {
                wfmt(s1, 128, L"Colosseum v%ls is ready to use.", cur_ver);
            } else {
                wcsncpy(s1, L"Colosseum is ready to use.", 127);
                s1[127] = L'\0';
            }
            RECT r1 = {pad + S(18), S(124), pad + cw - S(18), S(148)};
            draw_text_rc(hdc, g_app.f_h2, V_ADDED, r1, s1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            RECT r2 = {pad + S(18), S(156), pad + cw - S(18), S(178)};
            draw_text_rc(hdc, g_app.f_body, V_TEXT_SOFT, r2,
                         g_app.opt_path
                             ? L"•  Run 'colo' (TUI) or 'colo web' from any new terminal window"
                             : L"•  Installed native binary & runtime DLLs in bin\\colo.exe",
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            RECT r3 = {pad + S(18), S(180), pad + cw - S(18), S(202)};
            draw_text_rc(hdc, g_app.f_body, V_TEXT_SOFT, r3,
                         L"•  Uninstall or update anytime via Windows Settings or this setup",
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            GpPen *sep = NULL;
            GdipCreatePen1(argb(255, V_HAIRLINE), 1.0f, 2, &sep);
            GdipDrawLine(g, sep, (float)(pad + S(14)), (float)S(218), (float)(pad + cw - S(14)),
                         (float)S(218));
            GdipDeletePen(sep);

            draw_toggle_row(hdc, g, HIT_TOGGLE_LAUNCH, pad + S(8), S(234), cw - S(16),
                            g_app.opt_launch_webui, false, L"Launch Colosseum Web UI",
                            L"Start local server and open Colosseum in your default browser");
        } else if (ok && g_app.active_op == OP_UNINSTALL) {
            RECT r1 = {pad + S(18), S(126), pad + cw - S(18), S(150)};
            draw_text_rc(hdc, g_app.f_h2, V_ADDED, r1, L"Colosseum has been removed.",
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            RECT r2 = {pad + S(18), S(162), pad + cw - S(18), S(184)};
            draw_text_rc(hdc, g_app.f_body, V_TEXT_SOFT, r2,
                         L"•  Binaries, shortcuts, and User PATH entry were cleaned up.",
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            RECT r3 = {pad + S(18), S(188), pad + cw - S(18), S(210)};
            draw_text_rc(hdc, g_app.f_body, V_TEXT_SOFT, r3,
                         g_app.opt_remove_settings
                             ? L"•  User settings & session data (%LOCALAPPDATA%\\colosseum) were removed."
                             : L"•  Your settings & sessions in %LOCALAPPDATA%\\colosseum were kept.",
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        } else {
            RECT r1 = {pad + S(18), S(124), pad + cw - S(18), S(148)};
            draw_text_rc(hdc, g_app.f_h2, V_REMOVED, r1, L"Operation could not be completed",
                         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            RECT r2 = {pad + S(18), S(158), pad + cw - S(18), S(290)};
            draw_text_rc(hdc, g_app.f_body, V_TEXT_SOFT, r2,
                         g_app.op_error[0] ? g_app.op_error : L"Unknown installation error.",
                         DT_LEFT | DT_TOP | DT_WORDBREAK);
        }

        int btn_y = h - S(58), btn_h = S(36);
        RECT b_fin = {pad + cw - S(132), btn_y, pad + cw, btn_y + btn_h};
        draw_button(hdc, g, HIT_BTN_FINISH, b_fin, BTN_PRIMARY,
                    (ok && g_app.active_op != OP_UNINSTALL) ? L"Finish" : L"Close");
    }

    // Smooth Vesper launch animation overlay (emblem ring sweep + morph to header)
    if (g_app.intro_active) {
        float elapsed = (float)(GetTickCount64() - g_app.intro_start_ms);
        if (elapsed < 0.0f) elapsed = 0.0f;

        float morph_t = clamp01((elapsed - INTRO_STAGE1_MS) / (INTRO_TOTAL_MS - INTRO_STAGE1_MS));
        float morph_e = ease_in_out_cubic(morph_t);

        // 1. Obsidian veil fading smoothly to reveal the main installer UI beneath
        uint8_t veil_a = (uint8_t)(255.0f * (1.0f - morph_e));
        if (veil_a > 0) {
            GpSolidFill *veil = NULL;
            GdipCreateSolidFill(argb(veil_a, V_INK), &veil);
            GdipFillRectangle(g, veil, 0.0f, 0.0f, (float)w, (float)h);
            GdipDeleteBrush(veil);
        }

        // 2. Compute emblem position & size (centered during Stage 1 -> glides to header slot)
        float pop_e = ease_out_back(clamp01(elapsed / 420.0f));
        float base_sz = (float)S(88) * (0.80f + 0.20f * pop_e);
        float end_sz = (float)S(34);
        float cur_sz = base_sz + (end_sz - base_sz) * morph_e;

        float start_cx = (float)w * 0.5f;
        float start_cy = (float)h * 0.42f;
        float end_cx = (float)pad + end_sz * 0.5f;
        float end_cy = (float)S(22) + end_sz * 0.5f;
        float cur_cx = start_cx + (end_cx - start_cx) * morph_e;
        float cur_cy = start_cy + (end_cy - start_cy) * morph_e;

        // 3. Soft warm Vesper ambient halo + expanding ripple behind the centered emblem
        float halo_alpha = ease_out_cubic(clamp01(elapsed / 380.0f)) * (1.0f - morph_e);
        if (halo_alpha > 0.01f) {
            for (int ring_i = 0; ring_i < 4; ring_i++) {
                float rad = cur_sz * (0.72f + (float)ring_i * 0.28f);
                uint8_t ga = (uint8_t)((float)(16 - ring_i * 3) * halo_alpha);
                if (ga > 0) {
                    GpSolidFill *glow = NULL;
                    GdipCreateSolidFill(argb(ga, V_ACCENT), &glow);
                    GdipFillEllipse(g, glow, cur_cx - rad, cur_cy - rad, rad * 2.0f, rad * 2.0f);
                    GdipDeleteBrush(glow);
                }
            }
            // Subtle shockwave ring pulse
            float rip_t = clamp01((elapsed - 360.0f) / 620.0f);
            if (rip_t > 0.0f && rip_t < 1.0f) {
                float rip_e = ease_out_cubic(rip_t);
                float rip_r = cur_sz * (0.58f + 0.65f * rip_e);
                uint8_t rip_a = (uint8_t)(72.0f * (1.0f - rip_t) * (1.0f - morph_e));
                if (rip_a > 0) {
                    GpPen *rpen = NULL;
                    GdipCreatePen1(argb(rip_a, V_ACCENT), 1.5f, 2, &rpen);
                    GdipDrawEllipse(g, rpen, cur_cx - rip_r, cur_cy - rip_r, rip_r * 2.0f,
                                    rip_r * 2.0f);
                    GdipDeletePen(rpen);
                }
            }
        }

        // 4. Emblem with sweeping outer & counter-sweeping inner rings (#FFC799 -> #FFFFFF)
        float outer_sw = 360.0f * ease_out_cubic(clamp01((elapsed - 80.0f) / 520.0f));
        float inner_sw = 360.0f * ease_out_cubic(clamp01((elapsed - 220.0f) / 500.0f));
        float col_mix = ease_out_cubic(clamp01((elapsed - 460.0f) / 480.0f));
        uint32_t ring_rgb = lerp_rgb(V_ACCENT, V_TEXT, col_mix);
        uint8_t tile_a = (uint8_t)(255.0f * ease_out_cubic(clamp01(elapsed / 220.0f)));
        draw_colosseum_mark_animated(g, cur_cx - cur_sz * 0.5f, cur_cy - cur_sz * 0.5f, cur_sz,
                                     argb(242, ring_rgb), outer_sw, inner_sw, tile_a);

        // 5. Intro wordmark, animated accent divider, and tagline fading out during morph
        float txt_in = ease_out_cubic(clamp01((elapsed - 240.0f) / 380.0f));
        float txt_out = 1.0f - ease_out_cubic(clamp01(morph_t * 1.9f));
        float txt_vis = txt_in * txt_out;
        if (txt_vis > 0.02f) {
            int dy = (int)((1.0f - txt_in) * (float)S(12));
            uint32_t title_col = lerp_rgb(V_INK, V_TEXT, txt_vis);
            uint32_t sub_col = lerp_rgb(V_INK, V_MUTED, txt_vis);

            int ty = (int)(start_cy + (float)S(62)) + dy;
            RECT tr = {pad, ty, w - pad, ty + S(36)};
            draw_text_rc(hdc, g_app.f_intro_title, title_col, tr, L"Colosseum",
                         DT_CENTER | DT_VCENTER | DT_SINGLELINE);

            // Animated warm accent hairline rule sweeping from center
            float line_e = ease_out_cubic(clamp01((elapsed - 340.0f) / 380.0f)) * txt_out;
            float half_w = (float)S(64) * line_e;
            if (half_w > 1.0f) {
                GpPen *apen = NULL;
                GdipCreatePen1(argb((uint8_t)(210.0f * txt_vis), V_ACCENT), 1.5f, 2, &apen);
                float ly = (float)(ty + S(40));
                GdipDrawLine(g, apen, start_cx - half_w, ly, start_cx + half_w, ly);
                GdipDeletePen(apen);
            }

            const wchar_t *sub_lbl =
                g_app.screen == SCREEN_UNINSTALL
                    ? L"Uninstall Wizard"
                    : g_app.already_installed ? L"Manage & Update Installation"
                                              : L"AI Agent Harness  ·  Setup";
            RECT sr = {pad, ty + S(48), w - pad, ty + S(70)};
            draw_text_rc(hdc, g_app.f_sub, sub_col, sr, sub_lbl,
                         DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    GdipDeleteGraphics(g);
}

// ---------- Window Interaction & Folder Picker ----------

static void browse_install_dir(HWND hwnd) {
    BROWSEINFOW bi = {0};
    bi.hwndOwner = hwnd;
    bi.lpszTitle = L"Choose Colosseum installation folder";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
    if (pidl) {
        wchar_t chosen[MAX_PATH] = {0};
        if (SHGetPathFromIDListW(pidl, chosen) && chosen[0]) {
            trim_trailing_slash(chosen);
            // Append \Colosseum if user picked a generic parent folder like Programs
            const wchar_t *tail = wcsrchr(chosen, L'\\');
            if (!tail || _wcsicmp(tail + 1, L"Colosseum") != 0) {
                _snwprintf(g_app.install_dir, MAX_PATH, L"%ls\\Colosseum", chosen);
            } else {
                wcsncpy(g_app.install_dir, chosen, MAX_PATH - 1);
            }
            InvalidateRect(hwnd, NULL, FALSE);
        }
        CoTaskMemFree(pidl);
    }
}

static void start_operation(OperationKind op) {
    g_app.active_op = op;
    g_app.screen = SCREEN_PROGRESS;
    g_app.progress_pct = 0;
    wcsncpy(g_app.progress_text, L"Starting...", 255);
    InvalidateRect(g_app.hwnd, NULL, FALSE);
    HANDLE th = CreateThread(NULL, 0, worker_thread_fn, NULL, 0, NULL);
    if (!th) {
        EnterCriticalSection(&g_app.cs);
        g_app.op_ok = false;
        wcsncpy(g_app.op_error, L"Failed to start worker thread.", 511);
        LeaveCriticalSection(&g_app.cs);
        g_app.screen = SCREEN_DONE;
        InvalidateRect(g_app.hwnd, NULL, FALSE);
        return;
    }
    CloseHandle(th);
}

static HitId hit_test_pt(int x, int y) {
    POINT pt = {x, y};
    for (int i = g_app.hit_count - 1; i >= 0; i--) {
        if (PtInRect(&g_app.hits[i].rc, pt)) {
            return g_app.hits[i].id;
        }
    }
    return HIT_NONE;
}

static void handle_click(HitId id) {
    switch (id) {
    case HIT_BROWSE:
        browse_install_dir(g_app.hwnd);
        break;
    case HIT_TOGGLE_PATH:
        g_app.opt_path = !g_app.opt_path;
        InvalidateRect(g_app.hwnd, NULL, FALSE);
        break;
    case HIT_TOGGLE_STARTMENU:
        g_app.opt_startmenu = !g_app.opt_startmenu;
        InvalidateRect(g_app.hwnd, NULL, FALSE);
        break;
    case HIT_TOGGLE_DESKTOP:
        g_app.opt_desktop = !g_app.opt_desktop;
        InvalidateRect(g_app.hwnd, NULL, FALSE);
        break;
    case HIT_TOGGLE_REMOVE_SETTINGS:
        g_app.opt_remove_settings = !g_app.opt_remove_settings;
        InvalidateRect(g_app.hwnd, NULL, FALSE);
        break;
    case HIT_TOGGLE_LAUNCH:
        g_app.opt_launch_webui = !g_app.opt_launch_webui;
        InvalidateRect(g_app.hwnd, NULL, FALSE);
        break;
    case HIT_BTN_CANCEL:
        DestroyWindow(g_app.hwnd);
        break;
    case HIT_BTN_PRIMARY:
        start_operation(g_app.already_installed ? OP_UPDATE : OP_INSTALL);
        break;
    case HIT_BTN_UNINSTALL:
        start_operation(OP_UNINSTALL);
        break;
    case HIT_BTN_FINISH:
        if (g_app.op_ok && g_app.active_op != OP_UNINSTALL && g_app.opt_launch_webui) {
            wchar_t colo_exe[MAX_PATH], user_home[MAX_PATH] = {0};
            _snwprintf(colo_exe, MAX_PATH, L"%ls\\bin\\colo.exe", g_app.install_dir);
            SHGetFolderPathW(NULL, CSIDL_PROFILE, NULL, 0, user_home);
            ShellExecuteW(NULL, L"open", colo_exe, L"serve --open",
                          user_home[0] ? user_home : g_app.install_dir, SW_SHOWNORMAL);
        }
        DestroyWindow(g_app.hwnd);
        break;
    default:
        break;
    }
}

static void destroy_fonts(void) {
    HFONT *all[] = {&g_app.f_title, &g_app.f_intro_title, &g_app.f_sub,
                    &g_app.f_h2,    &g_app.f_body,        &g_app.f_body_bold,
                    &g_app.f_small, &g_app.f_mono,        &g_app.f_mono_sm};
    for (size_t i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
        if (*all[i]) {
            DeleteObject(*all[i]);
            *all[i] = NULL;
        }
    }
}

static void create_fonts(void) {
    g_app.f_title = CreateFontW(-S(21), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                CLEARTYPE_QUALITY, 0, L"Segoe UI Variable Display");
    if (!g_app.f_title) {
        g_app.f_title = CreateFontW(-S(21), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                    CLEARTYPE_QUALITY, 0, L"Segoe UI");
    }
    g_app.f_intro_title = CreateFontW(-S(27), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                      CLEARTYPE_QUALITY, 0, L"Segoe UI Variable Display");
    if (!g_app.f_intro_title) {
        g_app.f_intro_title = CreateFontW(-S(27), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0,
                                          0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    }
    g_app.f_sub = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                              CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.f_h2 = CreateFontW(-S(13), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                             CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.f_body = CreateFontW(-S(13), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                               CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.f_body_bold = CreateFontW(-S(13), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                    CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.f_small = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_app.f_mono = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                               CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    g_app.f_mono_sm = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                  CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
}

static void finish_intro_animation(HWND hwnd) {
    if (!g_app.intro_active) return;
    g_app.intro_active = false;
    KillTimer(hwnd, TIMER_INTRO);
    if (g_app.layered_active) {
        SetLayeredWindowAttributes(hwnd, 0, 255, LWA_ALPHA);
        LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex & ~WS_EX_LAYERED);
        g_app.layered_active = false;
    }
    InvalidateRect(hwnd, NULL, FALSE);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TIMER:
        if (wp == TIMER_INTRO) {
            float elapsed = (float)(GetTickCount64() - g_app.intro_start_ms);
            if (g_app.layered_active) {
                float a_t = ease_out_cubic(clamp01(elapsed / 240.0f));
                BYTE alpha = (BYTE)(a_t * 255.0f + 0.5f);
                SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA);
            }
            if (elapsed >= INTRO_TOTAL_MS) {
                finish_intro_animation(hwnd);
            } else {
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        int w = rc.right - rc.left, h = rc.bottom - rc.top;
        HDC mem = CreateCompatibleDC(hdc);
        HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
        HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
        paint_ui(mem, w, h);
        BitBlt(hdc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        if (g_app.intro_active) return 0;
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        HitId h = hit_test_pt(x, y);
        if (h != g_app.hover_hit) {
            g_app.hover_hit = h;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        TRACKMOUSEEVENT tme = {.cbSize = sizeof tme, .dwFlags = TME_LEAVE, .hwndTrack = hwnd};
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_app.hover_hit != HIT_NONE) {
            g_app.hover_hit = HIT_NONE;
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_app.hover_hit != HIT_NONE) {
            SetCursor(LoadCursorW(NULL, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_LBUTTONUP: {
        if (g_app.intro_active) {
            finish_intro_animation(hwnd);
            return 0;
        }
        int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        HitId id = hit_test_pt(x, y);
        if (id != HIT_NONE) handle_click(id);
        return 0;
    }
    case WM_KEYDOWN:
        if (g_app.intro_active) {
            finish_intro_animation(hwnd);
            return 0;
        }
        if (wp == VK_ESCAPE && g_app.screen != SCREEN_PROGRESS) {
            DestroyWindow(hwnd);
            return 0;
        }
        if (wp == VK_RETURN) {
            if (g_app.screen == SCREEN_INSTALL || g_app.screen == SCREEN_MANAGE) {
                handle_click(HIT_BTN_PRIMARY);
            } else if (g_app.screen == SCREEN_UNINSTALL) {
                handle_click(HIT_BTN_UNINSTALL);
            } else if (g_app.screen == SCREEN_DONE) {
                handle_click(HIT_BTN_FINISH);
            }
            return 0;
        }
        return 0;
    case WM_APP_PROGRESS:
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_APP_META: {
        wchar_t wtitle[128];
        if (g_app.app_ver[0]) {
            _snwprintf(wtitle, 128, L"Colosseum v%ls Setup", g_app.app_ver);
        } else {
            wcsncpy(wtitle, L"Colosseum Setup", 127);
            wtitle[127] = L'\0';
        }
        SetWindowTextW(hwnd, wtitle);
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    }
    case WM_APP_FINISHED:
        g_app.screen = SCREEN_DONE;
        InvalidateRect(hwnd, NULL, FALSE);
        return 0;
    case WM_CLOSE:
        if (g_app.screen == SCREEN_PROGRESS) return 0; // Don't abort mid-write
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        destroy_fonts();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void schedule_delete_path(const wchar_t *path, bool is_dir) {
    if (!path || !*path) return;
    size_t len = wcslen(path);
    if (len < 4 || len >= MAX_PATH || wcschr(path, L'"') != NULL || wcschr(path, L'%') != NULL ||
        wcschr(path, L'&') != NULL || wcschr(path, L'|') != NULL || wcschr(path, L'^') != NULL) {
        return;
    }
    wchar_t cmd[MAX_PATH * 2];
    if (is_dir) {
        if (!wfmt(cmd, MAX_PATH * 2,
                  L"cmd.exe /d /c ping 127.0.0.1 -n 2 >nul & rmdir /s /q \"%ls\"", path)) {
            return;
        }
    } else {
        if (!wfmt(cmd, MAX_PATH * 2,
                  L"cmd.exe /d /c ping 127.0.0.1 -n 2 >nul & del /f /q \"%ls\"", path)) {
            return;
        }
    }
    STARTUPINFOW si = {.cb = sizeof si, .dwFlags = STARTF_USESHOWWINDOW, .wShowWindow = SW_HIDE};
    PROCESS_INFORMATION pi = {0};
    if (CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
}

// If running Uninstall.exe from inside $INSTDIR, copy self to %TEMP% and relaunch so $INSTDIR can be deleted completely!
static bool relaunch_from_temp_if_inside_instdir(const wchar_t *inst_dir, bool console_mode,
                                                  bool silent, bool verbose, bool assume_yes,
                                                  bool remove_settings, int *exit_code_out) {
    if (exit_code_out) *exit_code_out = 0;
    size_t dlen = wcslen(inst_dir);
    if (dlen == 0) return false;
    if (_wcsnicmp(g_app.exe_path, inst_dir, dlen) != 0) return false;
    if (g_app.exe_path[dlen] != L'\\' && g_app.exe_path[dlen] != L'/') return false;

    wchar_t tmp_dir[MAX_PATH], tmp_exe[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp_dir);
    _snwprintf(tmp_exe, MAX_PATH, L"%ls\\colosseum-uninstall-%lu.exe", tmp_dir,
               (unsigned long)GetCurrentProcessId());
    if (!CopyFileW(g_app.exe_path, tmp_exe, FALSE)) return false;

    // In console/silent mode, move our own running image out of inst_dir on NTFS so the child can
    // remove inst_dir completely without waiting on an open file handle.
    bool sync_wait = console_mode || silent;
    wchar_t parent_tmp[MAX_PATH] = {0};
    bool moved_parent = false;
    if (sync_wait) {
        _snwprintf(parent_tmp, MAX_PATH, L"%ls\\colosseum-uninst-parent-%lu.exe", tmp_dir,
                   (unsigned long)GetCurrentProcessId());
        if (MoveFileExW(g_app.exe_path, parent_tmp, MOVEFILE_REPLACE_EXISTING)) {
            moved_parent = true;
        }
    }

    wchar_t cmd[MAX_PATH * 4];
    _snwprintf(cmd, MAX_PATH * 4, L"\"%ls\" --uninstall --instdir \"%ls\" --self-delete%ls%ls%ls%ls%ls",
               tmp_exe, inst_dir, console_mode ? L" --console" : L"",
               silent ? L" --silent" : L"", verbose ? L" --verbose" : L"",
               assume_yes ? L" --yes" : L"", remove_settings ? L" --remove-settings" : L"");
    STARTUPINFOW si = {.cb = sizeof si};
    if (sync_wait) {
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    }
    PROCESS_INFORMATION pi = {0};
    if (CreateProcessW(NULL, cmd, NULL, NULL, sync_wait ? TRUE : FALSE, 0, NULL, tmp_dir, &si,
                       &pi)) {
        if (sync_wait) {
            WaitForSingleObject(pi.hProcess, INFINITE);
            DWORD ec = 0;
            if (GetExitCodeProcess(pi.hProcess, &ec) && exit_code_out) {
                *exit_code_out = (int)ec;
            }
            if (moved_parent) {
                schedule_delete_path(parent_tmp, false);
            } else if (dir_exists(inst_dir)) {
                schedule_delete_path(inst_dir, true);
            }
        }
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }
    if (moved_parent) {
        MoveFileExW(parent_tmp, g_app.exe_path, MOVEFILE_REPLACE_EXISTING);
    }
    DeleteFileW(tmp_exe);
    return false;
}

static void schedule_self_delete(void) {
    schedule_delete_path(g_app.exe_path, false);
}

static bool pack_sfx_archive(const wchar_t *stub_path, const wchar_t *zip_path,
                             const wchar_t *out_path) {
    HANDLE hs = CreateFileW(stub_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    HANDLE hz = CreateFileW(zip_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (hs == INVALID_HANDLE_VALUE || hz == INVALID_HANDLE_VALUE) {
        if (hs != INVALID_HANDLE_VALUE) CloseHandle(hs);
        if (hz != INVALID_HANDLE_VALUE) CloseHandle(hz);
        return false;
    }
    HANDLE ho = CreateFileW(out_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_NORMAL, NULL);
    if (ho == INVALID_HANDLE_VALUE) {
        CloseHandle(hs);
        CloseHandle(hz);
        return false;
    }
    uint8_t buf[65536];
    uint64_t stub_sz = 0, zip_sz = 0;
    DWORD got = 0, wr = 0;
    bool ok = true;
    while (ok && ReadFile(hs, buf, sizeof buf, &got, NULL) && got > 0) {
        ok = WriteFile(ho, buf, got, &wr, NULL) && wr == got;
        stub_sz += got;
    }
    while (ok && ReadFile(hz, buf, sizeof buf, &got, NULL) && got > 0) {
        ok = WriteFile(ho, buf, got, &wr, NULL) && wr == got;
        zip_sz += got;
    }
    if (ok) {
        SfxFooter foot;
        memcpy(foot.magic, SFX_MAGIC, 8);
        foot.payload_offset = stub_sz;
        foot.payload_size = zip_sz;
        ok = WriteFile(ho, &foot, sizeof foot, &wr, NULL) && wr == sizeof foot;
    }
    CloseHandle(ho);
    CloseHandle(hz);
    CloseHandle(hs);
    return ok;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE hPrev, LPWSTR lpCmdLine, int nCmdShow) {
    (void)hPrev;
    (void)lpCmdLine;
    InitializeCriticalSection(&g_app.cs);
    GetModuleFileNameW(NULL, g_app.exe_path, MAX_PATH);
    utf8_to_wide(APP_VERSION, g_app.app_ver, 64);

    // Support `--pack-sfx <payload.zip> <out-setup.exe>` for zero-dependency CI/local packaging.
    int pre_argc = 0;
    LPWSTR *pre_argv = CommandLineToArgvW(GetCommandLineW(), &pre_argc);
    if (pre_argv && pre_argc == 4 && _wcsicmp(pre_argv[1], L"--pack-sfx") == 0) {
        bool packed = pack_sfx_archive(g_app.exe_path, pre_argv[2], pre_argv[3]);
        LocalFree(pre_argv);
        DeleteCriticalSection(&g_app.cs);
        return packed ? 0 : 1;
    }
    if (pre_argv) LocalFree(pre_argv);

    detect_sfx_payload(&g_app);

    // Parse CLI flags
    bool cli_uninstall = false, cli_silent = false, cli_install = false;
    bool cli_console = false, cli_verbose = false, cli_yes = false;
    bool cli_help = false, cli_print_ver = false, cli_launch = false;
    bool cli_no_path = false, cli_no_sm = false, cli_desktop = false, cli_no_desktop = false;
    bool cli_rm_settings = false;
    wchar_t cli_dir[MAX_PATH] = {0};

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; i < argc; i++) {
        if (_wcsicmp(argv[i], L"--uninstall") == 0 || _wcsicmp(argv[i], L"/uninstall") == 0 ||
            wcscmp(argv[i], L"-u") == 0) {
            cli_uninstall = true;
        } else if (_wcsicmp(argv[i], L"--install") == 0 || _wcsicmp(argv[i], L"/install") == 0) {
            cli_install = true;
        } else if (_wcsicmp(argv[i], L"--console") == 0 || _wcsicmp(argv[i], L"--cli") == 0 ||
                   wcscmp(argv[i], L"-c") == 0) {
            cli_console = true;
        } else if (_wcsicmp(argv[i], L"--silent") == 0 || _wcsicmp(argv[i], L"--quiet") == 0 ||
                   wcscmp(argv[i], L"-s") == 0 || wcscmp(argv[i], L"-q") == 0 ||
                   _wcsicmp(argv[i], L"/S") == 0 || _wcsicmp(argv[i], L"/Q") == 0 ||
                   _wcsicmp(argv[i], L"/quiet") == 0 || _wcsicmp(argv[i], L"/verysilent") == 0) {
            cli_silent = true;
        } else if (_wcsicmp(argv[i], L"--verbose") == 0 || wcscmp(argv[i], L"-v") == 0) {
            cli_verbose = true;
        } else if (_wcsicmp(argv[i], L"--yes") == 0 || wcscmp(argv[i], L"-y") == 0) {
            cli_yes = true;
        } else if (_wcsicmp(argv[i], L"--help") == 0 || wcscmp(argv[i], L"-h") == 0 ||
                   wcscmp(argv[i], L"/?") == 0) {
            cli_help = true;
        } else if (wcscmp(argv[i], L"-V") == 0) {
            cli_print_ver = true;
        } else if (_wcsicmp(argv[i], L"--launch") == 0) {
            cli_launch = true;
        } else if (_wcsicmp(argv[i], L"--no-path") == 0) {
            cli_no_path = true;
        } else if (_wcsicmp(argv[i], L"--no-startmenu") == 0) {
            cli_no_sm = true;
        } else if (_wcsicmp(argv[i], L"--desktop") == 0) {
            cli_desktop = true;
        } else if (_wcsicmp(argv[i], L"--no-desktop") == 0) {
            cli_no_desktop = true;
        } else if (_wcsicmp(argv[i], L"--remove-settings") == 0 ||
                   _wcsicmp(argv[i], L"--purge") == 0) {
            cli_rm_settings = true;
        } else if (_wcsicmp(argv[i], L"--self-delete") == 0) {
            g_app.self_delete = true;
        } else if ((_wcsicmp(argv[i], L"--dir") == 0 || _wcsicmp(argv[i], L"--instdir") == 0) &&
                   i + 1 < argc) {
            wcsncpy(cli_dir, argv[++i], MAX_PATH - 1);
        } else if (_wcsnicmp(argv[i], L"/D=", 3) == 0 && argv[i][3]) {
            wcsncpy(cli_dir, argv[i] + 3, MAX_PATH - 1);
        } else if (_wcsicmp(argv[i], L"--zip") == 0 && i + 1 < argc) {
            wcsncpy(g_app.override_zip, argv[++i], MAX_PATH - 1);
        } else if (_wcsicmp(argv[i], L"--url") == 0 && i + 1 < argc) {
            wcsncpy(g_app.override_url, argv[++i], 1023);
        } else if (_wcsicmp(argv[i], L"--version") == 0) {
            if (i + 1 < argc && argv[i + 1][0] != L'-' && argv[i + 1][0] != L'/') {
                wcsncpy(g_app.app_ver, argv[++i], 63);
            } else {
                cli_print_ver = true;
            }
        }
    }
    if (argv) LocalFree(argv);

    // Auto-enter uninstall mode ONLY when launched as Uninstall.exe (unless --install was passed).
    const wchar_t *exe_leaf = wcsrchr(g_app.exe_path, L'\\');
    bool is_uninst_exe = exe_leaf && _wcsicmp(exe_leaf + 1, L"Uninstall.exe") == 0;
    if (is_uninst_exe && !cli_install) {
        cli_uninstall = true;
    }

    if (cli_help) {
        con_init();
        con_print_usage(cli_uninstall || is_uninst_exe);
        DeleteCriticalSection(&g_app.cs);
        return 0;
    }
    if (cli_print_ver) {
        con_init();
        con_printf(false, L"%ls\n", g_app.app_ver[0] ? g_app.app_ver : L"latest");
        DeleteCriticalSection(&g_app.cs);
        return 0;
    }

    detect_existing_install(&g_app, cli_dir[0] ? cli_dir : NULL);
    if (cli_no_path) g_app.opt_path = false;
    if (cli_no_sm) g_app.opt_startmenu = false;
    if (cli_desktop) g_app.opt_desktop = true;
    if (cli_no_desktop) g_app.opt_desktop = false;
    if (cli_rm_settings) g_app.opt_remove_settings = true;
    g_app.console_mode = cli_console;
    g_app.silent_mode = cli_silent;
    g_app.verbose_mode = cli_verbose;
    g_app.assume_yes = cli_yes;
    g_app.last_con_pct = -1;

    if (cli_console || cli_silent) {
        con_init();
    }

    int relaunch_ec = 0;
    if (cli_uninstall && relaunch_from_temp_if_inside_instdir(
                             g_app.install_dir, cli_console, cli_silent, cli_verbose, cli_yes,
                             g_app.opt_remove_settings, &relaunch_ec)) {
        DeleteCriticalSection(&g_app.cs);
        return relaunch_ec;
    }

    // Console or silent unattended mode (no GUI window created)
    if (cli_console || cli_silent) {
        bool do_uninst = cli_uninstall && !cli_install;
        if (cli_console && !cli_silent) {
            if (do_uninst) {
                con_printf(false, L"Colosseum Uninstaller\n  Directory: %ls\n  Settings:  %ls\n",
                           g_app.install_dir,
                           g_app.opt_remove_settings ? L"REMOVE (purge)" : L"Keep");
                if (!cli_yes && !con_confirm_yes(L"Proceed with uninstall? [y/N]: ")) {
                    con_printf(false, L"Cancelled.\n");
                    DeleteCriticalSection(&g_app.cs);
                    return 1;
                }
            } else {
                con_printf(false,
                           L"Colosseum Setup%ls%ls\n  Directory: %ls\n  PATH: %ls · Start Menu: %ls · Desktop: %ls\n",
                           g_app.app_ver[0] ? L" v" : L"", g_app.app_ver, g_app.install_dir,
                           g_app.opt_path ? L"yes" : L"no",
                           g_app.opt_startmenu ? L"yes" : L"no",
                           g_app.opt_desktop ? L"yes" : L"no");
            }
        }
        wchar_t err[512] = {0};
        bool ok = do_uninst ? run_uninstall(err, 512) : run_install_or_update(err, 512);
        if (!ok) {
            con_printf(true, L"Error: %ls\n", err[0] ? err : L"Operation failed.");
        } else {
            if (!do_uninst && cli_launch) {
                wchar_t colo_exe[MAX_PATH];
                _snwprintf(colo_exe, MAX_PATH, L"%ls\\bin\\colo.exe", g_app.install_dir);
                ShellExecuteW(NULL, L"open", colo_exe, L"serve --open", NULL, SW_SHOWNORMAL);
            }
            if (cli_console || cli_verbose) {
                if (do_uninst) {
                    con_printf(false, L"Colosseum uninstalled.\n");
                } else {
                    con_printf(false, L"Installed Colosseum%ls%ls to %ls\nRun: colo  |  colo web\n",
                               g_app.app_ver[0] ? L" v" : L"", g_app.app_ver, g_app.install_dir);
                }
            }
        }
        if (g_app.self_delete) schedule_self_delete();
        DeleteCriticalSection(&g_app.cs);
        return ok ? 0 : 1;
    }

    // Start GDI+
    ULONG_PTR gdiplus_tok = 0;
    GdiplusStartupInput gsi = {.GdiplusVersion = 1};
    GdiplusStartup(&gdiplus_tok, &gsi, NULL);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    // DPI detection
    HDC sdc = GetDC(NULL);
    g_app.dpi = sdc ? GetDeviceCaps(sdc, LOGPIXELSX) : 96;
    if (sdc) ReleaseDC(NULL, sdc);
    if (g_app.dpi < 96) g_app.dpi = 96;

    create_fonts();
    g_app.screen = cli_uninstall ? SCREEN_UNINSTALL
                   : g_app.already_installed ? SCREEN_MANAGE
                                             : SCREEN_INSTALL;

    WNDCLASSEXW wc = {.cbSize = sizeof wc,
                      .style = CS_HREDRAW | CS_VREDRAW,
                      .lpfnWndProc = wnd_proc,
                      .hInstance = hInst,
                      .hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1)),
                      .hCursor = LoadCursorW(NULL, IDC_ARROW),
                      .lpszClassName = L"ColosseumVesperSetupWnd"};
    RegisterClassExW(&wc);

    int cw = S(560), ch = S(478);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT wr = {0, 0, cw, ch};
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    RECT work = {0};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    int wx = work.left + ((work.right - work.left) - ww) / 2;
    int wy = work.top + ((work.bottom - work.top) - wh) / 2;

    wchar_t wtitle[128];
    if (g_app.app_ver[0]) {
        _snwprintf(wtitle, 128, L"Colosseum v%ls Setup", g_app.app_ver);
    } else {
        wcsncpy(wtitle, L"Colosseum Setup", 127);
        wtitle[127] = L'\0';
    }
    g_app.hwnd = CreateWindowExW(WS_EX_LAYERED, wc.lpszClassName, wtitle, style, wx, wy, ww, wh,
                                 NULL, NULL, hInst, NULL);
    if (!g_app.hwnd) {
        GdiplusShutdown(gdiplus_tok);
        CoUninitialize();
        DeleteCriticalSection(&g_app.cs);
        return 1;
    }

    // Native Windows 10/11 dark title bar matching Vesper #101010!
    BOOL dark = TRUE;
    DwmSetWindowAttribute(g_app.hwnd, 20 /*DWMWA_USE_IMMERSIVE_DARK_MODE*/, &dark, sizeof dark);
    COLORREF cap_col = rgb_to_cr(V_INK);
    COLORREF txt_col = rgb_to_cr(V_TEXT);
    COLORREF bd_col = rgb_to_cr(V_BORDER);
    DwmSetWindowAttribute(g_app.hwnd, 35 /*DWMWA_CAPTION_COLOR*/, &cap_col, sizeof cap_col);
    DwmSetWindowAttribute(g_app.hwnd, 36 /*DWMWA_TEXT_COLOR*/, &txt_col, sizeof txt_col);
    DwmSetWindowAttribute(g_app.hwnd, 34 /*DWMWA_BORDER_COLOR*/, &bd_col, sizeof bd_col);

    // Start smooth Vesper fade-in + emblem ring sweep launch animation
    g_app.intro_active = true;
    g_app.layered_active = true;
    g_app.intro_start_ms = GetTickCount64();
    SetLayeredWindowAttributes(g_app.hwnd, 0, 0, LWA_ALPHA);
    SetTimer(g_app.hwnd, TIMER_INTRO, 16, NULL);

    ShowWindow(g_app.hwnd, nCmdShow);
    UpdateWindow(g_app.hwnd);

    // For online setup, probe GitHub Releases in the background to display the live latest version.
    if (!cli_uninstall && !g_app.has_payload && !g_app.override_zip[0] && !g_app.override_url[0]) {
        g_app.probe_thread = CreateThread(NULL, 0, version_probe_thread, NULL, 0, NULL);
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (g_app.probe_thread) {
        WaitForSingleObject(g_app.probe_thread, INFINITE);
        CloseHandle(g_app.probe_thread);
        g_app.probe_thread = NULL;
    }
    destroy_fonts();
    if (g_app.self_delete) schedule_self_delete();
    GdiplusShutdown(gdiplus_tok);
    CoUninitialize();
    DeleteCriticalSection(&g_app.cs);
    return 0;
}
