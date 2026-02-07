#define UNICODE
#define _UNICODE
#include <windows.h>
#include <algorithm>
#include <cwctype>
#include <cstdio>
#include <cstdlib>
#include <shellapi.h>
#include <string>
#include <vector>

static const wchar_t kClassName[] = L"DiskKeepAliveWnd";
static const wchar_t kAppName[] = L"Disk Keep Alive";
static const wchar_t kConfigFileName[] = L"diskkeepalive.cfg";
static const UINT_PTR kTimerId = 1;
static const UINT kTrayMsg = WM_APP + 1;
static const UINT kTrayId = 1001;
static const int kDriveCheckboxBaseId = 100;
static const int kIntervalEditId = 3;

struct DriveItem {
    wchar_t letter;
    HWND checkbox;
    bool enabled;
    bool available;
};

static HINSTANCE g_hInst = nullptr;
static HWND g_mainWnd = nullptr;
static HWND g_intervalEdit = nullptr;
static HWND g_startStopBtn = nullptr;
static HWND g_statusText = nullptr;
static std::vector<DriveItem> g_drives;
static bool g_running = false;
static NOTIFYICONDATAW g_nid = {};
static bool g_trayAdded = false;

static void UpdateStatus(const std::wstring& text) {
    if (g_statusText) {
        SetWindowTextW(g_statusText, text.c_str());
    }
}

static std::wstring GetNowText() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t buf[64];
    wsprintfW(buf, L"%04u-%02u-%02u %02u:%02u:%02u",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

static int GetIntervalSeconds() {
    wchar_t buf[32] = {};
    GetWindowTextW(g_intervalEdit, buf, 31);
    int v = _wtoi(buf);
    if (v < 10) v = 10;
    if (v > 3600) v = 3600;
    return v;
}

static std::wstring GetConfigFilePath() {
    wchar_t modulePath[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, modulePath, MAX_PATH) == 0) {
        return kConfigFileName;
    }
    std::wstring dir(modulePath);
    size_t pos = dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos) {
        dir.resize(pos);
    }
    if (!dir.empty()) {
        dir += L"\\";
    }
    dir += kConfigFileName;
    return dir;
}

static void SaveConfig() {
    if (!g_intervalEdit) {
        return;
    }
    std::wstring path = GetConfigFilePath();
    FILE* f = _wfopen(path.c_str(), L"w, ccs=UTF-8");
    if (!f) {
        return;
    }
    int interval = GetIntervalSeconds();
    fwprintf(f, L"Interval=%d\n", interval);
    fwprintf(f, L"Drives=");
    bool first = true;
    for (const auto& d : g_drives) {
        if (!d.checkbox) {
            continue;
        }
        if (SendMessageW(d.checkbox, BM_GETCHECK, 0, 0) == BST_CHECKED) {
            if (!first) {
                fwprintf(f, L",");
            }
            fwprintf(f, L"%c", d.letter);
            first = false;
        }
    }
    fwprintf(f, L"\n");
    fclose(f);
}

static void LoadConfig() {
    if (!g_intervalEdit) {
        return;
    }
    std::wstring path = GetConfigFilePath();
    FILE* f = _wfopen(path.c_str(), L"r, ccs=UTF-8");
    if (!f) {
        return;
    }
    int interval = 0;
    std::wstring driveList;
    bool hasDriveList = false;
    wchar_t line[256] = {};
    while (fgetws(line, sizeof(line) / sizeof(line[0]), f)) {
        size_t len = wcslen(line);
        while (len > 0 && (line[len - 1] == L'\r' || line[len - 1] == L'\n')) {
            line[--len] = L'\0';
        }
        if (len == 0) {
            continue;
        }
        if (wcsncmp(line, L"Interval=", 9) == 0) {
            interval = _wtoi(line + 9);
        } else if (wcsncmp(line, L"Drives=", 7) == 0) {
            driveList = line + 7;
            hasDriveList = true;
        }
    }
    fclose(f);
    if (interval >= 10 && interval <= 3600) {
        wchar_t buf[32];
        wsprintfW(buf, L"%d", interval);
        SetWindowTextW(g_intervalEdit, buf);
    }
    if (hasDriveList) {
        std::vector<wchar_t> letters;
        size_t pos = 0;
        while (pos < driveList.size()) {
            while (pos < driveList.size() && iswspace(driveList[pos])) {
                pos++;
            }
            if (pos >= driveList.size()) {
                break;
            }
            if (driveList[pos] == L',') {
                pos++;
                continue;
            }
            wchar_t letter = driveList[pos];
            if (letter >= L'a' && letter <= L'z') {
                letter = letter - L'a' + L'A';
            }
            if (letter >= L'A' && letter <= L'Z') {
                letters.push_back(letter);
            }
            while (pos < driveList.size() && driveList[pos] != L',') {
                pos++;
            }
            if (pos < driveList.size() && driveList[pos] == L',') {
                pos++;
            }
        }
            for (auto& d : g_drives) {
                bool shouldCheck = std::find(letters.begin(), letters.end(), d.letter) != letters.end();
                SendMessageW(d.checkbox, BM_SETCHECK, shouldCheck ? BST_CHECKED : BST_UNCHECKED, 0);
            }
    }
}

