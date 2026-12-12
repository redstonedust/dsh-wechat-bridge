/**
 * test-sqlite-target.c —— 自测靶子：把一个 SQLite 库文件整份读进堆里并保持存活。
 *
 * 用来验证「内存里的明文 SQLite 页能不能被 memscan 抓到、再被 sqlcarve 拼回可查询的库」，
 * 不需要微信、不需要登录、随时可重跑。
 *
 * 用法: test-sqlite-target.exe <db 文件> [存活秒数，默认 60]
 */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: test-sqlite-target.exe <db-file> [seconds]\n");
        return 1;
    }
    int seconds = (argc >= 3) ? _wtoi(argv[2]) : 60;
    HANDLE file = CreateFileW(argv[1], GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "cannot open db file: %lu\n", GetLastError());
        return 2;
    }
    LARGE_INTEGER size;
    if (!GetFileSizeEx(file, &size) || size.QuadPart <= 0) {
        CloseHandle(file);
        return 3;
    }
    /* 故意用 HeapAlloc 而不是 mmap：模拟 sqlite 页缓存（私有内存，memscan 只扫非映像区） */
    HANDLE heap = GetProcessHeap();
    unsigned char *buffer = (unsigned char *)HeapAlloc(heap, 0, (SIZE_T)size.QuadPart);
    if (!buffer) {
        CloseHandle(file);
        return 4;
    }
    DWORD read = 0;
    ReadFile(file, buffer, (DWORD)size.QuadPart, &read, NULL);
    CloseHandle(file);

    /* 校验确实是一份 SQLite 库，顺便让首字节落地 */
    if (read < 100 || memcmp(buffer, "SQLite format 3\0", 16) != 0) {
        fprintf(stderr, "not a sqlite db\n");
        HeapFree(heap, 0, buffer);
        return 5;
    }
    printf("pid=%lu bytes=%lu ready\n", GetCurrentProcessId(), read);
    fflush(stdout);
    Sleep((DWORD)seconds * 1000);
    HeapFree(heap, 0, buffer);
    return 0;
}
