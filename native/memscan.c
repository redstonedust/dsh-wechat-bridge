/**
 * memscan.c —— 在目标进程的已提交内存里找 SQLite 数据库页（解密后的明文页）。
 *
 * 为什么这么做：Weixin 4.x 把 SQLite+SQLCipher 静态链进 Weixin.dll，没有可 hook 的导出符号。
 * 但数据库页在 sqlite 页缓存里必然是明文——只要把明文页捞出来，就能离线拼出一个只读库。
 * 这一步不需要知道微信版本、不需要找内部偏移，所以对任何版本都成立。
 *
 * 用法：
 *   memscan.exe --pid 1234                       # 只统计
 *   memscan.exe --pid 1234 --dump out.bin --json # 把候选页写进 out.bin（含 8 字节头：偏移+长度）
 *   memscan.exe --process Weixin --json
 *
 * 输出（--json 时 stdout 只有一行）：
 *   {"ok":true,"pid":1234,"regions":812,"scannedBytes":123456789,"headers":3,
 *    "pages":[{"address":"0x...","pageSize":4096,"pageNo":1,"type":13}],"dump":"out.bin"}
 *
 * 页头校验（尽量严，避免把随机数据当库）：
 *   - 偏移 0..15 = "SQLite format 3\0"
 *   - 页大小 = 512|1024|2048|4096|8192|16384|32768|65536（大端 16 位，1 表示 65536）
 *   - 头部 100 处（第 1 页）或在页内 b-tree 页头处的类型 ∈ {2,5,10,13}
 */

#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <locale.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#define MAX_PAGES 4096

typedef struct {
    uintptr_t address;
    uint32_t pageSize;
    uint32_t pageNo;
    int type;
} PageHit;

static int verbose = 0;
static int wantJson = 0;

static int validPageSize(uint32_t size) {
    switch (size) {
        case 512: case 1024: case 2048: case 4096:
        case 8192: case 16384: case 32768: case 65536: return 1;
        default: return 0;
    }
}

/* 读大端 16 位 */
static uint32_t be16(const unsigned char *p) {
    return ((uint32_t)p[0] << 8) | p[1];
}

static uint32_t be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static DWORD findProcessByName(const wchar_t *name, DWORD *outPid) {
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W entry;
    entry.dwSize = sizeof(entry);
    DWORD found = 0;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, name) == 0) {
                *outPid = entry.th32ProcessID;
                found = 1;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return found;
}

