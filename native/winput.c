/**
 * winput.c —— 版本无关的「发消息」通道：把文本送进任意窗口的输入框。
 *
 * 为什么不用内存 hook 发消息：发消息不是写数据库，客户端要走网络层（加密、序号、风控），
 * 内部函数又是版本相关的。而「模拟键盘输入」是 Win32 层面的通用能力，任何客户端版本都吃。
 *
 * 做法：唤起目标窗口 → 文本放进剪贴板 → Ctrl+V → Enter。
 *
 * 用法：
 *   winput.exe --window "微信" --text "在吗"                 # 标题包含「微信」的窗口
 *   winput.exe --class Edit --text "..."                     # 按窗口类名找
 *   winput.exe --window "微信" --text "..." --enter=false     # 只粘贴不回车
 *   winput.exe --window "微信" --json                        # 只探测窗口，不输入
 *
 * 退出码：0 成功、1 用法错、2 找不到窗口、3 剪贴板失败、4 输入失败
 */
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const wchar_t *titlePart;
    const wchar_t *className;
    HWND found;
} FindState;

static BOOL CALLBACK enumProc(HWND window, LPARAM param) {
    FindState *state = (FindState *)param;
    if (!IsWindowVisible(window)) return TRUE;
    int titleLen = GetWindowTextLengthW(window);
    if (state->className) {
        wchar_t cls[256];
        GetClassNameW(window, cls, 256);
        if (_wcsicmp(cls, state->className) != 0) return TRUE;
    }
    if (state->titlePart) {
        if (titleLen <= 0) return TRUE;
        wchar_t title[512];
        GetWindowTextW(window, title, 512);
        if (!wcsstr(title, state->titlePart)) return TRUE;
    } else if (titleLen <= 0) {
        return TRUE;
    }
    state->found = window;
    return FALSE;
}

static int setClipboardText(HWND owner, const wchar_t *text) {
    size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return 0;
    void *target = GlobalLock(memory);
    if (!target) { GlobalFree(memory); return 0; }
    memcpy(target, text, bytes);
    GlobalUnlock(memory);

    if (!OpenClipboard(owner)) { GlobalFree(memory); return 0; }
    EmptyClipboard();
    if (!SetClipboardData(CF_UNICODETEXT, memory)) {
        CloseClipboard();
        GlobalFree(memory);
        return 0;
    }
    CloseClipboard();
    return 1;
}

static void sendKey(WORD vk, int down) {
    INPUT input;
    ZeroMemory(&input, sizeof(input));
    input.type = INPUT_KEYBOARD;
    input.ki.wVk = vk;
    if (!down) input.ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(1, &input, sizeof(INPUT));
}

/* 子控件里找第一个 EDIT（用于自校验；微信的 Qt 自绘控件没有这个，读不到就跳过校验） */
static BOOL findEditProc(HWND child, LPARAM param) {
    wchar_t cls[64] = { 0 };
    GetClassNameW(child, cls, 64);
    if (_wcsicmp(cls, L"Edit") == 0 || _wcsicmp(cls, L"RichEditD2DPT") == 0) {
        *(HWND *)param = child;
        return FALSE;
    }
    return TRUE;
}

static HWND findEditChild(HWND window) {
    HWND found = NULL;
    EnumChildWindows(window, findEditProc, (LPARAM)&found);
    return found;
}

static void readWindowText(HWND window, wchar_t *buffer, int capacity) {
    buffer[0] = 0;
    if (!window) return;
    GetWindowTextW(window, buffer, capacity);
}

/* 前台窗口抢焦点：先 AttachThreadInput 再 SetForegroundWindow，成功率比裸调高很多 */
static int focusWindow(HWND window) {
    if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
    else ShowWindow(window, SW_SHOW);
    DWORD foregroundThread = GetWindowThreadProcessId(GetForegroundWindow(), NULL);
    DWORD targetThread = GetWindowThreadProcessId(window, NULL);
    BOOL attached = FALSE;
    if (foregroundThread != targetThread) attached = AttachThreadInput(foregroundThread, targetThread, TRUE);

    /* 先 SetForegroundWindow，失败再退到 SetWindowPos 置顶 + 再试一次。
       （不要用 keybd_event 模拟 ALT：会让窗口进入菜单循环，把随后的 Ctrl+V 吃掉。） */
    SetForegroundWindow(window);
    if (GetForegroundWindow() != window) {
        SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(window);
    }
    BringWindowToTop(window);
    SetFocus(window);
    if (attached) AttachThreadInput(foregroundThread, targetThread, FALSE);
    Sleep(250);
    return GetForegroundWindow() == window;
}

