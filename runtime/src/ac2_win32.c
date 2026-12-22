/*
 * ac2_win32.c - Additional Win32 / WinInet / Winsock2 / DbgHelp shims imported
 * by AssassinsCreedIIGame.exe beyond the shared AC1 runtime.
 */
#define _GNU_SOURCE
#include "tmrt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <wctype.h>
#include <unistd.h>

/* ------------------------------------------------------------ kernel32 */
static void shim_DisableThreadLibraryCalls(void) { RET(1, 1); }
static void shim_LocalAlloc(void) {
    uint32_t flags = ARG(0), sz = ARG(1);
    uint32_t p = tm_galloc(sz ? sz : 1);
    if (p && (flags & 0x40)) memset(G2H(p), 0, sz); /* LMEM_ZEROINIT */
    RET(p, 2);
}
/* GetUserGeoID(GEOCLASS): 94 = Germany (0x5E), 244 = US */
static void shim_GetUserGeoID(void) { RET(94, 1); }
/* GetGeoInfoA(geo, geoType, lpGeoData, cchData, langId) */
static void shim_GetGeoInfoA(void) {
    uint32_t type = ARG(1), buf = ARG(2), cch = ARG(3);
    const char *s = (type == 4) ? "DE" : (type == 5) ? "DEU" : "Germany";
    uint32_t len = (uint32_t)strlen(s) + 1;
    if (!cch) RET(len, 5);
    if (cch < len) { tm_set_last_error(122); RET(0, 5); }
    memcpy(G2H(buf), s, len);
    RET(len, 5);
}
/* WaitForMultipleObjectsEx(nCount, lpHandles, bWaitAll, dwMilliseconds, bAlertable) */
int tm_apc_drain(void);
static void shim_WaitForMultipleObjectsEx(void) {
    uint32_t n = ARG(0), handles = ARG(1), wait_all = ARG(2), ms = ARG(3), alertable = ARG(4);
    if (alertable && tm_apc_drain()) RET(0xC0u, 5);
    uint32_t fn = tm_proc_address("kernel32.dll", "WaitForMultipleObjects");
    if (fn) {
        uint32_t r = tm_call_guest(fn, 4, n, handles, wait_all, ms);
        if (alertable && tm_apc_drain()) RET(0xC0u, 5);
        RET(r, 5);
    }
    RET(0, 5);
}
static void shim_GetEnvironmentVariableA(void) {
    const char *name = ARGS(0);
    uint32_t buf = ARG(1), cap = ARG(2);
    const char *v = (name && !strcasecmp(name, "TEMP")) ? "C:\\Temp"
                  : (name && !strcasecmp(name, "TMP")) ? "C:\\Temp"
                  : (name && !strcasecmp(name, "USERPROFILE")) ? "C:\\Users\\Player"
                  : NULL;
    if (!v) { tm_set_last_error(203); RET(0, 3); }
    uint32_t len = (uint32_t)strlen(v);
    if (cap <= len) RET(len + 1, 3);
    memcpy(G2H(buf), v, len + 1);
    RET(len, 3);
}
static void shim_CreateProcessA(void) { TM_WARN("CreateProcessA(%s) refused (offline)", ARGS(0) ? ARGS(0) : ARGS(1) ? ARGS(1) : ""); tm_set_last_error(5); RET(0, 10); }
static void shim_TerminateThread(void) { TM_WARN("TerminateThread(%08X) ignored", ARG(0)); RET(1, 2); }
static void shim_OpenProcess(void) { RET(ARG(2) == 1000 ? 0xFFFFFFFEu : 0, 3); }
static void shim_ReadProcessMemory(void) {
    uint32_t src = ARG(1), dst = ARG(2), sz = ARG(3), nread = ARG(4);
    if (src && dst && sz) memcpy(G2H(dst), G2H(src), sz);
    if (nread) wr32(nread, sz);
    RET(1, 5);
}
static void shim_GetThreadContext(void) { RET(0, 2); }
/* Named pipes (used only by Orbit/crash minidump IPC) */
static void shim_CreateNamedPipeA(void) { tm_set_last_error(5); RET(0xFFFFFFFFu, 8); }
static void shim_ConnectNamedPipe(void) { RET(0, 2); }
static void shim_DisconnectNamedPipe(void) { RET(1, 1); }
static void shim_WaitNamedPipeA(void) { tm_set_last_error(2); RET(0, 2); }
static void shim_SetNamedPipeHandleState(void) { RET(0, 4); }

/* ------------------------------------------------------------ shell32 */
static void shim_ShellExecuteA(void) { TM_WARN("ShellExecuteA(%s) ignored", ARGS(2) ? ARGS(2) : ""); RET(33, 6); }