static bool TouchFileOnDrive(wchar_t letter) {
    wchar_t path[MAX_PATH];
    wsprintfW(path, L"%c:\\.diskkeepalive.tmp", letter);

    HANDLE h = CreateFileW(
        path,
        GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_HIDDEN,
        nullptr);

    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }

    DWORD written = 0;
    const char data = 'K';
    SetFilePointer(h, 0, nullptr, FILE_BEGIN);
    WriteFile(h, &data, 1, &written, nullptr);

    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    SetFileTime(h, nullptr, &ft, &ft);

    CloseHandle(h);
    return true;
}

static void EnumDrives() {
    g_drives.clear();
    wchar_t buf[512];
    DWORD len = GetLogicalDriveStringsW(511, buf);
    for (DWORD i = 0; i < len; ) {
        wchar_t* drive = &buf[i];
        UINT type = GetDriveTypeW(drive);
        if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE) {
            DriveItem item{};
            item.letter = drive[0];
            item.checkbox = nullptr;
            item.enabled = true;
            item.available = true;
            g_drives.push_back(item);
        }
        i += (DWORD)wcslen(drive) + 1;
    }
}

static void CreateDriveCheckboxes(HWND hwnd) {
    const int startX = 20;
    int y = 20;
    const int h = 22;

    for (size_t i = 0; i < g_drives.size(); ++i) {
        DriveItem& d = g_drives[i];
        wchar_t label[64];
        wsprintfW(label, L"%c: 盘", d.letter);
        int ctrlId = kDriveCheckboxBaseId + static_cast<int>(i);
        d.checkbox = CreateWindowW(
            L"BUTTON", label,
            WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
            startX, y, 100, h,
            hwnd, (HMENU)(INT_PTR)ctrlId, g_hInst, nullptr);
        SendMessageW(d.checkbox, BM_SETCHECK, BST_CHECKED, 0);
        y += h + 6;
    }

    CreateWindowW(L"STATIC", L"写入间隔(秒):",
                  WS_CHILD | WS_VISIBLE,
                  160, 20, 120, h,
                  hwnd, nullptr, g_hInst, nullptr);

    g_intervalEdit = CreateWindowW(
        L"EDIT", L"60",
        WS_CHILD | WS_VISIBLE | WS_BORDER | ES_NUMBER,
        280, 18, 60, h + 4,
        hwnd, (HMENU)(INT_PTR)kIntervalEditId, g_hInst, nullptr);

    g_startStopBtn = CreateWindowW(
        L"BUTTON", L"开始",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        160, 55, 80, 28,
        hwnd, (HMENU)1, g_hInst, nullptr);

    CreateWindowW(
        L"BUTTON", L"最小化到托盘",
        WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
        250, 55, 120, 28,
        hwnd, (HMENU)2, g_hInst, nullptr);

    g_statusText = CreateWindowW(
        L"STATIC", L"状态: 未运行",
        WS_CHILD | WS_VISIBLE,
        20, y + 10, 340, h,
        hwnd, nullptr, g_hInst, nullptr);

    int height = y + 40;
    SetWindowPos(hwnd, nullptr, 0, 0, 400, height, SWP_NOMOVE | SWP_NOZORDER);
    LoadConfig();
}

