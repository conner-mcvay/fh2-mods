// fh2wheels: per-axle wheel offsets for Forza Horizon 2 on Azimuth. An Extra Options plugin (0.6+): Extra Options loads
// every mods\Forza Horizon 2\<mod>\plugins\*.dll beside azimuth.exe and calls FH2PluginInitialize on its loader thread,
// once the game is mapped and its first files are read. Settings: fh2wheels.ini; log: fh2wheels.log, both beside this
// DLL. (Up to 1.2.0, for Azimuth 0.9.10, it sat in front of data\bin\azimuth-tls.dll, which Azimuth 1.0 no longer has.)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdarg.h>
#include <wchar.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#define GAME_BASE ((BYTE *)0x140000000ULL)

static CRITICAL_SECTION g_logLock;
static HANDLE g_log = INVALID_HANDLE_VALUE;
static LARGE_INTEGER g_freq, g_t0;
static wchar_t g_ini[MAX_PATH];
static char g_iniA[MAX_PATH];
static wchar_t g_dllDir[MAX_PATH];   // this DLL's folder, with a trailing backslash
static wchar_t g_azDir[MAX_PATH];    // azimuth.exe's folder, with a trailing backslash
// The car being built (wheels.c's slots_stub), for steer.c.
volatile int g_buildCar;

static void logf(const char *fmt, ...) {
  char buf[1024];
  LARGE_INTEGER t; QueryPerformanceCounter(&t);
  int n = snprintf(buf, sizeof buf, "%9.3f ", (double)(t.QuadPart - g_t0.QuadPart) / g_freq.QuadPart);
  va_list ap; va_start(ap, fmt);
  int m = vsnprintf(buf + n, sizeof buf - n - 2, fmt, ap);
  va_end(ap);
  if (m < 0) m = 0;
  n += m; if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
  buf[n++] = '\r'; buf[n++] = '\n';
  EnterCriticalSection(&g_logLock);
  DWORD w; WriteFile(g_log, buf, n, &w, NULL);
  LeaveCriticalSection(&g_logLock);
}

#define EXEC_PROTECT (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)

static DWORD page_protect(const void *at) {
  MEMORY_BASIC_INFORMATION mbi;
  return VirtualQuery(at, &mbi, sizeof mbi) ? mbi.Protect : 0;
}

// The game is already running when a plugin loads, so its threads are held while code is written, and none may be in
// the middle of the replaced instructions. Nothing between hold and release may take a lock (a held thread can own
// it): no heap, no log. Hooks are all installed from one thread, so two never hold each other.
static HANDLE g_held[1024];
static int g_heldCount;
static void threads_hold(void) {
  g_heldCount = 0;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE) return;
  THREADENTRY32 t; t.dwSize = sizeof t;
  DWORD pid = GetCurrentProcessId(), self = GetCurrentThreadId();
  for (BOOL ok = Thread32First(snap, &t); ok && g_heldCount < 1024; ok = Thread32Next(snap, &t)) {
    if (t.th32OwnerProcessID != pid || t.th32ThreadID == self) continue;
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, t.th32ThreadID);
    if (h) g_held[g_heldCount++] = h;
  }
  CloseHandle(snap);
  for (int i = 0; i < g_heldCount; i++)
    if (SuspendThread(g_held[i]) == (DWORD)-1) { CloseHandle(g_held[i]); g_held[i] = NULL; }
}
static void threads_release(void) {
  for (int i = 0; i < g_heldCount; i++) if (g_held[i]) ResumeThread(g_held[i]);
  for (int i = 0; i < g_heldCount; i++) if (g_held[i]) CloseHandle(g_held[i]);
  g_heldCount = 0;
}
// Whether a held thread is past the first of the n bytes at `at` (at the first is fine: it runs the new jump).
static int threads_inside(const BYTE *at, SIZE_T n) {
  for (int i = 0; i < g_heldCount; i++) {
    if (!g_held[i]) continue;
    __attribute__((aligned(16))) CONTEXT c; c.ContextFlags = CONTEXT_CONTROL;
    if (!GetThreadContext(g_held[i], &c)) continue;   // (also waits until the suspend has taken effect)
    if (c.Rip > (ULONG_PTR)at && c.Rip < (ULONG_PTR)at + n) return 1;
  }
  return 0;
}

// The original bytes are checked first, so a changed game (or a second hook) is left alone.
static int g_patched, g_refused;
static int patch_code(BYTE *at, const BYTE *orig, const BYTE *repl, SIZE_T n, const char *what) {
  int i, done = 0; DWORD old, err = 0;
  for (i = 0; i < 5000 && !(page_protect(at) & EXEC_PROTECT); i++) Sleep(1);
  if (!(page_protect(at) & EXEC_PROTECT)) { g_refused++; logf("patch %s at %p: page never became executable (0x%lx), not applied", what, at, page_protect(at)); return 0; }
  if (memcmp(at, orig, n)) {
    char hex[64] = ""; for (SIZE_T b = 0; b < n && b < 16; b++) snprintf(hex + 3 * b, 4, "%02x ", at[b]);
    g_refused++; logf("patch %s at %p: original bytes differ (%s), not applied", what, at, hex); return 0;
  }
  for (i = 0; i < 200 && !done && !err; i++) {
    threads_hold();
    if (!threads_inside(at, n)) {
      if (VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) {
        memcpy(at, repl, n);
        VirtualProtect(at, n, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, n);
        done = 1;
      } else err = GetLastError();
    }
    threads_release();
    if (!done && !err) Sleep(1);
  }
  if (!done) { g_refused++; logf("patch %s at %p: %s (%lu), not applied", what, at, err ? "can't write there" : "the game never left it", err); return 0; }
  g_patched++;
  logf("patch %s applied at %p", what, at);
  return 1;
}