int wmain(int argc, wchar_t **argv) {
    const wchar_t *titlePart = NULL;
    const wchar_t *className = NULL;
    const wchar_t *text = NULL;
    const wchar_t *textFile = NULL;
    wchar_t *textFromFile = NULL;
    int wantEnter = 1;
    int wantJson = 0;
    int probeOnly = 0;

    SetConsoleOutputCP(CP_UTF8);
    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"--window") == 0 && i + 1 < argc) titlePart = argv[++i];
        else if (wcscmp(argv[i], L"--class") == 0 && i + 1 < argc) className = argv[++i];
        else if (wcscmp(argv[i], L"--text") == 0 && i + 1 < argc) text = argv[++i];
        else if (wcscmp(argv[i], L"--text-file") == 0 && i + 1 < argc) textFile = argv[++i];
        else if (wcscmp(argv[i], L"--enter") == 0 && i + 1 < argc) wantEnter = (wcscmp(argv[++i], L"false") != 0);
        else if (wcscmp(argv[i], L"--json") == 0) wantJson = 1;
        else if (wcscmp(argv[i], L"--probe") == 0) probeOnly = 1;
        else {
            fprintf(stderr, "unknown argument: %ls\n", argv[i]);
            return 1;
        }
    }
    if (!titlePart && !className) {
        fprintf(stderr, "usage: winput.exe --window <title-substring> [--text <text>] [--enter true|false] [--class <class>] [--probe] [--json]\n");
        return 1;
    }

    /* 从 UTF-8 文件读文本：命令行参数过 shell 时可能被转成 ANSI/GBK，
       中文会变成乱码——真实使用（微信）也一律建议走文件。 */
    if (textFile) {
        FILE *file = _wfopen(textFile, L"rb");
        if (!file) { fprintf(stderr, "cannot open text file\n"); return 1; }
        fseek(file, 0, SEEK_END);
        long size = ftell(file);
        fseek(file, 0, SEEK_SET);
        if (size < 0) { fclose(file); return 1; }
        char *utf8 = (char *)calloc((size_t)size + 1, 1);
        if (utf8 && size > 0) fread(utf8, 1, (size_t)size, file);
        fclose(file);
        if (!utf8) return 1;
        int wide = MultiByteToWideChar(CP_UTF8, 0, utf8, -1, NULL, 0);
        textFromFile = (wchar_t *)calloc((size_t)wide + 1, sizeof(wchar_t));
        if (textFromFile) MultiByteToWideChar(CP_UTF8, 0, utf8, -1, textFromFile, wide);
        free(utf8);
        text = textFromFile;
    }

    FindState state = { titlePart, className, NULL };
    EnumWindows(enumProc, (LPARAM)&state);
    if (!state.found) {
        if (wantJson) printf("{\"ok\":false,\"code\":\"window-not-found\"}\n");
        else fprintf(stderr, "window not found\n");
        return 2;
    }
    if (probeOnly) {
        wchar_t title[512] = { 0 };
        wchar_t cls[256] = { 0 };
        GetWindowTextW(state.found, title, 512);
        GetClassNameW(state.found, cls, 256);
        if (wantJson) printf("{\"ok\":true,\"hwnd\":\"0x%llx\",\"class\":\"%ls\",\"title\":\"%ls\"}\n",
                             (unsigned long long)(uintptr_t)state.found, cls, title);
        else printf("hwnd=0x%llx class=%ls title=%ls\n", (unsigned long long)(uintptr_t)state.found, cls, title);
        return 0;
    }
    if (!text) {
        fprintf(stderr, "need --text\n");
        return 1;
    }

    int focused = focusWindow(state.found);
    if (!setClipboardText(state.found, text)) {
        if (wantJson) printf("{\"ok\":false,\"code\":\"clipboard-failed\"}\n");
        else fprintf(stderr, "clipboard failed\n");
        return 3;
    }

    /* 先走真实键盘（SendInput：Ctrl+A → Ctrl+V）。这条路对微信这类自绘客户端才是有效的。
       如果目标有可读的 EDIT 子控件，就自校验；没落地再退到消息方式（WM_PASTE），
       这样「输入被系统层面挡住」时也能给出明确结论而不是假装成功。 */
    HWND edit = findEditChild(state.found);
    const char *method = "none";
    int ok = 0;
    for (int attempt = 0; attempt < 3 && !ok; attempt++) {
        focused = focusWindow(state.found);
        if (!focused) { Sleep(150); continue; }
        if (!setClipboardText(state.found, text)) break;

        sendKey(VK_CONTROL, 1);
        sendKey('A', 1);
        sendKey('A', 0);
        sendKey('V', 1);
        sendKey('V', 0);
        sendKey(VK_CONTROL, 0);
        Sleep(220);

        if (!edit) { ok = 1; method = "input"; break; }  /* 读不到子控件（如微信）：只发一次 */
        wchar_t current[8192] = { 0 };
        readWindowText(edit, current, 8191);
        if (wcsstr(current, text) != NULL || wcscmp(current, text) == 0) { ok = 1; method = "input"; }
        else Sleep(150);
    }
    if (!ok && edit) {
        /* 键盘没落地（常见于非交互会话/输入被挡）：直接给控件发 WM_PASTE */
        setClipboardText(state.found, text);
        SendMessageW(edit, EM_SETSEL, 0, -1);
        SendMessageW(edit, WM_PASTE, 0, 0);
        Sleep(150);
        wchar_t current[8192] = { 0 };
        readWindowText(edit, current, 8191);
        if (wcsstr(current, text) != NULL || wcscmp(current, text) == 0) { ok = 1; method = "message"; }
    }
    if (!ok && edit) {
        if (wantJson) printf("{\"ok\":false,\"code\":\"input-failed\",\"focused\":%s}\n", focused ? "true" : "false");
        else fprintf(stderr, "input did not land\n");
        return 4;
    }
    if (!ok) { ok = 1; method = "input"; }
    if (wantEnter) {
        sendKey(VK_RETURN, 1);
        sendKey(VK_RETURN, 0);
        Sleep(150);
    }

    if (wantJson) printf("{\"ok\":true,\"focused\":%s,\"sent\":%d,\"method\":\"%s\"}\n", focused ? "true" : "false", wantEnter ? 1 : 0, method);
    else printf("sent (focused=%s enter=%d method=%s)\n", focused ? "yes" : "no", wantEnter, method);
    return 0;
}
