#define LUA_LIB

#include <stdlib.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

/* ============================================================================
 * WINDOWS (_WIN32)
 * ============================================================================ */
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <winternl.h>

typedef DWORD mon_pid_t;
typedef NTSTATUS (NTAPI *PFN_NtQueryInformationProcess)(
    HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG
);

static int plat_is_alive(mon_pid_t pid) {
    if (pid == 0) return 0;
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return GetLastError() == ERROR_ACCESS_DENIED;
    DWORD code = 0;
    int alive = GetExitCodeProcess(h, &code) && (code == STILL_ACTIVE);
    CloseHandle(h);
    return alive;
}

static int plat_push_args_by_pid(lua_State *L, mon_pid_t pid) {
    HANDLE h = OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!h) return 0;

    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    PFN_NtQueryInformationProcess pNtQuery =
        (PFN_NtQueryInformationProcess)GetProcAddress(ntdll, "NtQueryInformationProcess");
    if (!pNtQuery) { CloseHandle(h); return 0; }

    PROCESS_BASIC_INFORMATION pbi;
    PEB peb;
    RTL_USER_PROCESS_PARAMETERS params;
    if (pNtQuery(h, ProcessBasicInformation, &pbi, sizeof(pbi), NULL) != 0 ||
        !ReadProcessMemory(h, pbi.PebBaseAddress, &peb, sizeof(peb), NULL) ||
        !ReadProcessMemory(h, peb.ProcessParameters, &params, sizeof(params), NULL)) {
        CloseHandle(h);
        return 0;
    }

    USHORT byte_len = params.CommandLine.Length;
    wchar_t *wcmd = (wchar_t *)calloc((byte_len / sizeof(wchar_t)) + 1, sizeof(wchar_t));
    if (!wcmd) { CloseHandle(h); return 0; }

    if (!ReadProcessMemory(h, params.CommandLine.Buffer, wcmd, byte_len, NULL)) {
        free(wcmd);
        CloseHandle(h);
        return 0;
    }
    CloseHandle(h);

    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(wcmd, &argc);
    free(wcmd);
    if (!argv) return 0;

    lua_newtable(L);
    for (int i = 0; i < argc; i++) {
        int u8len = WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, NULL, 0, NULL, NULL);
        if (u8len > 0) {
            char *u8 = (char *)malloc((size_t)u8len);
            if (u8) {
                WideCharToMultiByte(CP_UTF8, 0, argv[i], -1, u8, u8len, NULL, NULL);
                lua_pushstring(L, u8);
                lua_rawseti(L, -2, (lua_Integer)(i + 1));
                free(u8);
            }
        }
    }
    LocalFree(argv);
    return 1;
}