// A page within rel32 reach of the game code, for the jump to this DLL (which loads too far away for one).
static BYTE *alloc_near(BYTE *at) {
  SYSTEM_INFO si; GetSystemInfo(&si);
  ULONG_PTR g = si.dwAllocationGranularity;
  for (ULONG_PTR d = g; d < 0x70000000; d += g) {
    BYTE *p = VirtualAlloc((BYTE *)(((ULONG_PTR)at - d) & ~(g - 1)), 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (p) return p;
    p = VirtualAlloc((BYTE *)(((ULONG_PTR)at + 0x4000000 + d) & ~(g - 1)), 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (p) return p;
  }
  return NULL;
}

// Jumps from game code at `at` (n >= 5 bytes, whole instructions, checked against orig) to a stub in this DLL, through
// a trampoline page near the game. The stub runs the replaced instructions itself and jumps back.
static int hook_jmp(BYTE *at, const BYTE *orig, SIZE_T n, void *stub, const char *what) {
  BYTE *tramp = alloc_near(at);
  if (!tramp) { logf("hook %s: no memory near the game code, not applied", what); return 0; }
  tramp[0] = 0xFF; tramp[1] = 0x25; memset(tramp + 2, 0, 4); memcpy(tramp + 6, &stub, 8);   // jmp [rip+0] / dq stub
  DWORD old; VirtualProtect(tramp, 4096, PAGE_EXECUTE_READ, &old);
  BYTE jmp[16]; memset(jmp, 0x90, sizeof jmp); jmp[0] = 0xE9;
  LONG rel = (LONG)(tramp - (at + 5)); memcpy(jmp + 1, &rel, 4);
  return patch_code(at, orig, jmp, n, what);
}

#include "prof.c"
#include "sql.c"
#include "wheels.c"
#include "text.c"
#include "gamedb.c"
#include "rims.c"
#include "steer.c"

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID r) {
  (void)r;
  if (reason == DLL_PROCESS_ATTACH) DisableThreadLibraryCalls(inst);
  return TRUE;
}

// What Extra Options 0.6 hands a plugin (as its own plugins read it).
typedef struct {
  DWORD size, api, game, imageSize;   // 0x40, 1, 1 (Forza Horizon 2), the game's SizeOfImage
  BYTE *base;                         // the mapped game
  HMODULE module;
  const wchar_t *dir, *path;          // this plugin's folder and file
  const char *version;                // Extra Options'
  void (*log)(const char *text);      // a line in FH2_ExtraOptions.log
} PluginHost;
#define GAME_IMAGE_SIZE 0x3A18000     // 1.0.0.64

__declspec(dllexport) int FH2PluginInitialize(const PluginHost *host) {
  static LONG once;
  if (!host || host->size < sizeof *host || host->api != 1 || host->game != 1 || !host->dir) return 0;
  if (InterlockedExchange(&once, 1)) return 1;
  InitializeCriticalSection(&g_logLock);
  InitializeCriticalSection(&g_rimLock);
  InitializeCriticalSection(&g_steerLock);
  QueryPerformanceFrequency(&g_freq); QueryPerformanceCounter(&g_t0);
  _snwprintf(g_dllDir, MAX_PATH - 1, L"%ls\\", host->dir);
  GetModuleFileNameW(NULL, g_azDir, MAX_PATH - 1);
  wchar_t *slash = wcsrchr(g_azDir, L'\\'); if (slash) slash[1] = 0;
  wchar_t logp[MAX_PATH + 32];
  _snwprintf(logp, MAX_PATH + 32, L"%lsfh2wheels.log", g_dllDir);
  _snwprintf(g_ini, MAX_PATH, L"%lsfh2wheels.ini", g_dllDir);
  WideCharToMultiByte(CP_ACP, 0, g_ini, -1, g_iniA, MAX_PATH, NULL, NULL);
  g_log = CreateFileW(logp, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
  SYSTEMTIME st; GetLocalTime(&st);
  logf("fh2wheels loaded %04d-%02d-%02d %02d:%02d:%02d by Extra Options %s", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
       host->version ? host->version : "?");
  if (host->base != GAME_BASE || host->imageSize != GAME_IMAGE_SIZE) {
    logf("PROBLEM: unexpected game (base %p, size 0x%lx): needs Forza Horizon 2 1.0.0.64; no hooks", host->base, host->imageSize);
    if (host->log) host->log("FH2 WHEELS: unsupported game version; not applied.\r\n");
    return 0;
  }
  // [general] Enabled=0: loaded but no hooks, to compare the game without fh2wheels
  if (!GetPrivateProfileIntW(L"general", L"Enabled", 1, g_ini)) { logf("fh2wheels is off ([general] Enabled=0): no hooks"); return 1; }
  g_prof = GetPrivateProfileIntW(L"debug", L"Profile", 0, g_ini) != 0;
  if (g_prof) { logf("profiling the hooks every %d s ([debug] Profile=1)", PROF_PERIOD); CloseHandle(CreateThread(NULL, 0, prof_thread, NULL, 0, NULL)); }
  // One after the other (see threads_hold), the one the game runs once, early, first; rims reads two databases first.
  steer_install(NULL);
  wheels_install(NULL);
  sql_start();
  text_install(NULL);
  rims_install(NULL);
  logf("%d hooks installed, %d refused", g_patched, g_refused);
  if (host->log) host->log(g_refused ? "FH2 WHEELS: some hooks were refused; see fh2wheels.log beside the plugin.\r\n" : "FH2 WHEELS: ready.\r\n");
  return 1;
}