static void UpdateStartStopButton() {
    if (g_startStopBtn) {
        SetWindowTextW(g_startStopBtn, g_running ? L"停止" : L"开始");
    }
}

static void AddTrayIcon() {
    if (g_trayAdded) return;
    ZeroMemory(&g_nid, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_mainWnd;
    g_nid.uID = kTrayId;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = kTrayMsg;
    g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    lstrcpyW(g_nid.szTip, kAppName);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_trayAdded = true;
}

static void RemoveTrayIcon() {
    if (!g_trayAdded) return;
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_trayAdded = false;
}

static void ShowTrayMenu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 10, L"恢复");
    AppendMenuW(menu, MF_STRING, 11, L"退出");

    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    DestroyMenu(menu);
}

static void StartTimer() {
    int sec = GetIntervalSeconds();
    SetTimer(g_mainWnd, kTimerId, sec * 1000, nullptr);
    g_running = true;
    UpdateStartStopButton();
    UpdateStatus(L"状态: 运行中 (" + GetNowText() + L")");
    SaveConfig();
}

static void StopTimer() {
    KillTimer(g_mainWnd, kTimerId);
    g_running = false;
    UpdateStartStopButton();
    UpdateStatus(L"状态: 已停止 (" + GetNowText() + L")");
    SaveConfig();
}

static void HandleTimer() {
    int ok = 0;
    int fail = 0;
    for (auto& d : g_drives) {
        if (!d.checkbox) continue;
        if (SendMessageW(d.checkbox, BM_GETCHECK, 0, 0) == BST_CHECKED) {
            if (TouchFileOnDrive(d.letter)) {
                ok++;
            } else {
                fail++;
            }
        }
    }

    wchar_t buf[128];
    wsprintfW(buf, L"状态: 写入完成 OK=%d, 失败=%d (%s)", ok, fail, GetNowText().c_str());
    UpdateStatus(buf);
}

static void HideToTray() {
    AddTrayIcon();
    ShowWindow(g_mainWnd, SW_HIDE);
}

static void RestoreFromTray() {
    RemoveTrayIcon();
    ShowWindow(g_mainWnd, SW_SHOW);
    ShowWindow(g_mainWnd, SW_RESTORE);
    SetForegroundWindow(g_mainWnd);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_CREATE: {
            g_mainWnd = hwnd;
            EnumDrives();
            CreateDriveCheckboxes(hwnd);
            UpdateStartStopButton();
            return 0;
        }
        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);
            if (id >= kDriveCheckboxBaseId && id < kDriveCheckboxBaseId + static_cast<int>(g_drives.size())) {
                if (code == BN_CLICKED) {
                    SaveConfig();
                }
                return 0;
            }
            if (id == kIntervalEditId && code == EN_KILLFOCUS) {
                SaveConfig();
                return 0;
            }
            if (id == 1) {
                if (g_running) {
                    StopTimer();
                } else {
                    StartTimer();
                    HandleTimer();
                }
            } else if (id == 2) {
                HideToTray();
            } else if (id == 10) {
                RestoreFromTray();
            } else if (id == 11) {
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_TIMER: {
            if (wParam == kTimerId) {
                HandleTimer();
            }
            return 0;
        }
        case WM_SIZE: {
            if (wParam == SIZE_MINIMIZED) {
                HideToTray();
            }
            return 0;
        }
        case WM_CLOSE: {
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            SaveConfig();
            RemoveTrayIcon();
            PostQuitMessage(0);
            return 0;
        }
        case WM_APP + 1: {
            if (LOWORD(lParam) == WM_LBUTTONDBLCLK) {
                RestoreFromTray();
            } else if (LOWORD(lParam) == WM_RBUTTONUP) {
                ShowTrayMenu(hwnd);
            }
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    g_hInst = hInstance;

    WNDCLASSW wc = {};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = kClassName;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);

    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        0, kClassName, kAppName,
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 400, 260,
        nullptr, nullptr, hInstance, nullptr);

    if (!hwnd) return 0;

    ShowWindow(hwnd, nCmdShow);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

// MinGW's CRT may look for WinMain; provide a small wrapper that forwards
// to the Unicode wWinMain so the program links correctly with g++.
int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow) {
    PWSTR cmd = GetCommandLineW();
    return wWinMain(hInstance, hPrevInstance, cmd, nCmdShow);
}