int wmain(int argc, wchar_t **argv) {
    DWORD pid = 0;
    const wchar_t *dumpPath = NULL;
    const wchar_t *processName = NULL;
    int window = 1;

    for (int i = 1; i < argc; i++) {
        if (wcscmp(argv[i], L"--pid") == 0 && i + 1 < argc) pid = (DWORD)_wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--process") == 0 && i + 1 < argc) processName = argv[++i];
        else if (wcscmp(argv[i], L"--dump") == 0 && i + 1 < argc) dumpPath = argv[++i];
        else if (wcscmp(argv[i], L"--window") == 0 && i + 1 < argc) window = _wtoi(argv[++i]);
        else if (wcscmp(argv[i], L"--json") == 0) wantJson = 1;
        else if (wcscmp(argv[i], L"-v") == 0) verbose = 1;
        else {
            fwprintf(stderr, L"unknown argument: %s\n", argv[i]);
            return 1;
        }
    }

    SetConsoleOutputCP(CP_UTF8);
    if (pid == 0 && processName) {
        if (!findProcessByName(processName, &pid)) {
            if (wantJson) printf("{\"ok\":false,\"code\":\"process-not-found\",\"pid\":0}\n");
            else fprintf(stderr, "process not found: %ls\n", processName);
            return 2;
        }
    }
    if (pid == 0) {
        fprintf(stderr, "usage: memscan.exe --pid <pid> | --process <name> [--dump <file>] [--json] [-v]\n");
        return 1;
    }

    HANDLE target = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!target) {
        if (wantJson) printf("{\"ok\":false,\"code\":\"open-process-failed\",\"pid\":%lu,\"error\":%lu}\n", pid, GetLastError());
        else fprintf(stderr, "OpenProcess failed: %lu\n", GetLastError());
        return 3;
    }

    FILE *dump = NULL;
    if (dumpPath) {
        dump = _wfopen(dumpPath, L"wb");
        if (!dump) {
            CloseHandle(target);
            fprintf(stderr, "cannot open dump file\n");
            return 4;
        }
    }

    PageHit hits[MAX_PAGES];
    int hitCount = 0;
    unsigned long long scanned = 0;
    unsigned long long headers = 0;
    int regions = 0;

    MEMORY_BASIC_INFORMATION info;
    unsigned char *address = NULL;
    while (VirtualQueryEx(target, address, &info, sizeof(info)) == sizeof(info)) {
        unsigned char *base = (unsigned char *)info.BaseAddress;
        SIZE_T size = info.RegionSize;
        int readable = (info.State == MEM_COMMIT) &&
                       (info.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) &&
                       !(info.Protect & PAGE_GUARD);
        if (readable && info.Type != MEM_IMAGE) {
            unsigned char *buffer = (unsigned char *)malloc(size);
            if (buffer) {
                SIZE_T read = 0;
                if (ReadProcessMemory(target, base, buffer, size, &read) && read > 0) {
                    regions++;
                    scanned += read;
                    for (SIZE_T offset = 0; offset + 100 <= read; offset++) {
                        if (memcmp(buffer + offset, "SQLite format 3\0", 16) != 0) continue;
                        if (offset + 108 > read) break;
                        uint32_t rawSize = be16(buffer + offset + 16);
                        uint32_t pageSize = (rawSize == 1) ? 65536 : rawSize;
                        if (!validPageSize(pageSize)) continue;
                        if (buffer[offset + 18] != 1 || buffer[offset + 19] != 1) continue; /* 文件格式版本 */
                        int type = buffer[offset + 100]; /* 第 1 页的文件头之后就是 b-tree 页头 */
                        if (type != 13 && type != 2 && type != 5 && type != 10) continue;
                        headers++;
                        if (hitCount < MAX_PAGES) {
                            hits[hitCount].address = (uintptr_t)(base + offset);
                            hits[hitCount].pageSize = pageSize;
                            hits[hitCount].pageNo = 1;
                            hits[hitCount].type = type;
                            hitCount++;
                            if (verbose) fprintf(stderr, "header at %p pageSize=%lu type=%d\n", (void *)(base + offset), pageSize, type);
                        }
                    }
                }
                free(buffer);
            }
        }
        address = base + size;
        if (address < base) break;
    }

    /* 把每个命中地址附近的一整页 dump 出去（默认第 1 页大小），供 Node 侧解析 */
    if (dump) {
        if (window < 1) window = 1;
        if (window > 4096) window = 4096;
        for (int i = 0; i < hitCount; i++) {
            uint32_t pageSize = hits[i].pageSize;
            /* 多 dump 几页：真实库的页序不一定连续，多给几页让 Node 侧有得挑 */
            uint64_t want = (uint64_t)pageSize * (uint64_t)window;
            if (want > 64ull * 1024 * 1024) want = 64ull * 1024 * 1024;
            unsigned char *page = (unsigned char *)malloc((size_t)want);
            SIZE_T read = 0;
            int ok = 0;
            /* 命中点可能贴着区域尾部：按页往回退，直到能整段读出来 */
            for (uint64_t tryBytes = want; page && tryBytes >= pageSize; tryBytes -= pageSize) {
                read = 0;
                if (ReadProcessMemory(target, (void *)hits[i].address, page, (SIZE_T)tryBytes, &read) && read > 0) {
                    ok = 1;
                    break;
                }
            }
            if (ok) {
                uint64_t headerOut[3];
                headerOut[0] = (uint64_t)hits[i].address;
                headerOut[1] = (uint64_t)pageSize;
                headerOut[2] = (uint64_t)read;
                fwrite(headerOut, sizeof(headerOut), 1, dump);
                fwrite(page, 1, (size_t)read, dump);
                if (verbose) fprintf(stderr, "dumped %llu bytes at %p\n", (unsigned long long)read, (void *)hits[i].address);
            }
            free(page);
        }
        fclose(dump);
    }

    if (wantJson) {
        printf("{\"ok\":true,\"pid\":%lu,\"regions\":%d,\"scannedBytes\":%llu,\"headers\":%llu,\"pages\":[",
               pid, regions, scanned, headers);
        for (int i = 0; i < hitCount; i++) {
            printf("%s{\"address\":\"0x%llx\",\"pageSize\":%lu,\"pageNo\":%lu,\"type\":%d}",
                   i ? "," : "", (unsigned long long)hits[i].address, hits[i].pageSize, hits[i].pageNo, hits[i].type);
        }
        printf("]%s}\n", dumpPath ? ",\"dump\":true" : "");
    } else {
        printf("pid=%lu regions=%d scanned=%llu headers=%llu\n", pid, regions, scanned, headers);
        for (int i = 0; i < hitCount; i++) {
            printf("  %p pageSize=%lu type=%d\n", (void *)hits[i].address, hits[i].pageSize, hits[i].type);
        }
    }

    CloseHandle(target);
    return headers > 0 ? 0 : 5;
}