/* ------------------------------------------------------------ user32 */
static void shim_LoadIconA(void) { RET(0x7001, 2); }
static void shim_LoadImageA(void) { RET(0x7002, 6); }
static void shim_SendMessageA(void) { RET(0, 4); }
static void shim_GetCursorInfo(void) {
    uint32_t p = ARG(0);
    if (p && rd32(p) >= 20) {
        wr32(p + 4, 0); /* flags = hidden */
        wr32(p + 8, 0); /* hCursor */
        wr32(p + 12, 0); wr32(p + 16, 0);
    }
    RET(1, 1);
}
/* EnumDisplayDevicesA(lpDevice, iDevNum, lpDisplayDevice, dwFlags) */
static void shim_EnumDisplayDevicesA(void) {
    uint32_t dev = ARG(1), out = ARG(2);
    if (dev != 0 || !out) RET(0, 4);
    uint32_t cb = rd32(out);
    if (cb < 424) RET(0, 4);
    memset(G2H(out + 4), 0, cb - 4);
    snprintf((char *)G2H(out + 4), 32, "\\\\.\\DISPLAY1");
    snprintf((char *)G2H(out + 36), 128, "Vulkan Display Adapter");
    wr32(out + 164, 5); /* DISPLAY_DEVICE_ACTIVE | DISPLAY_DEVICE_PRIMARY_DEVICE */
    RET(1, 4);
}
static void shim_SendInput(void) { RET(ARG(0), 3); }
static void shim_CharUpperBuffW(void) {
    uint32_t s = ARG(0), n = ARG(1);
    for (uint32_t i = 0; i < n; i++) {
        uint16_t c = rd16(s + 2 * i);
        if (c < 128) wr16(s + 2 * i, (uint16_t)toupper(c));
        else if (c >= 0xE0 && c <= 0xFE && c != 0xF7) wr16(s + 2 * i, (uint16_t)(c - 0x20));
    }
    RET(n, 2);
}
static void shim_CharLowerBuffW(void) {
    uint32_t s = ARG(0), n = ARG(1);
    for (uint32_t i = 0; i < n; i++) {
        uint16_t c = rd16(s + 2 * i);
        if (c < 128) wr16(s + 2 * i, (uint16_t)tolower(c));
        else if (c >= 0xC0 && c <= 0xDE && c != 0xD7) wr16(s + 2 * i, (uint16_t)(c + 0x20));
    }
    RET(n, 2);
}
/* wsprintfW(LPWSTR out, LPCWSTR fmt, ...) -- __cdecl varargs! */
static void shim_wsprintfW(void) {
    uint32_t out = ARG(0), fmt = ARG(1);
    if (!out || !fmt) RET(0, 0);
    int argi = 2;
    uint32_t pos = 0;
    for (uint32_t i = 0; pos < 1020; ) {
        uint16_t c = rd16(fmt + 2 * i++);
        if (!c) break;
        if (c != '%') { wr16(out + 2 * pos++, c); continue; }
        /* parse optional flags/width/length */
        char fbuf[32]; int fi = 0; fbuf[fi++] = '%';
        int is_l = 0, is_h = 0;
        while (fi < 28) {
            c = rd16(fmt + 2 * i++);
            if (!c) break;
            if (c == 'l') { is_l = 1; continue; }
            if (c == 'h') { is_h = 1; continue; }
            if (c == '%' || c == 'd' || c == 'i' || c == 'u' || c == 'x' || c == 'X' || c == 's' || c == 'S' || c == 'c' || c == 'p') break;
            fbuf[fi++] = (char)c;
        }
        if (!c) break;
        if (c == '%') { wr16(out + 2 * pos++, '%'); continue; }
        uint32_t val = ARG(argi++);
        if (c == 's' && !is_h) {
            if (val) for (uint32_t k = 0; pos < 1020; k++) { uint16_t ch = rd16(val + 2 * k); if (!ch) break; wr16(out + 2 * pos++, ch); }
        } else if (c == 'S' || (c == 's' && is_h)) {
            if (val) { const uint8_t *s = G2H(val); while (*s && pos < 1020) wr16(out + 2 * pos++, *s++); }
        } else if (c == 'c') {
            wr16(out + 2 * pos++, (uint16_t)val);
        } else {
            fbuf[fi++] = (c == 'p') ? 'X' : (char)c; fbuf[fi] = 0;
            char tmp[64];
            if (c == 'd' || c == 'i') snprintf(tmp, sizeof tmp, fbuf, (int32_t)val);
            else snprintf(tmp, sizeof tmp, fbuf, (uint32_t)val);
            for (const char *p = tmp; *p && pos < 1020; p++) wr16(out + 2 * pos++, (uint8_t)*p);
        }
        (void)is_l;
    }
    wr16(out + 2 * pos, 0);
    RET(pos, 0);
}