static int plat_push_args_by_name(lua_State *L, const char *target) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    lua_newtable(L);
    PROCESSENTRY32 pe;
    pe.dwSize = sizeof(pe);
    if (Process32First(snap, &pe)) {
        do {
            if (_stricmp(pe.szExeFile, target) == 0) {
                if (plat_push_args_by_pid(L, pe.th32ProcessID)) {
                    lua_rawseti(L, -2, (lua_Integer)pe.th32ProcessID);
                }
            }
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return 1;
}

/* ============================================================================
 * MACOS (__APPLE__)
 * ============================================================================ */
#elif defined(__APPLE__)
#include <errno.h>
#include <libproc.h>
#include <signal.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <unistd.h>

typedef pid_t mon_pid_t;

static int plat_is_alive(mon_pid_t pid) {
    if (pid <= 0) return 0;
    return (kill(pid, 0) == 0) || (errno == EPERM);
}

static int plat_push_args_by_pid(lua_State *L, mon_pid_t pid) {
    int mib[3] = { CTL_KERN, KERN_PROCARGS2, (int)pid };
    size_t size = 0;
    if (sysctl(mib, 3, NULL, &size, NULL, 0) < 0 || size == 0) return 0;

    char *buf = (char *)malloc(size);
    if (!buf) return 0;
    if (sysctl(mib, 3, buf, &size, NULL, 0) < 0) { free(buf); return 0; }

    int argc = 0;
    memcpy(&argc, buf, sizeof(argc));
    char *p = buf + sizeof(argc);
    char *end = buf + size;

    while (p < end && *p != '\0') p++;
    while (p < end && *p == '\0') p++;

    lua_newtable(L);
    for (int i = 0; i < argc && p < end; i++) {
        size_t len = strlen(p);
        lua_pushlstring(L, p, len);
        lua_rawseti(L, -2, (lua_Integer)(i + 1));
        p += len + 1;
    }
    free(buf);
    return 1;
}

static int plat_push_args_by_name(lua_State *L, const char *target) {
    int num_pids = proc_listallpids(NULL, 0);
    if (num_pids <= 0) return 0;

    pid_t *pids = (pid_t *)calloc((size_t)num_pids, sizeof(pid_t));
    if (!pids) return 0;
    num_pids = proc_listallpids(pids, num_pids * (int)sizeof(pid_t));

    lua_newtable(L);
    char name_buf[PROC_PIDPATHINFO_MAXSIZE];
    for (int i = 0; i < num_pids; i++) {
        if (pids[i] <= 0) continue;
        if (proc_name(pids[i], name_buf, sizeof(name_buf)) > 0 &&
            strcmp(name_buf, target) == 0) {
            if (plat_push_args_by_pid(L, pids[i])) {
                lua_rawseti(L, -2, (lua_Integer)pids[i]);
            }
        }
    }
    free(pids);
    return 1;
}

/* ============================================================================
 * LINUX / UNIX (__linux__ || __unix__)
 * ============================================================================ */
#elif defined(__linux__) || defined(__unix__)
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <sys/types.h>
#include <unistd.h>

typedef pid_t mon_pid_t;

static int is_numeric_str(const char *s) {
    if (!s || !*s) return 0;
    for (; *s; s++) {
        if (!isdigit((unsigned char)*s)) return 0;
    }
    return 1;
}

static int plat_is_alive(mon_pid_t pid) {
    if (pid <= 0) return 0;
    return (kill(pid, 0) == 0) || (errno == EPERM);
}

static int plat_push_args_by_pid(lua_State *L, mon_pid_t pid) {
    char path[64];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;

    size_t cap = 4096, len = 0;
    char *raw = (char *)malloc(cap);
    if (!raw) { fclose(f); return 0; }

    size_t n;
    while ((n = fread(raw + len, 1, cap - len - 1, f)) > 0) {
        len += n;
        if (len + 1 >= cap) {
            cap *= 2;
            char *tmp = (char *)realloc(raw, cap);
            if (!tmp) { free(raw); fclose(f); return 0; }
            raw = tmp;
        }
    }
    fclose(f);
    if (len == 0) { free(raw); return 0; }
    raw[len] = '\0';

    lua_newtable(L);
    size_t pos = 0;
    lua_Integer idx = 1;
    while (pos < len) {
        size_t arg_len = strlen(&raw[pos]);
        lua_pushlstring(L, &raw[pos], arg_len);
        lua_rawseti(L, -2, idx++);
        pos += arg_len + 1;
    }
    free(raw);
    return 1;
}

static int plat_push_args_by_name(lua_State *L, const char *target) {
    DIR *proc = opendir("/proc");
    if (!proc) return 0;

    lua_newtable(L);
    struct dirent *entry;
    char path[64], comm[256];
    while ((entry = readdir(proc)) != NULL) {
        if (!is_numeric_str(entry->d_name)) continue;
        mon_pid_t pid = (mon_pid_t)strtol(entry->d_name, NULL, 10);

        snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);
        FILE *f = fopen(path, "r");
        if (!f) continue;

        if (fgets(comm, sizeof(comm), f)) {
            comm[strcspn(comm, "\n")] = '\0';
            if (strcmp(comm, target) == 0 && plat_push_args_by_pid(L, pid)) {
                lua_rawseti(L, -2, (lua_Integer)pid);
            }
        }
        fclose(f);
    }
    closedir(proc);
    return 1;
}

#else
#error "Unsupported platform"
#endif

/* ============================================================================
 * LUA MODULE REGISTRATION
 * ============================================================================ */
static int l_is_alive(lua_State *L) {
    mon_pid_t pid = (mon_pid_t)luaL_checkinteger(L, 1);
    lua_pushboolean(L, plat_is_alive(pid));
    return 1;
}

static int l_get_args(lua_State *L) {
    int type = lua_type(L, 1);
    if (type == LUA_TNUMBER) {
        mon_pid_t pid = (mon_pid_t)lua_tointeger(L, 1);
        if (!plat_push_args_by_pid(L, pid)) {
            lua_pushnil(L);
            lua_pushstring(L, "failed to retrieve arguments for PID");
            return 2;
        }
        return 1;
    }
    if (type == LUA_TSTRING) {
        const char *name = lua_tostring(L, 1);
        if (!plat_push_args_by_name(L, name)) {
            lua_pushnil(L);
            lua_pushstring(L, "failed to enumerate processes");
            return 2;
        }
        return 1;
    }
    return luaL_argerror(L, 1, "expected PID (number) or process name (string)");
}

static const luaL_Reg monitor_funcs[] = {
    {"is_alive", l_is_alive},
    {"get_args", l_get_args},
    {NULL, NULL}
};

LUAMOD_API int luaopen_monitor(lua_State *L) {
    luaL_newlib(L, monitor_funcs);
    return 1;
}
