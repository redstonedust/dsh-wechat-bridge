/**
 * test-input-target.c —— winput 的自测靶子：一个带输入框的小窗口。
 *
 * 按回车时把输入框内容写进 argv[1] 指定的文件，供测试断言「文字真的进了输入框」。
 * 不需要微信、不需要记事本，行为可控。
 *
 * 用法: test-input-target.exe <out-file> [标题，默认 dsh-winput-target]
 */
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <stdio.h>

static HWND gEdit;
static HWND gWindow;
static wchar_t gOutPath[MAX_PATH];

static void dumpEdit(void) {
    int len = GetWindowTextLengthW(gEdit);
    if (len < 0) len = 0;
    wchar_t *buffer = (wchar_t *)calloc((size_t)len + 2, sizeof(wchar_t));
    if (!buffer) return;
    GetWindowTextW(gEdit, buffer, len + 1);
    FILE *file = _wfopen(gOutPath, L"wb");
    if (file) {
        /* UTF-8 输出，带一个长度前缀方便断言 */
        int wide = (int)wcslen(buffer);
        int need = WideCharToMultiByte(CP_UTF8, 0, buffer, wide, NULL, 0, NULL, NULL);
        char *utf8 = (char *)calloc((size_t)need + 1, 1);
        if (utf8) {
            WideCharToMultiByte(CP_UTF8, 0, buffer, wide, utf8, need, NULL, NULL);
            fprintf(file, "%d\n%s", wide, utf8);
            free(utf8);
        }
        fclose(file);
    }
    free(buffer);
}

static LRESULT CALLBACK wndProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_CREATE) {
        gEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
                                WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_AUTOVSCROLL | WS_VSCROLL,
                                10, 10, 460, 160, window, (HMENU)1001, GetModuleHandleW(NULL), NULL);
        return 0;
    }
    if (message == WM_COMMAND && LOWORD(wParam) == 1001) {
        if (HIWORD(wParam) == EN_CHANGE) SetTimer(window, 1, 250, NULL);
        if (HIWORD(wParam) == EN_UPDATE) SetTimer(window, 1, 250, NULL);
    }
    if (message == WM_TIMER) {
        KillTimer(window, 1);
        dumpEdit();
        return 0;
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: test-input-target.exe <out-file> [title]\n");
        return 1;
    }
    wcsncpy(gOutPath, argv[1], MAX_PATH - 1);
    const wchar_t *title = (argc >= 3) ? argv[2] : L"dsh-winput-target";

    WNDCLASSW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.lpfnWndProc = wndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"DshWinputTarget";
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW(&wc);

    gWindow = CreateWindowExW(0, L"DshWinputTarget", title, WS_OVERLAPPEDWINDOW,
                              CW_USEDEFAULT, CW_USEDEFAULT, 520, 240,
                              NULL, NULL, wc.hInstance, NULL);
    if (!gWindow) return 2;
    ShowWindow(gWindow, SW_SHOW);
    UpdateWindow(gWindow);
    /* 让窗口先有焦点，测试里 winput 会再抢一次 */
    SetForegroundWindow(gWindow);
    SetFocus(gEdit);
    printf("pid=%lu title=%ls\r\n", GetCurrentProcessId(), title);
    fflush(stdout);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