/* ------------------------------------------------------------ wininet */
static void shim_InternetGetCookieExA(void) { tm_set_last_error(259); RET(0, 6); }
static void shim_InternetSetCookieExA(void) { RET(0, 5); }

/* ------------------------------------------------------------ dbghelp */
static void shim_MiniDumpWriteDump(void) { RET(0, 7); }
static void shim_StackWalk64(void) { RET(0, 9); }
static void shim_SymGetModuleInfo64(void) { RET(0, 3); }
static void shim_SymFunctionTableAccess64(void) { RET(0, 2); }

/* ------------------------------------------------------------ ws2_32 event / overlapped stubs */
static void shim_WSACreateEvent(void) {
    uint32_t fn = tm_proc_address("kernel32.dll", "CreateEventA");
    RET(fn ? tm_call_guest(fn, 4, 0, 1, 0, 0) : 0, 0);
}
static void shim_WSACloseEvent(void) {
    uint32_t fn = tm_proc_address("kernel32.dll", "CloseHandle");
    RET(fn ? tm_call_guest(fn, 1, ARG(0)) : 1, 1);
}
static void shim_WSAResetEvent(void) {
    uint32_t fn = tm_proc_address("kernel32.dll", "ResetEvent");
    RET(fn ? tm_call_guest(fn, 1, ARG(0)) : 1, 1);
}
static void shim_WSAEventSelect(void) { RET(0, 3); }
static void shim_WSAWaitForMultipleEvents(void) {
    uint32_t ms = ARG(3);
    /* Espera corta: el hilo de red no gira al 100% y la carga no se frena */
    usleep(ms >= 2 ? 2000u : (ms ? ms * 1000u : 200u));
    RET(258, 5); /* WSA_WAIT_TIMEOUT */
}
static void shim_WSASocketA(void) {
    uint32_t fn = tm_proc_address("ws2_32.dll", "socket");
    RET(fn ? tm_call_guest(fn, 3, ARG(0), ARG(1), ARG(2)) : 0xFFFFFFFFu, 6);
}
static void shim_WSAConnect(void) { tm_set_last_error(10065); RET(0xFFFFFFFFu, 7); }
static void shim_WSASendTo(void) { tm_set_last_error(10065); RET(0xFFFFFFFFu, 9); }
static void shim_WSARecvFrom(void) { tm_set_last_error(10035); RET(0xFFFFFFFFu, 9); }
static void shim_WSAGetOverlappedResult(void) { RET(0, 5); }

static const tm_shim_def ac2_win32_shims[] = {
#define K(n) TM_SHIM("kernel32.dll", n)
    K(DisableThreadLibraryCalls), K(LocalAlloc),
    K(GetUserGeoID), K(GetGeoInfoA), K(WaitForMultipleObjectsEx), K(GetEnvironmentVariableA),
    K(CreateProcessA), K(TerminateThread), K(OpenProcess), K(ReadProcessMemory), K(GetThreadContext),
    K(CreateNamedPipeA), K(ConnectNamedPipe), K(DisconnectNamedPipe), K(WaitNamedPipeA), K(SetNamedPipeHandleState),
#undef K
    TM_SHIM("shell32.dll", ShellExecuteA),
#define U(n) TM_SHIM("user32.dll", n)
    U(LoadIconA), U(LoadImageA), U(SendMessageA), U(GetCursorInfo), U(EnumDisplayDevicesA),
    U(SendInput), U(CharUpperBuffW), U(CharLowerBuffW), U(wsprintfW),
#undef U
    TM_SHIM("wininet.dll", InternetGetCookieExA), TM_SHIM("wininet.dll", InternetSetCookieExA),
#define D(n) TM_SHIM("dbghelp.dll", n)
    D(MiniDumpWriteDump), D(StackWalk64), D(SymGetModuleInfo64), D(SymFunctionTableAccess64),
#undef D
#define W(n) TM_SHIM("ws2_32.dll", n)
    W(WSACreateEvent), W(WSACloseEvent), W(WSAResetEvent), W(WSAEventSelect),
    W(WSAWaitForMultipleEvents), W(WSASocketA), W(WSAConnect), W(WSASendTo), W(WSARecvFrom), W(WSAGetOverlappedResult),
#undef W
};

void ac2_win32_register(void) {
    tm_register_shims(ac2_win32_shims, sizeof ac2_win32_shims / sizeof ac2_win32_shims[0]);
}
