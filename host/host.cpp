/* Meter Gomoku Trainer - desktop host (Win32 / WebView2). Owns board scanning, recognition, click injection, the native engine process and overlay windows. */


#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX              
#endif
#include <winsock2.h>     
#include <ws2tcpip.h>
#include <windows.h>
#include <objidl.h>       
#include <gdiplus.h>      
#include <gdiplusflat.h>  
#include <commdlg.h>      
#include <shellapi.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <dwmapi.h>       
#include <mmsystem.h>     
                          
#include <tlhelp32.h>     
#include "WebView2.h"
#include "ui_crypto.h"          
#include "appver.h"             
#include "engine_host.h"

#include <algorithm>   
#include <atomic>
#include <cctype>      
#include <cwctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <intrin.h>   
#include <immintrin.h> 
#include <mutex>      
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "winmm.lib")  

static HINSTANCE g_hInst = nullptr;
static HWND      g_hwnd = nullptr;
static HWND      g_view = nullptr;      
static ICoreWebView2* g_webview = nullptr;
static ICoreWebView2Controller* g_controller = nullptr;
static ICoreWebView2Environment* g_env = nullptr;
static std::atomic<bool> g_running{true};
// 2026-12-05: WebView2 process failure kinds (-1 = none). ProcessFailed only records the state and arms a timer;
// the actual rebuild and reload happen on the UI thread's message loop, so no object is released inside a COM event callback.
static std::atomic<int> g_wvFailKind{-1};

static HANDLE g_job = nullptr;

static std::mutex g_childMtx;
static std::vector<DWORD> g_children;      

static void ChildTrack(HANDLE hProcess) {
  if (!hProcess) return;
  DWORD pid = GetProcessId(hProcess);
  if (!pid) return;
  std::lock_guard<std::mutex> lk(g_childMtx);
  g_children.push_back(pid);
}

static bool IsOurChildName(const wchar_t* n) {
  if (!n) return false;
  if (_wcsnicmp(n, L"RapfiEngine-", 12) == 0) return true;      
  if (_wcsicmp(n, L"GomokuVision.exe") == 0) return true;       
  // 2026-12-05 (stability fix: the trainer went white after the review program closed):
  // WebView2's browser process is shared per user data folder. The trainer and the review program used
  // the same folder, so whichever started first owned msedgewebview2.exe; the second one, on exit,
  // terminated it as if it were its own child and the other WebView lost the browser process at once
  // -> the window remained but the page stayed white forever (measured: closing review removed every msedgewebview2 of the trainer).
  // WebView2 processes are managed by the runtime (it winds them down when the host exits or the pipe drops), so they must never be killed here.
  return false;
}

static std::string g_pending;           

static HWND      g_rvHwnd = nullptr;
static ICoreWebView2* g_rvWebview = nullptr;
static ICoreWebView2Controller* g_rvController = nullptr;
static std::string g_rvPending;         
static bool        g_rvCreating = false;

static void OpenReviewWindow(const std::string& recordJson);
static void ScheduleRvPrewarm(UINT ms);      
static void PrewarmReviewWindow();           
static void PostToRvPage(const std::string& json);
static void PostToPage(const std::string& json);

static void OpenVisWindow();
static void OpenLinkWindow();        
static void LinkAutoDropAt(int cx, int cy, bool force, bool real);   
static void PostToVisPage(const std::string& json);
static void PostToVisPageSoon(const std::string& json);   
static void StartVisShotFlow();                           
static void RunVisionForVis(std::string req);             

static bool ApplyEngineAffinity(HANDLE h);                
static bool ApplyVisionAffinity(HANDLE h);
static void BoostVisionPriority(HANDLE h);
static void BoostExistingVisionPriority();                
static void CpuSplitPinHost();                            
static void CpuSplitUnpinHost();                          
static std::string CpuSplitStatusJson();                   

static void FireTestHooks();

static void OpenUpdateWindow();
static void OpenSetWindow();
static void CreateSetWindow();

// Branding: Meter Gomoku (the only brand - every window, title and the review executable use it).
#define GB_BRAND_NAME L"Meter Gomoku"
#define GB_BRAND_ACCENT L"Meter"
#define GB_BRAND_REVIEW_TITLE L"Review and analyze（Meter Gomoku 4.54.1）"

// Review 'detached chart window' (?rvc=1): standalone Win32 + WebView2, short/wide, resizable
static const wchar_t* kRvcCls = L"GbCalcReviewChart";
static const wchar_t* kRvcTitle = L"Chart · " GB_BRAND_NAME L" 4.54.1";
static HWND      g_rvcHwnd = nullptr;
static ICoreWebView2* g_rvcWebview = nullptr;
static ICoreWebView2Controller* g_rvcController = nullptr;
static bool      g_rvcCreating = false, g_rvcPageReady = false, g_rvcShown = false;
static bool      g_rvcClosingAll = false;
static std::string g_rvcPending;
static std::string g_chartSnap;
static void OpenChartWindow();
static void CloseChartWindow();
static void PostToChartPage(const std::string& json);

// settings window globals (defined once here; used by MsgHandler mainSync relay too)
static HWND      g_setHwnd = nullptr;
static ICoreWebView2* g_setWebview = nullptr;
static ICoreWebView2Controller* g_setController = nullptr;
static bool g_setCreating = false, g_setPageReady = false;
// Last play-state patch pushed by the main window. The settings window prewarms at boot and
// can miss mainSync posts that happen before its page is ready; replaying this when it
// announces "ready" keeps its snapshot in step (otherwise a stale settings edit could drag
// the main window back to pve / re-show cards).
static std::string g_mainPatch;

static const UINT_PTR kRvTimerTestOpen = 3;  

static HWND      g_visHwnd = nullptr;
static ICoreWebView2* g_visWebview = nullptr;
static ICoreWebView2Controller* g_visController = nullptr;
static std::string g_visPending;         
static bool        g_visCreating = false;
static bool        g_visShown = false;
static bool        g_visPageReady = false;
static std::vector<std::string> g_outboxVis;   
static std::vector<std::string> g_outboxLink;  

static std::mutex g_outboxMtx;
static const size_t GB_OUTBOX_CAP = 512;       

static HWND      g_linkHwnd = nullptr;

static std::wstring ExeDir() {
  wchar_t buf[MAX_PATH] = {0};
  GetModuleFileNameW(nullptr, buf, MAX_PATH);
  std::wstring s(buf);
  size_t p = s.find_last_of(L"\\/");
  return (p == std::wstring::npos) ? L"." : s.substr(0, p);
}
static std::wstring Join(const std::wstring& a, const std::wstring& b) {
  if (a.empty()) return b;
  if (a.back() == L'\\' || a.back() == L'/') return a + b;
  return a + L"\\" + b;
}
static bool FileExists(const std::wstring& p) {
  return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

#ifdef GB_SUITE_ENGINE
static void LogMsg(const std::string& s);        

static void SpawnDetached(const std::wstring& exe, const std::wstring& args, const std::wstring& cwd) {
  std::wstring cmd = L"\"" + exe + L"\"";
  if (!args.empty()) cmd += L" " + args;
  STARTUPINFOW si; ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
  PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof(pi));
  std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);
  
  if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                     CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr,
                     cwd.empty() ? nullptr : cwd.c_str(), &si, &pi)) {
    
    ChildTrack(pi.hProcess);
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    LogMsg("[deps] spawned engine backend (as --as-backend)");
  } else {
    char b[96]; snprintf(b, sizeof(b), "[deps] spawn failed err=%lu", (unsigned long)GetLastError());
    LogMsg(b);
  }
}

static std::atomic<unsigned long long> g_engineSpawnedAt(0);
static void EnsureEngine() {
  
  std::wstring root = ExeDir();                 
  std::wstring exe = Join(root, L"Web GomokuEngine.exe");
  if (!FileExists(exe)) {
    exe = Join(root, L"GomokuEngine.exe");
    if (!FileExists(exe)) return;               
  }
  
  unsigned long long now = GetTickCount64(), cur = g_engineSpawnedAt.load();
  for (;;) {
    if (now - cur < 25000) return;
    if (g_engineSpawnedAt.compare_exchange_weak(cur, now)) break;
  }
  LogMsg("[deps] starting engine backend --as-backend (headless, no browser)");
  SpawnDetached(exe, L"--as-backend", root);
}
static void EngineWatchdog() {
  EnsureEngine();
  while (g_running.load()) {
    Sleep(15000);
    if (!g_running.load()) return;
    EnsureEngine();
  }
}
#endif  

static std::string WideToUtf8(const std::wstring& w) {
  if (w.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s((size_t)n, '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
}
static std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
  std::wstring w((size_t)n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
  return w;
}

static void LogMsg(const std::string& s);        
static DWORD g_bootT0 = 0;
static void LogBoot(const char* what) {
  char b[160];
  snprintf(b, sizeof(b), "[perf] %-24s %5lu ms", what,
           (unsigned long)(GetTickCount() - g_bootT0));
  LogMsg(b);
}

static void KillOurChildProcesses(const char* why) {
  DWORD me = GetCurrentProcessId();
  std::vector<DWORD> pids;
  {
    std::lock_guard<std::mutex> lk(g_childMtx);
    pids = g_children;
  }
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap != INVALID_HANDLE_VALUE) {
    PROCESSENTRY32W pe; pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
      do {
        if (pe.th32ParentProcessID != me || pe.th32ProcessID == me) continue;
        if (IsOurChildName(pe.szExeFile)) pids.push_back(pe.th32ProcessID);
      } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
  }
  std::sort(pids.begin(), pids.end());
  pids.erase(std::unique(pids.begin(), pids.end()), pids.end());
  int killed = 0, gone = 0;
  for (size_t i = 0; i < pids.size(); i++) {
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION,
                           FALSE, pids[i]);
    if (!h) { gone++; continue; }                       
    if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) { gone++; CloseHandle(h); continue; }
    if (TerminateProcess(h, 0)) killed++; else gone++;
    CloseHandle(h);
  }
  LogMsg(std::string("[exit] 子进程收尾（") + why + "）：终止 " + std::to_string(killed) +
         " 个，已退出/不可及 " + std::to_string(gone) + " 个（共记账 " +
         std::to_string((int)pids.size()) + "）");
}

static COLORREF MixColor(COLORREF a, COLORREF b, float t) {
  int ar = (int)(a & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)((a >> 16) & 0xFF);
  int br = (int)(b & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)((b >> 16) & 0xFF);
  auto cl = [](int v) { return v < 0 ? 0 : (v > 255 ? 255 : v); };
  return RGB(cl((int)(ar + (br - ar) * t)), cl((int)(ag + (bg - ag) * t)), cl((int)(ab + (bb - ab) * t)));
}

// Interleaved log writes caused E2E false negatives ('engine ack = none'): logs are written **concurrently by multiple threads** -
// page console messages (UI thread) and engine reader ELOG arrive together. Opening with _wfopen("ab") each time
// and three fwrite calls (timestamp / body / newline) let two threads interleave, splitting one line into
// '[12:46:08.073] [bridge-ui] ...depth 19' + '39 2422ms nodes=...' fragments;
// grep '[eng] ack id=' then found nothing and a working path was judged failed.
// Fix: assemble the whole line first, then under one lock 'open -> single write -> close'.
static std::mutex g_logMu;

static void LogMsg(const std::string& s) {
  wchar_t tmp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, tmp);
  std::wstring path = Join(std::wstring(tmp), L"GomokuTrainer.log");
  SYSTEMTIME st; GetLocalTime(&st);
  char head[64];
  snprintf(head, sizeof(head), "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

  std::string line;
  line.reserve(strlen(head) + s.size() + 2);
  line.append(head, strlen(head));
  line += s;
  line += '\n';

  std::lock_guard<std::mutex> lk(g_logMu);
  static DWORD lastLogRotate = 0;
  DWORD nowRot = GetTickCount();
  if (nowRot - lastLogRotate > 30000) {
    lastLogRotate = nowRot;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad) &&
        ((((unsigned long long)fad.nFileSizeHigh) << 32) | fad.nFileSizeLow) > (8ull << 20)) {
      DeleteFileW(path.c_str());
    }
  }
  FILE* f = _wfopen(path.c_str(), L"ab");
  if (!f) return;
  fwrite(line.data(), 1, line.size(), f);
  fclose(f);
}

static void PostToPage(const std::string& json) {
  if (!g_webview) { g_pending = json; return; }
  std::wstring w = Utf8ToWide(json);
  g_webview->PostWebMessageAsJson(w.c_str());
}

static const UINT_PTR kMainTimerOutbox = 6;
static const UINT_PTR kMainTimerHook = 7;
static const UINT_PTR kMainTimerPrewarmSet = 15;   // pre-create the settings window at boot
static const UINT_PTR kMainTimerTestSetMin = 16;   // GB_TEST_SET_MINIMIZE: minimize the settings window
static const UINT_PTR kMainTimerRecoverWv = 23;    // Rebuild the environment and reload the page after a WebView2 process failure

static const UINT kMsgFlushOutbox = WM_APP + 2;

static const UINT kMsgVisShot = WM_APP + 7;

static const UINT kMsgLinkSelect = WM_APP + 11;
static const UINT kMsgLinkFrameOpen = WM_APP + 21;   
static const UINT kMsgLinkFramePaint = WM_APP + 12;   

static void LinkParseBest(const std::string& s);
static void ParseBalPairs(const std::string& s, const char* key, std::vector<std::pair<int,int>>& out);

static void PostToLinkPageSoon(const std::string& json);
static void PostToLinkPage(const std::string& json);


static std::atomic<bool> g_linkSession(false);

// Link-window sync recognition params (user: switch recognition to the synchronization algorithm + 'real click',
// renamed to 'Recognition Params' with a small pop-up): link sync recognition params.
// the host is the single authority on disk (linkrecog.json, see SaveLinkRecogPrefs/LoadLinkRecogPrefs), read back at startup;
// every LinkScanTick injects the five thresholds into the request body ("algo":"sync","recog":{...});
// syncInterval drives the non-locked scan period.
// the engine loses one core only for that instant, an nps impact <10%, far smaller than the felt cost of recognition stutter.
// restore the six recognition parameters'): hybrid 'custom board location + sync stone reading' - all six parameters apply
// (five to sync's per-cell decisions, interval to the host scan period).
static std::atomic<int> g_syncInterval(200);   // Sync interval (ms): non-locked scan period
static std::atomic<int> g_syncGray(50);        // Gray offset (0-255)
static std::atomic<int> g_syncBlackOff(96);    // Black offset (0-255)
static std::atomic<int> g_syncWhiteOff(96);    // White offset (0-255)
static std::atomic<int> g_syncBlackPct(33);    // Black ratio (0-100)
static std::atomic<int> g_syncWhitePct(33);    // White ratio (0-100)

static std::vector<std::string> g_outboxPage;
static std::vector<std::string> g_outboxRv;

static void OutboxPush(std::vector<std::string>& q, const std::string& json) {
  std::lock_guard<std::mutex> lk(g_outboxMtx);
  if (q.size() >= GB_OUTBOX_CAP) {
    q.erase(q.begin());
    
    static DWORD lastCapLog = 0;
    DWORD nowCap = GetTickCount();
    if (nowCap - lastCapLog > 10000) {
      lastCapLog = nowCap;
      LogMsg("[outbox] overflow -> dropped oldest message (page not draining)");
    }
  }
  q.push_back(json);
}

static void OutboxDrain(std::vector<std::string>& q, std::vector<std::string>& out) {
  std::lock_guard<std::mutex> lk(g_outboxMtx);
  out.swap(q);
}

static void PostToPageSoon(const std::string& json) {
  OutboxPush(g_outboxPage, json);
  if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kMainTimerOutbox, 1, nullptr);
}
static void PostToRvPageSoon(const std::string& json) {
  OutboxPush(g_outboxRv, json);
  if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kMainTimerOutbox, 1, nullptr);
}

static std::string JsonQuote(const std::string& s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"':  o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n";  break;
      case '\r': o += "\\r";  break;
      case '\t': o += "\\t";  break;
      default:
        if (c < 0x20) { char b[8]; snprintf(b, sizeof(b), "\\u%04x", c); o += b; }
        else o += (char)c;
    }
  }
  o += "\"";
  return o;
}

static std::vector<std::string> JsonStrArray(const std::string& s, const char* key) {
  std::vector<std::string> out;
  size_t p = s.find(key);
  if (p == std::string::npos) return out;
  p = s.find('[', p);
  if (p == std::string::npos) return out;
  for (++p; p < s.size() && s[p] != ']';) {
    if (s[p] != '"') { ++p; continue; }
    std::string cur;
    for (++p; p < s.size() && s[p] != '"'; ++p) {
      if (s[p] == '\\' && p + 1 < s.size()) {
        char c = s[++p];
        if (c == 'n') cur += '\n';
        else if (c == 't') cur += '\t';
        else if (c == 'r') cur += '\r';
        else if (c == 'u') p += 4;              
        else cur += c;
      } else cur += s[p];
    }
    if (p < s.size()) ++p;
    out.push_back(cur);
  }
  return out;
}

static std::string JsonStrAfter(const std::string& s, const char* key) {
  size_t p = s.find(key);
  if (p == std::string::npos) return "";
  p += strlen(key);
  if (p >= s.size() || s[p] != '"') return "";
  std::string o;
  for (++p; p < s.size() && s[p] != '"'; ++p) {
    if (s[p] == '\\' && p + 1 < s.size()) ++p;
    o += s[p];
  }
  return o;
}

static void AppendUtf8ForCodePoint(std::string& o, unsigned cp) {
  if (cp < 0x80) {
    o += (char)cp;
  } else if (cp < 0x800) {
    o += (char)(0xC0 | (cp >> 6));
    o += (char)(0x80 | (cp & 0x3F));
  } else {
    o += (char)(0xE0 | (cp >> 12));
    o += (char)(0x80 | ((cp >> 6) & 0x3F));
    o += (char)(0x80 | (cp & 0x3F));
  }
}

static std::string JsonStrAfterDecoded(const std::string& s, const char* key) {
  size_t p = s.find(key);
  if (p == std::string::npos) return "";
  p += strlen(key);
  if (p >= s.size() || s[p] != '"') return "";
  std::string o;
  for (++p; p < s.size() && s[p] != '"'; ++p) {
    if (s[p] != '\\') { o += s[p]; continue; }
    if (++p >= s.size()) break;
    switch (s[p]) {
      case 'n':  o += '\n'; break;
      case 't':  o += '\t'; break;
      case 'r':  o += '\r'; break;
      case 'b':  o += '\b'; break;
      case 'f':  o += '\f'; break;
      case '/':  o += '/';  break;
      case '"':  o += '"';  break;
      case '\\': o += '\\'; break;
      case 'u': {
        unsigned cp = 0;
        for (int k = 0; k < 4 && p + 1 < s.size(); k++) {
          char c = s[++p];
          cp <<= 4;
          if (c >= '0' && c <= '9') cp |= (unsigned)(c - '0');
          else if (c >= 'a' && c <= 'f') cp |= (unsigned)(c - 'a' + 10);
          else if (c >= 'A' && c <= 'F') cp |= (unsigned)(c - 'A' + 10);
        }
        AppendUtf8ForCodePoint(o, cp);
        break;
      }
      default: o += s[p]; break;
    }
  }
  return o;
}

static int JsonIntAfter(const std::string& s, const char* key) {
  size_t p = s.find(key);
  if (p == std::string::npos) return -1;
  p += strlen(key);
  while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
  return atoi(s.c_str() + p);
}

static bool g_uiDark = true;
static COLORREF g_uiBg = RGB(0x26, 0x27, 0x2a);   
static COLORREF g_uiFg = RGB(0x9a, 0xa0, 0xa6);   
static std::wstring g_uiText = L"加载中…";
static bool g_mainPageShown = false;
// Native splash overlay: a **top-level popup (owner = main window)**, not a child window.
// Native splash overlay: a **top-level popup (owner = main window)**, not a child window.
// Measured: WebView2 content is drawn by the DWM compositor directly into the main window's client area and covers any GDI
// child window; only a top-level window can reliably sit above it. So from the first frame the user sees the branded splash,
// and the WebView loads/composites underneath with no 'theme-color blank window'.
static HWND g_splashLayer = nullptr;
// Every 20 ms during startup, confirm the overlay still sits just above the main window's client area (handles moves/resizes/z-order changes).
static const UINT_PTR kMainTimerSplashTop = 18;
static const UINT_PTR kMainSplashTopIntervalMs = 20;
// overlay removal is not an immediate DestroyWindow: first stop the 'stick to main window' timer, then let WM_TIMER step
// At overlay removal the WebView compositor may still need 1-2 frames to present the final UI (heavy work at the end of page boot).
// DestroyWindow directly would show a three-step jump 'logo gone -> blank background -> UI'; instead fade the
// layered popup's alpha from 255 to 0 (~230 ms) and set WS_EX_LAYERED to 0 - a smooth splash-to-UI handoff.
static const UINT_PTR kMainTimerSplashFade = 21;
static const UINT kMainSplashFadeStepMs = 16;
static const int  kMainSplashFadeStep = 18;
static int g_splashAlpha = 255;
static const UINT_PTR kMainTimerRevealSettle = 20;   // After painted, wait for the first full frame before removing the overlay
static const UINT kMainRevealSettleMs = 300;
// Preload settings-window resources at startup without slowing the splash handoff:
// settings / review window prewarming runs hundreds of ms of COM + navigation callbacks on the host UI thread. Doing it in
// DOMContentLoaded / ready used to push the 'remove overlay 300 ms after painted' timer back ~0.9 s,
// so users stared at the splash almost a second longer. Now prewarming happens 120 ms after the fade ends: main UI appears on time,
// then the settings page is prepared in the background - still instant when the user clicks Settings.
// Do not move it earlier to 'fade start': measured that settings navigation then competes with the DWM fade for the render process,
// stretching the fade from 415 ms to 642 ms and the settings page from 1.4 s to 2.2 s (both slower, so not worth it).
// drag the settings page to 2.5 s, so the review window is queued at 'settings ready + 400 ms' (measured 218-970 ms to ready).
// Wait 400 ms after the settings page is ready before creating the review window
static const UINT_PTR kMainTimerPrewarmAll = 22;
static const UINT kMainPrewarmDelayMs = 120;   // Leave 120 ms after the fade for the compositor to present the UI
static const UINT kBootRvPrewarmDelayMs = 400;  // Wait 400 ms after the settings page is ready before creating the review window
static bool g_bootPrewarmStarted = false;
static const UINT_PTR kMainTimerReload = 5;
static const UINT_PTR kMainTimerEval = 8;
static const UINT_PTR kMainTimerTestLink = 10;
static const UINT_PTR kMainTimerTestLinkScan = 11;
static const UINT_PTR kMainTimerTestLinkCheck = 12;         
// Regression probe (GB_TEST_LINK_PROBE=1): (1) empty-board frame (should clear the TT)
// (2) rule sync from main window -> link window (should clear the TT and recompute under the new rule).
static const UINT_PTR kMainTimerTestLinkProbe = 13;
static const UINT_PTR kMainTimerTestLinkProbe2 = 14;

static const UINT_PTR kMainTimerSysMem = 9;
static const UINT_PTR kMainTimerRevealFallback = 17;   // Remove the splash as a fallback when the page never sends painted
static const UINT_PTR kMainTimerRetryCtl = 33;         // Auto-retry when WebView controller creation fails
static const UINT_PTR kMainTimerClipWatch = 34;        // Win+V clipboard panel: poll the sequence number as a fallback
static const UINT kSysMemIntervalMs = 3000;
static int g_mainReloads = 0;                    
static int g_mainCtrlRebuilds = 0;               
static std::wstring UiFile();

static std::string JKey(const char* name) {
  return std::string(1, '"') + name + std::string(1, '"') + std::string(1, ':');
}
static void LoadUiPrefs();
static void SaveUiPrefs(const std::string& s);
static void LoadLinkRecogPrefs();
static std::string LinkRecogJson();
static void ClampLinkRecog(int& interval, int& gray, int& blackOff, int& whiteOff,
                           int& blackPct, int& whitePct);
static void ApplyDarkTitleBar(HWND h, bool dark);
static void SetWebviewBg(ICoreWebView2Controller* ctl, COLORREF c);
static void SetWebviewBgTransparent(ICoreWebView2Controller* ctl);
static bool GbPageSplashMode();
static void RevealMainPage();
static void ShowSplashLayer();
static void HideSplashLayer();
static void RevealRvPage();
static void PaintSplash(HWND h, bool pageShown, const wchar_t* brand);
static void StartBootPrewarm();

static std::string JsonSubObject(const std::string& s, const char* key) {
  size_t p = s.find(key);
  if (p == std::string::npos) return "";
  p = s.find('{', p + strlen(key));
  if (p == std::string::npos) return "";
  int depth = 0;
  bool inStr = false, esc = false;
  for (size_t i = p; i < s.size(); ++i) {
    char c = s[i];
    if (inStr) {
      if (esc) esc = false;
      else if (c == '\\') esc = true;
      else if (c == '"') inStr = false;
      continue;
    }
    if (c == '"') inStr = true;
    else if (c == '{') depth++;
    else if (c == '}') { if (--depth == 0) return s.substr(p, i - p + 1); }
  }
  return "";
}

static std::vector<unsigned char> Base64Decode(const std::string& in) {
  static int8_t tbl[256];
  static bool built = false;
  if (!built) {
    for (int i = 0; i < 256; i++) tbl[i] = -1;
    const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 64; i++) tbl[(unsigned char)A[i]] = (int8_t)i;
    built = true;
  }
  std::vector<unsigned char> out;
  int val = 0, bits = 0;
  for (size_t i = 0; i < in.size(); i++) {
    unsigned char c = (unsigned char)in[i];
    if (c == '=') break;
    int8_t d = tbl[c];
    if (d < 0) continue;                       
    val = (val << 6) | d;
    bits += 6;
    if (bits >= 8) { bits -= 8; out.push_back((unsigned char)((val >> bits) & 0xFF)); }
  }
  return out;
}

static std::wstring PickSavePathAs(const std::wstring& suggested, HWND owner,
                                   const wchar_t* filter, const wchar_t* defExt,
                                   const wchar_t* title) {
  wchar_t buf[MAX_PATH] = {0};
  wcsncpy(buf, suggested.c_str(), MAX_PATH - 1);
  OPENFILENAMEW ofn = {};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = owner ? owner : g_hwnd;
  ofn.lpstrFilter = filter;
  ofn.lpstrFile = buf;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrDefExt = defExt;
  ofn.lpstrTitle = title;
  
  ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_NOCHANGEDIR;
  if (!GetSaveFileNameW(&ofn)) return L"";
  return std::wstring(buf);
}
static std::wstring PickSavePath(const std::wstring& suggested, HWND owner) {
  return PickSavePathAs(suggested, owner,
                        L"PNG 图片 (*.png)\0*.png\0所有文件 (*.*)\0*.*\0", L"png", L"保存局面图片");
}

static std::wstring PickOpenTxtPath(HWND owner) {
  wchar_t buf[MAX_PATH] = {0};
  OPENFILENAMEW ofn = {};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = owner ? owner : g_hwnd;
  ofn.lpstrFilter = L"文本文件 (*.txt)\0*.txt\0所有文件 (*.*)\0*.*\0";
  ofn.lpstrFile = buf;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrDefExt = L"txt";
  ofn.lpstrTitle = L"导入历史（txt 局面代码）";
  ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_NOCHANGEDIR;
  if (!GetOpenFileNameW(&ofn)) return L"";
  return std::wstring(buf);
}

static bool TestFlag(const char* name) {
  char v[8] = {0};
  return GetEnvironmentVariableA(name, v, sizeof(v)) && v[0] == '1';
}

static void SavePngFromPage(const std::string& s, HWND owner) {
  std::string name = JsonStrAfter(s, "\"name\":");
  std::string data = JsonStrAfter(s, "\"data\":");
  if (name.empty()) name = "gomoku.png";
  size_t p = data.find("base64,");
  std::vector<unsigned char> png = (p == std::string::npos)
      ? std::vector<unsigned char>() : Base64Decode(data.substr(p + 7));
  if (png.empty()) { LogMsg("[save] png payload is empty - nothing written"); return; }

  std::wstring path;
  char tv[1024] = {0};
  DWORD tn = GetEnvironmentVariableA("GB_TEST_SAVE_PNG", tv, sizeof(tv));
  if (tn > 0 && tn < sizeof(tv)) {
    path = Utf8ToWide(tv);                     
  } else {
    path = PickSavePath(Utf8ToWide(name), owner);
  }
  if (path.empty()) { LogMsg("[save] cancelled by user"); return; }

  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) {
    LogMsg("[save] cannot open for write: " + WideToUtf8(path));
    return;
  }
  fwrite(png.data(), 1, png.size(), f);
  fclose(f);
  LogMsg("[save] png written: " + WideToUtf8(path) + " (" + std::to_string(png.size()) + " bytes)");
}

struct TxtSaveResult { bool ok; int n; std::wstring path; };

static TxtSaveResult SaveTxtFromPage(const std::string& s, HWND owner) {
  TxtSaveResult r = { false, 0, L"" };
  
  std::string name = JsonStrAfterDecoded(s, "\"name\":");
  std::string data = JsonStrAfterDecoded(s, "\"data\":");
  int n = JsonIntAfter(s, "\"n\":");
  r.n = (n < 0) ? 0 : n;
  if (name.empty()) name = "gomoku-history.txt";

  std::wstring path;
  char tv[1024] = {0};
  DWORD tn = GetEnvironmentVariableA("GB_TEST_SAVE_TXT", tv, sizeof(tv));
  if (tn > 0 && tn < sizeof(tv)) {
    path = Utf8ToWide(tv);                    
  } else {
    path = PickSavePathAs(Utf8ToWide(name), owner,
                          L"文本文件 (*.txt)\0*.txt\0所有文件 (*.*)\0*.*\0",
                          L"txt", L"导出历史（txt）");
  }
  if (path.empty()) { LogMsg("[hist] export cancelled by user"); return r; }

  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) { LogMsg("[hist] cannot open for write: " + WideToUtf8(path)); return r; }
  
  const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
  fwrite(bom, 1, sizeof(bom), f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
  r.ok = true;
  r.path = path;
  LogMsg("[hist] txt written: " + WideToUtf8(path) + " (" + std::to_string(data.size()) +
         " bytes, " + std::to_string(r.n) + " games)");
  return r;
}

struct DocxSaveResult { bool ok; std::wstring path; };

static DocxSaveResult SaveDocxFromPage(const std::string& s, HWND owner) {
  DocxSaveResult r = { false, L"" };
  std::string name = JsonStrAfter(s, "\"name\":");
  std::string data = JsonStrAfter(s, "\"data\":");
  if (name.empty()) name = "gomoku-analysis.docx";
  size_t p = data.find("base64,");
  std::vector<unsigned char> bin = (p == std::string::npos)
      ? std::vector<unsigned char>() : Base64Decode(data.substr(p + 7));
  if (bin.empty()) { LogMsg("[docx] payload is empty - nothing written"); return r; }

  std::wstring path;
  char tv[1024] = {0};
  DWORD tn = GetEnvironmentVariableA("GB_TEST_SAVE_DOCX", tv, sizeof(tv));
  if (tn > 0 && tn < sizeof(tv)) {
    path = Utf8ToWide(tv);
  } else {
    path = PickSavePathAs(Utf8ToWide(name), owner,
                          L"Word 文档 (*.docx)\0*.docx\0所有文件 (*.*)\0*.*\0",
                          L"docx", L"导出分析报告 / Export analysis");
  }
  if (path.empty()) { LogMsg("[docx] export cancelled by user"); return r; }

  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) { LogMsg("[docx] cannot open for write: " + WideToUtf8(path)); return r; }
  fwrite(bin.data(), 1, bin.size(), f);
  fclose(f);
  r.ok = true;
  r.path = path;
  LogMsg("[docx] written: " + WideToUtf8(path) + " (" + std::to_string(bin.size()) + " bytes)");
  return r;
}

static std::string ReadTxtMessage(HWND owner) {
  std::wstring path;
  char tv[1024] = {0};
  DWORD tn = GetEnvironmentVariableA("GB_TEST_OPEN_TXT", tv, sizeof(tv));
  if (tn > 0 && tn < sizeof(tv)) {
    path = Utf8ToWide(tv);                    
  } else {
    path = PickOpenTxtPath(owner);
  }
  if (path.empty()) { LogMsg("[hist] import cancelled by user"); return ""; }

  FILE* f = _wfopen(path.c_str(), L"rb");
  if (!f) { LogMsg("[hist] cannot read: " + WideToUtf8(path)); return ""; }
  std::string txt;
  char buf[4096];
  size_t got;
  while ((got = fread(buf, 1, sizeof(buf), f)) > 0) txt.append(buf, got);
  fclose(f);
  if (txt.size() > 4u * 1024 * 1024) txt.resize(4u * 1024 * 1024);   
  LogMsg("[hist] txt read: " + WideToUtf8(path) + " (" + std::to_string(txt.size()) + " bytes)");
  return "{\"type\":\"histTxt\",\"text\":" + JsonQuote(txt) + "}";
}

// ---- Batch analysis: tsv save / folder export / Analyze history archive ----
static std::wstring BatchSafeName(std::wstring s) {
  if (s.empty()) s = L"position";
  for (auto& c : s) {
    if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' ||
        c == L'"' || c == L'<' || c == L'>' || c == L'|') c = L'_';
  }
  if (s.size() > 90) s.resize(90);
  return s;
}
static bool BatchEnsureDir(const std::wstring& p) {
  if (p.empty()) return false;
  if (CreateDirectoryW(p.c_str(), nullptr)) return true;
  return GetLastError() == ERROR_ALREADY_EXISTS;
}
static bool BatchWriteFile(const std::wstring& dir, const std::wstring& name,
                           const std::string& data, std::wstring* outPath) {
  if (!BatchEnsureDir(dir)) return false;
  std::wstring base = BatchSafeName(name);
  if (base.size() < 4 || _wcsicmp(base.c_str() + base.size() - 4, L".tsv") != 0) base += L".tsv";
  std::wstring path = Join(dir, base);
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) return false;
  const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
  fwrite(bom, 1, sizeof(bom), f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
  if (outPath) *outPath = path;
  return true;
}
static std::wstring BatchHistRoot() { return Join(ExeDir(), L"Analyze history"); }
static bool BatchDateOk(const std::wstring& d) {
  if (d.size() != 10) return false;
  for (size_t i = 0; i < d.size(); i++)
    if (!(iswdigit((wint_t)d[i]) || d[i] == L'-')) return false;
  return true;
}
static std::string BatchReadSmall(const std::wstring& path, size_t cap) {
  FILE* f = _wfopen(path.c_str(), L"rb");
  if (!f) return "";
  std::string txt;
  char buf[4096];
  size_t got;
  while ((got = fread(buf, 1, sizeof(buf), f)) > 0 && txt.size() < cap) txt.append(buf, got);
  fclose(f);
  if (txt.size() > cap) txt.resize(cap);
  return txt;
}
// Dropped on the exe icon or started with a file path: recognise a position-code file and read it into the page
static bool IsCodeFilePath(const std::wstring& p) {
  size_t dot = p.find_last_of(L'.');
  if (dot == std::wstring::npos) return false;
  std::wstring e = p.substr(dot);
  for (auto& c : e) c = (wchar_t)towlower(c);
  return e == L".sgf" || e == L".txt" || e == L".tsv" || e == L".csv";
}
static std::string OpenFileMsgFromPath(const std::wstring& path) {
  if (!IsCodeFilePath(path) || !FileExists(path)) return "";
  std::string text = BatchReadSmall(path, 64 * 1024);
  if (text.empty()) return "";
  size_t s = path.find_last_of(L"\\/");
  std::wstring base = (s == std::wstring::npos) ? path : path.substr(s + 1);
  return "{\"type\":\"openFile\",\"name\":" + JsonQuote(WideToUtf8(base)) +
    ",\"text\":" + JsonQuote(text) + "}";
}
struct TsvSaveResult { bool ok; std::wstring path; };
static TsvSaveResult SaveTsvFromPage(const std::string& s, HWND owner) {
  TsvSaveResult r = { false, L"" };
  std::string name = JsonStrAfterDecoded(s, "\"name\":");
  std::string data = JsonStrAfterDecoded(s, "\"data\":");
  if (name.empty()) name = "analysis.tsv";
  std::wstring path = PickSavePathAs(Utf8ToWide(name), owner,
                                     L"TSV 表格 (*.tsv)\0*.tsv\0所有文件 (*.*)\0*.*\0",
                                     L"tsv", L"导出局面分析 / Export position");
  if (path.empty()) { LogMsg("[batch] tsv export cancelled"); return r; }
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) { LogMsg("[batch] cannot write tsv: " + WideToUtf8(path)); return r; }
  const unsigned char bom[3] = { 0xEF, 0xBB, 0xBF };
  fwrite(bom, 1, sizeof(bom), f);
  fwrite(data.data(), 1, data.size(), f);
  fclose(f);
  r.ok = true; r.path = path;
  LogMsg("[batch] tsv saved: " + WideToUtf8(path) + " (" + std::to_string(data.size()) + " bytes)");
  return r;
}
static std::wstring PickBatchFolder(HWND owner) {
  BROWSEINFOW bi = {};
  bi.hwndOwner = owner ? owner : g_hwnd;
  bi.lpszTitle = L"选择导出文件夹 / Choose export folder";
  bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
  LPITEMIDLIST pidl = SHBrowseForFolderW(&bi);
  if (!pidl) return L"";
  wchar_t buf[MAX_PATH] = {0};
  bool ok = SHGetPathFromIDListW(pidl, buf) != FALSE;
  CoTaskMemFree(pidl);
  return ok ? std::wstring(buf) : L"";
}
static void BatchHistorySave(const std::string& s) {
  std::string name = JsonStrAfterDecoded(s, "\"name\":");
  std::string date = JsonStrAfterDecoded(s, "\"date\":");
  std::string data = JsonStrAfterDecoded(s, "\"data\":");
  std::wstring wdate = Utf8ToWide(date);
  bool dateOk = BatchDateOk(wdate);
  if (!dateOk) {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t b[16];
    swprintf_s(b, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
    wdate = b;
  }
  std::wstring path;
  BatchEnsureDir(BatchHistRoot());
  bool ok = BatchWriteFile(Join(BatchHistRoot(), wdate), Utf8ToWide(name), data, &path);
  LogMsg(std::string("[batch] history save ") + (ok ? "ok: " : "failed: ") +
         (ok ? WideToUtf8(path) : WideToUtf8(wdate) + "/" + name));
  PostToPage(std::string("{\"type\":\"batchHistSaved\",\"ok\":") +
             (ok ? "true" : "false") + ",\"date\":" + JsonQuote(WideToUtf8(wdate)) +
             ",\"name\":" + JsonQuote(name) + "}");
}
static void BatchHistoryList() {
  std::wstring root = BatchHistRoot();
  std::string items;
  int count = 0;
  std::vector<std::wstring> dates;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
      if (fd.cFileName[0] == L'.') continue;
      dates.push_back(fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  std::sort(dates.begin(), dates.end());
  for (size_t di = dates.size(); di-- > 0 && count < 600;) {
    const std::wstring& d = dates[di];
    std::wstring dir = Join(root, d);
    HANDLE hf = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (hf == INVALID_HANDLE_VALUE) continue;
    do {
      if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
      std::wstring fn = fd.cFileName;
      size_t dot = fn.find_last_of(L'.');
      std::wstring ext;
      if (dot != std::wstring::npos) {
        ext = fn.substr(dot);
        for (auto& c : ext) c = (wchar_t)towlower(c);
      }
      if (ext != L".tsv" && ext != L".sgf") continue;   // History accepts both TSV and SGF
      bool analyzed = false;
      int rule = -1;
      if (ext == L".tsv") {
        std::string head = BatchReadSmall(Join(dir, fn), 2048);
        analyzed = head.find("已分析") != std::string::npos ||
                   head.find("Analyzed") != std::string::npos;
      } else {
        std::string head = BatchReadSmall(Join(dir, fn), 2048);
        if (head.find("RU[Renju]") != std::string::npos) rule = 2;
        else if (head.find("RU[Overline]") != std::string::npos ||
                 head.find("RU[Long]") != std::string::npos) rule = 1;
        else if (head.find("RU[") != std::string::npos) rule = 0;
      }
      if (count) items += ",";
      items += "{\"date\":" + JsonQuote(WideToUtf8(d)) +
               ",\"name\":" + JsonQuote(WideToUtf8(fn)) +
               ",\"analyzed\":" + (analyzed ? "true" : "false") +
               ",\"sgf\":" + (ext == L".sgf" ? "true" : "false") +
               ",\"rule\":" + std::to_string(rule) + "}";
      count++;
      if (count >= 600) break;
    } while (FindNextFileW(hf, &fd));
    FindClose(hf);
  }
  PostToPage("{\"type\":\"batchHistList\",\"items\":[" + items + "]}");
  LogMsg("[batch] history list n=" + std::to_string(count));
}
static void BatchHistoryRead(const std::string& s) {
  std::string date = JsonStrAfterDecoded(s, "\"date\":");
  std::string name = JsonStrAfterDecoded(s, "\"name\":");
  std::wstring wdate = Utf8ToWide(date);
  if (!BatchDateOk(wdate)) {   // Block any directory traversal such as ..\
    LogMsg("[batch] history read rejected: bad date");
    PostToPage("{\"type\":\"batchHistText\",\"date\":" + JsonQuote(date) +
               ",\"name\":" + JsonQuote(name) + ",\"text\":\"\"}");
    return;
  }
  std::wstring path = Join(Join(BatchHistRoot(), wdate), BatchSafeName(Utf8ToWide(name)));
  std::string txt = BatchReadSmall(path, 60u * 1024u);
  PostToPage("{\"type\":\"batchHistText\",\"date\":" + JsonQuote(date) +
             ",\"name\":" + JsonQuote(name) + ",\"text\":" + JsonQuote(txt) + "}");
}
static void BatchHistoryDelete(const std::string& s) {
  std::string date = JsonStrAfterDecoded(s, "\"date\":");
  std::string name = JsonStrAfterDecoded(s, "\"name\":");
  std::wstring wdate = Utf8ToWide(date);
  bool dateOk = BatchDateOk(wdate);
  std::wstring path = dateOk
      ? Join(Join(BatchHistRoot(), wdate), BatchSafeName(Utf8ToWide(name)))
      : std::wstring();
  bool ok = dateOk && !path.empty() && DeleteFileW(path.c_str()) != FALSE;
  PostToPage(std::string("{\"type\":\"batchHistDeleted\",\"ok\":") + (ok ? "true" : "false") +
             ",\"date\":" + JsonQuote(date) + ",\"name\":" + JsonQuote(name) + "}");
  LogMsg(std::string("[batch] history delete ") + (ok ? "ok" : "failed") + ": " + WideToUtf8(path));
}

static bool WriteUtf8NoBom(const std::wstring& path, const std::string& data) {
  FILE* f = _wfopen(path.c_str(), L"wb");
  if (!f) return false;
  size_t n = fwrite(data.data(), 1, data.size(), f);
  fclose(f);
  return n == data.size();
}
// Trainer position save / history export as SGF: ask for a location; with map=true also mirror a Trainer-*.sgf into trainer history
static void SaveSgfFromPage(const std::string& s, HWND owner) {
  std::string name = JsonStrAfterDecoded(s, "\"name\":");
  std::string data = JsonStrAfterDecoded(s, "\"data\":");
  bool wantMap = s.find("\"map\":true") != std::string::npos;
  if (name.empty()) name = "gomoku.sgf";
  if (name.size() < 4 || _stricmp(name.c_str() + name.size() - 4, ".sgf") != 0) name += ".sgf";
  if (data.empty()) {
    PostToPage("{\"type\":\"sgfSaved\",\"ok\":false,\"name\":" + JsonQuote(name) + "}");
    return;
  }
  std::string mapped;
  if (wantMap) {
    SYSTEMTIME st; GetLocalTime(&st);
    wchar_t wdate[16], base[96];
    swprintf_s(wdate, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
    swprintf_s(base, L"Trainer-%04d-%02d-%02d-%02d%02d",
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    std::wstring dir = Join(BatchHistRoot(), wdate);
    BatchEnsureDir(BatchHistRoot());
    BatchEnsureDir(dir);
    for (int n = 1; n < 1000; n++) {
      wchar_t fn[160];
      if (n == 1) swprintf_s(fn, L"%s.sgf", base);
      else swprintf_s(fn, L"%s(%d).sgf", base, n);
      std::wstring cand = Join(dir, fn);
      if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) continue;
      if (WriteUtf8NoBom(cand, data)) mapped = WideToUtf8(fn);
      break;
    }
    LogMsg("[sgf] mapped trainer history: " + mapped);
  }
  std::wstring path;
  char tv[1024] = {0};
  DWORD tn = GetEnvironmentVariableA("GB_TEST_SAVE_SGF", tv, sizeof(tv));
  if (tn > 0 && tn < sizeof(tv)) path = Utf8ToWide(tv);
  else path = PickSavePathAs(Utf8ToWide(name), owner,
                             L"SGF 棋谱 (*.sgf)\0*.sgf\0所有文件 (*.*)\0*.*\0",
                             L"sgf", L"保存 SGF 棋谱 / Save SGF");
  bool saved = false;
  if (!path.empty()) {
    saved = WriteUtf8NoBom(path, data);
    LogMsg(std::string("[sgf] saved: ") + (saved ? "ok " : "failed ") + WideToUtf8(path));
  } else {
    LogMsg("[sgf] save dialog cancelled by user");
  }
  PostToPage(std::string("{\"type\":\"sgfSaved\",\"ok\":") +
             ((saved || !mapped.empty()) ? "true" : "false") +
             ",\"name\":" + JsonQuote(name) +
             ",\"mapped\":" + JsonQuote(mapped) + "}");
}

static void GdiplusEnsure() {
  static bool done = false;
  if (!done) {
    Gdiplus::GdiplusStartupInput si;
    ULONG_PTR tok = 0;
    GdiplusStartup(&tok, &si, nullptr);
    done = true;                     
  }
}

static bool FindPngEncoderClsid(CLSID* out) {
  UINT num = 0, size = 0;
  
  if (Gdiplus::DllExports::GdipGetImageEncodersSize(&num, &size) != Gdiplus::Ok || !num || !size) return false;
  std::vector<char> buf(size);
  Gdiplus::ImageCodecInfo* ci = (Gdiplus::ImageCodecInfo*)buf.data();
  if (Gdiplus::DllExports::GdipGetImageEncoders(num, size, ci) != Gdiplus::Ok) return false;
  for (UINT i = 0; i < num; i++) {
    if (wcscmp(ci[i].MimeType, L"image/png") == 0) { *out = ci[i].Clsid; return true; }
  }
  return false;
}

static std::string Base64Encode(const std::vector<unsigned char>& in) {
  static const char* A = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((in.size() + 2) / 3) * 4);
  size_t i = 0;
  while (i + 2 < in.size()) {
    unsigned v = (in[i] << 16) | (in[i + 1] << 8) | in[i + 2];
    out += A[(v >> 18) & 63]; out += A[(v >> 12) & 63]; out += A[(v >> 6) & 63]; out += A[v & 63];
    i += 3;
  }
  if (i + 1 == in.size()) {
    unsigned v = in[i] << 16;
    out += A[(v >> 18) & 63]; out += A[(v >> 12) & 63]; out += "==";
  } else if (i + 2 == in.size()) {
    unsigned v = (in[i] << 16) | (in[i + 1] << 8);
    out += A[(v >> 18) & 63]; out += A[(v >> 12) & 63]; out += A[(v >> 6) & 63]; out += '=';
  }
  return out;
}

static std::vector<unsigned char> EncodePngFromHbitmap(HBITMAP hb) {
  std::vector<unsigned char> png;
  GdiplusEnsure();
  CLSID clsid;
  if (FindPngEncoderClsid(&clsid)) {
    
    Gdiplus::Bitmap bmp(hb, nullptr);
    if (bmp.GetLastStatus() == Gdiplus::Ok) {
      wchar_t tmp[MAX_PATH] = { 0 };
      GetTempPathW(MAX_PATH, tmp);
      std::wstring path = Join(std::wstring(tmp), L"gbvis-shot.png");
      DeleteFileW(path.c_str());
      if (bmp.Save(path.c_str(), &clsid, nullptr) == Gdiplus::Ok) {
        FILE* f = _wfopen(path.c_str(), L"rb");
        if (f) {
          char buf[65536];
          size_t got;
          while ((got = fread(buf, 1, sizeof(buf), f)) > 0)
            png.insert(png.end(), buf, buf + got);
          fclose(f);
        }
        DeleteFileW(path.c_str());
      }
    }
  }
  return png;
}

static std::vector<unsigned char> CaptureRectPng(RECT rc) {
  int w = rc.right - rc.left, h = rc.bottom - rc.top;
  if (w <= 0 || h <= 0) return std::vector<unsigned char>();
  HDC sdc = GetDC(nullptr);
  HDC mdc = CreateCompatibleDC(sdc);
  HBITMAP hb = CreateCompatibleBitmap(sdc, w, h);
  HGDIOBJ old = SelectObject(mdc, hb);
  BitBlt(mdc, 0, 0, w, h, sdc, rc.left, rc.top, SRCCOPY);
  SelectObject(mdc, old);
  DeleteDC(mdc);
  ReleaseDC(nullptr, sdc);
  std::vector<unsigned char> png = EncodePngFromHbitmap(hb);
  DeleteObject(hb);
  return png;
}

static HWND g_visSelHwnd = nullptr;      
static bool g_uiLangEn = false;          
static std::wstring VshT(const wchar_t* zh, const wchar_t* en) {
  return std::wstring(g_uiLangEn ? en : zh);
}

static void MarkerRaiseTopmost(HWND h) {
  if (h && IsWindow(h) && IsWindowVisible(h))
    SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static LRESULT MarkerOnWndPosChanging(LPARAM lp) {
  WINDOWPOS* p = (WINDOWPOS*)lp;
  if (p && !(p->flags & SWP_NOZORDER)) {
    p->hwndInsertAfter = HWND_TOPMOST;
    p->flags |= SWP_NOOWNERZORDER;
  }
  return 0;
}

static void MarkerExcludeFromCapture(HWND h, const char* tag, bool allowSelf) {
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif
  if (allowSelf || !h || !IsWindow(h)) return;
  if (SetWindowDisplayAffinity(h, WDA_EXCLUDEFROMCAPTURE)) return;
  
  static bool told = false;
  if (told) return;
  told = true;
  LogMsg(std::string("[") + tag + "] WDA_EXCLUDEFROMCAPTURE 不受支持（需 Win10 2004+；"
         "Server 2019 / 老 Win10 没有）—— 该窗会进屏幕截图。"
         "规避：用「框选棋盘」锁定 region 缩小抓取范围，或把框挪到不压棋盘的位置");
}

typedef BOOL (WINAPI *FnSetProcessDpiAwarenessContext)(DPI_AWARENESS_CONTEXT);
typedef UINT (WINAPI *FnGetDpiForWindow)(HWND);
typedef UINT (WINAPI *FnGetDpiForSystem)(void);

static HMODULE GbUser32() {
  static HMODULE m = GetModuleHandleW(L"user32.dll");
  return m;
}

static int GbDpiByGdi() {
  HDC dc = GetDC(nullptr);
  int d = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
  if (dc) ReleaseDC(nullptr, dc);
  return d >= 96 ? d : 96;
}

static void GbSetDpiAwareness() {
  auto p = (FnSetProcessDpiAwarenessContext)GetProcAddress(GbUser32(), "SetProcessDpiAwarenessContext");
  if (p && p(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != FALSE) return;
  SetProcessDPIAware();      
}

static int GbDpiSystem() {
  static FnGetDpiForSystem p = (FnGetDpiForSystem)GetProcAddress(GbUser32(), "GetDpiForSystem");
  UINT d = p ? p() : 0;
  return d >= 96 ? (int)d : GbDpiByGdi();
}

static int GbDpiOfWindow(HWND h) {
  static FnGetDpiForWindow p = (FnGetDpiForWindow)GetProcAddress(GbUser32(), "GetDpiForWindow");
  UINT d = (p && h) ? p(h) : 0;
  return d >= 96 ? (int)d : GbDpiSystem();
}

static int VsDpi() {
  return GbDpiSystem();
}
static int VsS(int v) { return (int)((double)v * VsDpi() / 96.0 + 0.5); }

#ifdef GB_REVIEW_APP
/* Review and analyze: left analysis dock + board, default a bit wider */
static const int kMainMinCssW = 980;    
static const int kMainMinCssH = 620;    
static const int kMainDefCssW = 1360;   
static const int kMainDefCssH = 900;    
#else
static const int kMainMinCssW = 680;    
static const int kMainMinCssH = 600;    
static const int kMainDefCssW = 1280;   
static const int kMainDefCssH = 820;    
#endif
static const int kVisMinCssW  = 840;    
static const int kVisMinCssH  = 660;

static int GbDpiFor(HWND h) {
  return h ? GbDpiOfWindow(h) : GbDpiSystem();
}

static int GbPx(HWND h, int css) { return MulDiv(css, GbDpiFor(h), 96); }

static void GbClampToWorkArea(HWND h, int& w, int& ht) {
  RECT wa = { 0, 0, 0, 0 };
  if (h) {
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    HMONITOR mon = MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST);
    if (mon && GetMonitorInfoW(mon, &mi)) wa = mi.rcWork;
  }
  if (wa.right <= wa.left || wa.bottom <= wa.top) SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
  int aw = wa.right - wa.left, ah = wa.bottom - wa.top;
  if (aw > 0 && w > aw) w = aw;
  if (ah > 0 && ht > ah) ht = ah;
}

static const wchar_t* BrandFontFace();   

static COLORREF VisUiBg()     { return g_uiDark ? RGB(38, 39, 42)    : RGB(246, 246, 244); }
static COLORREF VisUiBtn()    { return g_uiDark ? RGB(58, 59, 63)    : RGB(255, 255, 255); }
static COLORREF VisUiBtnHov() { return g_uiDark ? RGB(72, 73, 78)    : RGB(226, 243, 253); }
static COLORREF VisUiFg()     { return g_uiDark ? RGB(230, 231, 234) : RGB(45, 47, 50); }
static COLORREF VisUiBorder() { return g_uiDark ? RGB(70, 71, 76)    : RGB(210, 210, 206); }
static COLORREF VisSky()      { return RGB(79, 195, 247); }   

static void VisShotDeliver(RECT rc) {
  std::vector<unsigned char> png = CaptureRectPng(rc);
  if (png.empty()) {
    LogMsg("[vis] screenshot failed (no pixels captured)");
    PostToVisPageSoon("{\"type\":\"visShotFail\"}");
    return;
  }
  LogMsg("[vis] screenshot captured (" + std::to_string(png.size()) + " bytes)");
  PostToVisPageSoon("{\"type\":\"visShotData\",\"data\":\"data:image/png;base64," +
                    Base64Encode(png) + "\"}");
}

#define VSEL_TITLE_H (VsS(34))          
#define VSEL_GRIP    (VsS(18))          
#define VSEL_BTN_W   (VsS(96))          
#define VSEL_CLOSE_W (VsS(78))          
#define VSEL_AUTO_W  (VsS(92))          
#define VSEL_BTN_GAP (VsS(10))          
#define VSEL_MIN_BOARD (VsS(300))          
#define VSEL_EDGE    (VsS(10))          

enum { VSEL_NONE = 0, VSEL_MOVE, VSEL_L, VSEL_R, VSEL_T, VSEL_B,
       VSEL_TL, VSEL_TR, VSEL_BL, VSEL_BR,
       VSEL_BTN_SHOT = 100, VSEL_BTN_CLOSE = 101, VSEL_BTN_AUTO = 102 };

static bool VselLoadAuto() {
  wchar_t path[MAX_PATH] = { 0 };
  if (!GetEnvironmentVariableW(L"APPDATA", path, MAX_PATH)) return true;
  std::wstring p = std::wstring(path) + L"\\Meter Gomoku";
  CreateDirectoryW(p.c_str(), nullptr);
  std::wstring f = p + L"\\vsel-auto.cfg";
  FILE* fp = _wfopen(f.c_str(), L"r");
  if (!fp) return true;
  int v = 1;
  if (fscanf(fp, "%d", &v) == 1) { fclose(fp); return v != 0; }
  fclose(fp);
  return true;
}
static void VselSaveAuto(bool on) {
  wchar_t path[MAX_PATH] = { 0 };
  if (!GetEnvironmentVariableW(L"APPDATA", path, MAX_PATH)) return;
  std::wstring p = std::wstring(path) + L"\\Meter Gomoku";
  CreateDirectoryW(p.c_str(), nullptr);
  std::wstring f = p + L"\\vsel-auto.cfg";
  FILE* fp = _wfopen(f.c_str(), L"w");
  if (!fp) return;
  fprintf(fp, "%d", on ? 1 : 0);
  fclose(fp);
}
static bool g_vselAuto = VselLoadAuto();
static RECT g_vselBtnAuto = { 0, 0, 0, 0 };
static std::atomic<bool> g_vselAutoBusy(false);
#define VSEL_WM_SNAP (WM_APP + 9)        

static HBITMAP g_vselBmp = nullptr;      
static unsigned char* g_vselBits = nullptr;
static int g_vselBmpW = 0, g_vselBmpH = 0;
static RECT g_vselBtnShot = { 0, 0, 0, 0 }, g_vselBtnClose = { 0, 0, 0, 0 };
static int g_vselBtnSpan = 0;           
static int g_vselDrag = VSEL_NONE;       
static double g_vselStep = 0;            
static int g_vselHoverBtn = VSEL_NONE;   
static int g_vselPressBtn = VSEL_NONE;   
static POINT g_vselDragPt = { 0, 0 };    
static RECT g_vselDragRect = { 0, 0, 0, 0 };  

#ifndef GET_X_LPARAM
#define GET_X_LPARAM(lp) ((int)(short)LOWORD(lp))
#endif
#ifndef GET_Y_LPARAM
#define GET_Y_LPARAM(lp) ((int)(short)HIWORD(lp))
#endif

static void VselClose() {
  if (g_visSelHwnd && IsWindow(g_visSelHwnd)) DestroyWindow(g_visSelHwnd);
  g_visSelHwnd = nullptr;
  if (g_vselBmp) { DeleteObject(g_vselBmp); g_vselBmp = nullptr; }
  g_vselBits = nullptr; g_vselBmpW = 0; g_vselBmpH = 0;
  g_vselDrag = VSEL_NONE; g_vselHoverBtn = VSEL_NONE; g_vselPressBtn = VSEL_NONE;
}

static int VselHit(HWND h, int mx, int my) {
  RECT rc; GetClientRect(h, &rc);
  int W = rc.right, H = rc.bottom;
  if (my >= 0 && my < VSEL_TITLE_H) {
    if (mx >= g_vselBtnAuto.left && mx < g_vselBtnAuto.right &&
        my >= g_vselBtnAuto.top && my < g_vselBtnAuto.bottom) return VSEL_BTN_AUTO;
    if (mx >= g_vselBtnShot.left && mx < g_vselBtnShot.right &&
        my >= g_vselBtnShot.top && my < g_vselBtnShot.bottom) return VSEL_BTN_SHOT;
    if (mx >= g_vselBtnClose.left && mx < g_vselBtnClose.right &&
        my >= g_vselBtnClose.top && my < g_vselBtnClose.bottom) return VSEL_BTN_CLOSE;
    return VSEL_MOVE;                                 
  }
  bool L = (mx < VSEL_GRIP), R = (mx >= W - VSEL_GRIP);
  bool T = (my < VSEL_TITLE_H + VSEL_GRIP), B = (my >= H - VSEL_GRIP);
  if (L && T) return VSEL_TL;
  if (R && T) return VSEL_TR;
  if (L && B) return VSEL_BL;
  if (R && B) return VSEL_BR;
  if (L) return VSEL_L;
  if (R) return VSEL_R;
  if (T) return VSEL_T;
  if (B) return VSEL_B;
  return VSEL_NONE;                                   
}

static void VselCursor(int hit) {
  LPCWSTR c = IDC_ARROW;
  switch (hit) {
    case VSEL_MOVE: c = IDC_SIZEALL; break;
    case VSEL_L: case VSEL_R: c = IDC_SIZEWE; break;
    case VSEL_T: case VSEL_B: c = IDC_SIZENS; break;
    case VSEL_TL: case VSEL_BR: c = IDC_SIZENWSE; break;
    case VSEL_TR: case VSEL_BL: c = IDC_SIZENESW; break;
    default: break;
  }
  SetCursor(LoadCursor(nullptr, c));
}

static void VselRoundPath(Gdiplus::GraphicsPath& p, float x, float y, float w, float h, float r) {
  if (r > w / 2.0f) r = w / 2.0f;
  if (r > h / 2.0f) r = h / 2.0f;
  p.AddArc(x, y, r * 2, r * 2, 180, 90);
  p.AddArc(x + w - r * 2, y, r * 2, r * 2, 270, 90);
  p.AddArc(x + w - r * 2, y + h - r * 2, r * 2, r * 2, 0, 90);
  p.AddArc(x, y + h - r * 2, r * 2, r * 2, 90, 90);
  p.CloseFigure();
}

static void VselPaint(HWND h) {
  RECT rc;
  GetClientRect(h, &rc);
  int W = rc.right - rc.left, H = rc.bottom - rc.top;
  if (W <= 0 || H <= 0) return;
  if (!g_vselBmp || g_vselBmpW != W || g_vselBmpH != H) {
    if (g_vselBmp) DeleteObject(g_vselBmp);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;               
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    g_vselBmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, (void**)&g_vselBits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    g_vselBmpW = W; g_vselBmpH = H;
  }
  if (!g_vselBmp || !g_vselBits) return;

  Gdiplus::Bitmap gb(W, H, W * 4, PixelFormat32bppPARGB, g_vselBits);
  Gdiplus::Graphics g(&gb);
  g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
  
  g.Clear(Gdiplus::Color(0, 0, 0, 0));

  const Gdiplus::Color sky(255, GetRValue(VisSky()), GetGValue(VisSky()), GetBValue(VisSky()));
  {   
    Gdiplus::SolidBrush tb(Gdiplus::Color(236, sky.GetRed(), sky.GetGreen(), sky.GetBlue()));
    g.FillRectangle(&tb, 0.0f, 0.0f, (Gdiplus::REAL)W, (Gdiplus::REAL)VSEL_TITLE_H);
    Gdiplus::Pen ul(Gdiplus::Color(120, 255, 255, 255), 1.0f);
    g.DrawLine(&ul, 0.0f, (Gdiplus::REAL)VSEL_TITLE_H - 0.5f,
               (Gdiplus::REAL)W, (Gdiplus::REAL)VSEL_TITLE_H - 0.5f);
  }
  
  {
    
    int bh = VsS(26), by = (VSEL_TITLE_H - VsS(26)) / 2;
    Gdiplus::FontFamily ff(BrandFontFace());   
    Gdiplus::Font f(&ff, (Gdiplus::REAL)VsS(16), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::StringFormat sf(Gdiplus::StringFormatFlagsNoWrap);
    sf.SetAlignment(Gdiplus::StringAlignmentCenter);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    bool autoOn = g_vselAuto;
    
    std::wstring ltAuto[2] = { VshT(L"自动 开", L"Auto"), VshT(L"自动 关", L"Off") };
    std::wstring lt[3] = {
      autoOn ? ltAuto[0] : ltAuto[1],
      VshT(L"截图", L"Shot"),
      VshT(L"关闭", L"Close"),
    };
    int base[3] = { VSEL_AUTO_W, VSEL_BTN_W, VSEL_CLOSE_W };
    int bw[3];
    for (int i = 0; i < 3; ++i) {
      Gdiplus::RectF m;
      g.MeasureString(lt[i].c_str(), -1, &f, Gdiplus::PointF(0, 0), &sf, &m);
      bw[i] = (int)(m.Width + 0.999f) + VsS(22);      
      if (bw[i] < base[i]) bw[i] = base[i];
    }
    {   
      int wMax = 0;
      for (int i = 0; i < 2; ++i) {
        Gdiplus::RectF m;
        g.MeasureString(ltAuto[i].c_str(), -1, &f, Gdiplus::PointF(0, 0), &sf, &m);
        int w = (int)(m.Width + 0.999f) + VsS(22);
        if (w > wMax) wMax = w;
      }
      if (wMax > bw[0]) bw[0] = wMax;
    }
    int gap = VSEL_BTN_GAP;
    int span = VSEL_EDGE + bw[0] + bw[1] + bw[2] + gap * 2;
    g_vselBtnSpan = span;
    if (span > W - VsS(4)) {                          
      gap = VsS(4);
      span = VSEL_EDGE + bw[0] + bw[1] + bw[2] + gap * 2;
    }
    int bx3 = W - VSEL_EDGE - bw[2];
    int bx2 = bx3 - gap - bw[1];
    int bx1 = bx2 - gap - bw[0];
    g_vselBtnAuto  = { bx1, by, bx1 + bw[0], by + bh };
    g_vselBtnShot  = { bx2, by, bx2 + bw[1], by + bh };
    g_vselBtnClose = { bx3, by, bx3 + bw[2], by + bh };
    struct BtnDef { RECT r; int id; int rr, gg, bb; const std::wstring* t; int tr, tg, tb; };
    BtnDef defs[3] = {
      
      { g_vselBtnAuto,  VSEL_BTN_AUTO,  autoOn ? 72 : 96, autoOn ? 201 : 118, autoOn ? 186 : 136,
        &lt[0], autoOn ? 10 : 255, autoOn ? 62 : 255, autoOn ? 56 : 255 },
      { g_vselBtnShot,  VSEL_BTN_SHOT,  2, 136, 209, &lt[1], 255, 255, 255 },
      { g_vselBtnClose, VSEL_BTN_CLOSE, 214, 96,  96, &lt[2], 255, 255, 255 },
    };
    for (int i = 0; i < 3; ++i) {
      const BtnDef& d = defs[i];
      bool hov = (g_vselHoverBtn == d.id), prs = (g_vselPressBtn == d.id);
      int r = d.rr, gg = d.gg, bb = d.bb;
      if (hov && !prs) { r += 20; gg += 20; bb += 12; }
      if (prs)         { r -= 26; gg -= 26; bb -= 20; }
      if (r < 0) r = 0; if (gg < 0) gg = 0; if (bb < 0) bb = 0;
      if (r > 255) r = 255; if (gg > 255) gg = 255; if (bb > 255) bb = 255;
      Gdiplus::GraphicsPath p;
      VselRoundPath(p, (float)d.r.left, (float)d.r.top,
                    (float)(d.r.right - d.r.left), (float)(d.r.bottom - d.r.top), (float)VsS(5));
      Gdiplus::SolidBrush fb(Gdiplus::Color(255, (BYTE)r, (BYTE)gg, (BYTE)bb));
      g.FillPath(&fb, &p);
      Gdiplus::SolidBrush tb(Gdiplus::Color(255, (BYTE)d.tr, (BYTE)d.tg, (BYTE)d.tb));
      g.DrawString(d.t->c_str(), -1, &f,
                   Gdiplus::RectF((float)d.r.left, (float)d.r.top,
                                  (float)(d.r.right - d.r.left), (float)(d.r.bottom - d.r.top)),
                   &sf, &tb);
    }
  }
  
  {
    Gdiplus::FontFamily ff(BrandFontFace());
    Gdiplus::Font f(&ff, (Gdiplus::REAL)VsS(17), Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush b(Gdiplus::Color(255, 10, 54, 74));
    
    const wchar_t* cands[3] = {
      g_uiLangEn ? L"Drag · Shot" : L"拖到棋盘 · 点截图",
      g_uiLangEn ? L"Shot"        : L"拖到棋盘",
      g_uiLangEn ? L""            : L"截图",
    };
    Gdiplus::StringFormat sf(Gdiplus::StringFormatFlagsNoWrap);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    Gdiplus::REAL room = (Gdiplus::REAL)(g_vselBtnAuto.left - VsS(8));
    for (int i = 0; i < 3; ++i) {
      if (!cands[i][0]) break;                       
      Gdiplus::RectF msz;
      g.MeasureString(cands[i], -1, &f, Gdiplus::PointF(0, 0), &sf, &msz);
      if (VsS(12) + msz.Width <= room) {
        g.DrawString(cands[i], -1, &f, Gdiplus::PointF((Gdiplus::REAL)VsS(12),
                     (Gdiplus::REAL)(VSEL_TITLE_H / 2)), &sf, &b);
        break;
      }
    }
  }
  
  {
    Gdiplus::Pen pen(sky, (Gdiplus::REAL)VsS(3));
    g.DrawRectangle(&pen, 1.0f, (Gdiplus::REAL)VSEL_TITLE_H + 1.0f,
                    (Gdiplus::REAL)(W - 2), (Gdiplus::REAL)(H - VSEL_TITLE_H - 2));
    Gdiplus::SolidBrush hb(sky);
    const int hs = VsS(12);     
    float pts[4][2] = {
      {1.0f, (float)VSEL_TITLE_H + 1.0f},
      {(float)(W - 1 - hs), (float)VSEL_TITLE_H + 1.0f},
      {1.0f, (float)(H - 1 - hs)},
      {(float)(W - 1 - hs), (float)(H - 1 - hs)},
    };
    for (int i = 0; i < 4; ++i) g.FillRectangle(&hb, pts[i][0], pts[i][1], (float)hs, (float)hs);
  }
  HDC sdc = GetDC(nullptr);
  HDC mem = CreateCompatibleDC(sdc);
  HGDIOBJ old = SelectObject(mem, g_vselBmp);
  POINT src = { 0, 0 };
  SIZE sz = { W, H };
  BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
  UpdateLayeredWindow(h, sdc, nullptr, &sz, mem, &src, 0, &bf, ULW_ALPHA);
  SelectObject(mem, old);
  DeleteDC(mem);
  ReleaseDC(nullptr, sdc);
}

static bool VselAutoFindRect(HWND h, RECT& br, double& step);
static void VselShot(HWND h) {
  RECT wr;
  GetWindowRect(h, &wr);
  int top = wr.top + VSEL_TITLE_H;
  RECT rc = { wr.left, top, wr.right, wr.bottom };
  if (rc.right - rc.left < 24 || rc.bottom - rc.top < 24) return;
  // Manual box too small to hold a board: run one automatic full-screen board
  // search and use its (larger, 0.6-cell padded) rect instead.
  if (rc.right - rc.left < VSEL_MIN_BOARD || rc.bottom - rc.top < VSEL_MIN_BOARD) {
    RECT br;
    double step = 0;
    if (VselAutoFindRect(h, br, step)) {
      double sp = step > 0 ? step : (double)(br.right - br.left) / 14.0;
      int pad = (int)(sp * 0.6 + 0.5);
      if (pad < 6) pad = 6;
      int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
      int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
      RECT ex = { br.left - pad, br.top - pad, br.right + pad, br.bottom + pad };
      if (ex.left < vx) ex.left = vx;
      if (ex.top < vy) ex.top = vy;
      if (ex.right > vx + vw) ex.right = vx + vw;
      if (ex.bottom > vy + vh) ex.bottom = vy + vh;
      LogMsg("[vis] small manual box -> auto board rect used");
      VisShotDeliver(ex);
      return;
    }
  }
  VisShotDeliver(rc);
}

static std::wstring FindVisionExe();                       

static bool VisionScanImage(const unsigned char* img, int len, std::string& out);
// Recognition now uses the same synchronous stone reading as 'Recognition Params' (five thresholds, algo=sync + recog).
// When recogJson is empty, fall back to the host's current g_visRc* (VisRecogJson).
static bool VisionRecognize(const unsigned char* img, int len, int size, bool nosnap,
                            const std::string& recogJson, std::string& out);

static bool VselScanRect(const std::string& s, RECT& out, double& stepOut) {
  stepOut = 0;
  size_t i = s.find("\"found\"");
  if (i == std::string::npos) return false;
  i = s.find(':', i);
  if (i == std::string::npos) return false;
  ++i;
  while (i < s.size() && s[i] == ' ') ++i;
  if (s.compare(i, 4, "true") != 0) return false;
  size_t b = s.find("\"board_rect\"");
  if (b == std::string::npos) return false;
  b = s.find('{', b);
  size_t e = s.find('}', b == std::string::npos ? 0 : b);
  if (b == std::string::npos || e == std::string::npos) return false;
  std::string seg = s.substr(b, e - b + 1);
  double v[4] = { 0, 0, 0, 0 };
  const char* keys[4] = { "x", "y", "w", "h" };
  for (int k = 0; k < 4; ++k) {
    std::string kk = std::string("\"") + keys[k] + "\"";
    size_t p = seg.find(kk);
    if (p == std::string::npos) return false;
    p = seg.find(':', p + kk.size());
    if (p == std::string::npos) return false;
    char* end = nullptr;
    v[k] = strtod(seg.c_str() + p + 1, &end);
    if (end == seg.c_str() + p + 1) return false;
  }
  if (v[2] < 150 || v[3] < 150) return false;          
  double aspect = v[2] / v[3];
  if (aspect < 0.5 || aspect > 2.0) return false;      
  size_t sp = s.find("\"spacing\"");
  if (sp != std::string::npos) {
    size_t p = s.find(':', sp + 9);
    if (p != std::string::npos) {
      char* end = nullptr;
      double sv = strtod(s.c_str() + p + 1, &end);
      if (end != s.c_str() + p + 1 && sv > 4 && sv < (double)(v[2] + v[3])) stepOut = sv;
    }
  }
  out.left = (LONG)(v[0] + 0.5);
  out.top = (LONG)(v[1] + 0.5);
  out.right = (LONG)(v[0] + v[2] + 0.5);
  out.bottom = (LONG)(v[1] + v[3] + 0.5);
  return true;
}

// Recognition window 'Recognition Params' sends a message whenever a value changes -
// with the five adjustment parameters (no time option) and auto-snap board still slow -
// user: 'auto board snap did not work because it did not use the link window's auto snap algorithm'
// Sync interval (ms): non-locked scan period
// recognition is a one-shot call with no scan cadence). The host is the single authority on disk (%TEMP%\GomokuTrainer.visrecog,
// both sides use the same recognition params for consistency), read back at startup and not reverting to defaults after restart.
// Every 'auto-snap board' sends the five thresholds with "algo":"sync","recog":{...} to the vision service - the **server captures
// the screen itself** (op=SCAN named pipe, fast lane), avoiding a full 'screen PNG -> shared memory -> server decode + fallback
// spawn separate process' round trip, so it is fast and accurate; if no board is found, fall back to the image path below.
static std::atomic<int> g_visRcGray(50);        // Gray offset (0-255)
static std::atomic<int> g_visRcBlackOff(96);    // Black offset (0-255)
static std::atomic<int> g_visRcWhiteOff(96);    // White offset (0-255)
static std::atomic<int> g_visRcBlackPct(33);    // Black ratio (0-100)
static std::atomic<int> g_visRcWhitePct(33);    // White ratio (0-100)

static std::wstring VisRecogPrefFile() {
  wchar_t tmp[MAX_PATH] = { 0 };
  GetTempPathW(MAX_PATH, tmp);
  return Join(std::wstring(tmp), L"GomokuTrainer.visrecog");
}

static void ClampVisRecog(int& gray, int& blackOff, int& whiteOff, int& blackPct, int& whitePct) {
  auto clamp = [](int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); };
  gray     = clamp(gray, 0, 255);
  blackOff = clamp(blackOff, 0, 255);
  whiteOff = clamp(whiteOff, 0, 255);
  blackPct = clamp(blackPct, 0, 100);
  whitePct = clamp(whitePct, 0, 100);
}

static std::string VisRecogJson() {
  char b[192];
  snprintf(b, sizeof(b),
           "{\"gray_offset\":%d,\"black_offset\":%d,\"white_offset\":%d,"
           "\"black_percent\":%d,\"white_percent\":%d}",
           g_visRcGray.load(), g_visRcBlackOff.load(), g_visRcWhiteOff.load(),
           g_visRcBlackPct.load(), g_visRcWhitePct.load());
  return std::string(b);
}

static void LoadVisRecogPrefs() {
  FILE* f = _wfopen(VisRecogPrefFile().c_str(), L"rb");
  if (!f) return;
  char buf[64] = { 0 };
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  int gr = 50, bo = 96, wo = 96, bp = 33, wp = 33;
  if (n == 0 || sscanf(buf, "%d|%d|%d|%d|%d", &gr, &bo, &wo, &bp, &wp) < 5) return;
  ClampVisRecog(gr, bo, wo, bp, wp);
  g_visRcGray.store(gr);
  g_visRcBlackOff.store(bo);
  g_visRcWhiteOff.store(wo);
  g_visRcBlackPct.store(bp);
  g_visRcWhitePct.store(wp);
  LogMsg("[vis] loaded recog params: " + VisRecogJson());
}

static void SaveVisRecogPrefs() {
  std::string line = std::to_string(g_visRcGray.load()) + "|" +
                     std::to_string(g_visRcBlackOff.load()) + "|" +
                     std::to_string(g_visRcWhiteOff.load()) + "|" +
                     std::to_string(g_visRcBlackPct.load()) + "|" +
                     std::to_string(g_visRcWhitePct.load());
  FILE* f = _wfopen(VisRecogPrefFile().c_str(), L"wb");
  if (!f) return;
  fwrite(line.data(), 1, line.size(), f);
  fclose(f);
}

static bool VisionScanScreen(const std::string& body, std::string& out);   // Server-side screen capture and recognition (fast lane)

// The 'Screenshot' floating window's auto-snap board uses only the server-side fast lane:
// board capture via the vision service, in-place on the host's side, no full-screen PNG pass.
// the request goes to the vision service, which captures the screen itself (op=SCAN named pipe), with sync thresholds (algo=sync)
// and the five recognition params; exclude cuts out this floating window's title bar (it overlaps the board's top edge and would disturb detection).
// The two old paths 'host captures full-screen PNG -> shared memory (VisionScanImage) -> server decodes' and the fallback
// spawning a separate process (--scan-image) are **removed entirely** (hard project constraint: auto-snap recognition must not keep the
// old shared-memory implementation path). Service unavailable just means the board cannot be found; manual framing still works.
static bool VselAutoFindRect(HWND h, RECT& br, double& step) {
  int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
  std::string body = std::string("{\"size\":15,\"algo\":\"sync\",\"recog\":") + VisRecogJson();
  if (h) {
    RECT wr;
    GetWindowRect(h, &wr);
    body += ",\"exclude\":[{\"x\":" + std::to_string(wr.left) +
            ",\"y\":" + std::to_string(wr.top) +
            ",\"w\":" + std::to_string((long long)(wr.right - wr.left)) +
            ",\"h\":" + std::to_string(VSEL_TITLE_H) + "}]";
  }
  body += "}";
  std::string out;
  if (!VisionScanScreen(body, out)) {
    LogMsg("[vis] auto find: vision scan unavailable (fast lane only)");
    return false;
  }
  if (!VselScanRect(out, br, step)) {
    LogMsg("[vis] auto find: no board in scan reply");
    return false;
  }
  br.left += vx; br.right += vx; br.top += vy; br.bottom += vy;
  return true;
}

static void VselAutoScan(HWND h) {
  if (g_vselAutoBusy.exchange(true)) return;
  std::thread([h] {
    RECT br;
    double step = 0;
    bool got = VselAutoFindRect(h, br, step);
    if (got) {
      g_vselStep = step;
      RECT* rp = new RECT(br);
      if (!PostMessageW(h, VSEL_WM_SNAP, 0, (LPARAM)rp)) delete rp;
    }
    g_vselAutoBusy = false;
  }).detach();
}

static LRESULT CALLBACK VselProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    
    case WM_WINDOWPOSCHANGING:
      return MarkerOnWndPosChanging(lp);
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        POINT pt; GetCursorPos(&pt); ScreenToClient(h, &pt);
        VselCursor(VselHit(h, pt.x, pt.y));
        return TRUE;
      }
      break;
    case WM_MOUSEMOVE: {
      int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
      if (g_vselDrag != VSEL_NONE && g_vselDrag != VSEL_BTN_SHOT && g_vselDrag != VSEL_BTN_CLOSE) {
        POINT pt; GetCursorPos(&pt);
        int dx = pt.x - g_vselDragPt.x, dy = pt.y - g_vselDragPt.y;
        RECT r = g_vselDragRect;
        switch (g_vselDrag) {
          case VSEL_MOVE: r.left += dx; r.right += dx; r.top += dy; r.bottom += dy; break;
          case VSEL_L: r.left  += dx; break;
          case VSEL_R: r.right += dx; break;
          case VSEL_T: r.top   += dy; break;
          case VSEL_B: r.bottom += dy; break;
          case VSEL_TL: r.left += dx; r.top += dy; break;
          case VSEL_TR: r.right += dx; r.top += dy; break;
          case VSEL_BL: r.left += dx; r.bottom += dy; break;
          case VSEL_BR: r.right += dx; r.bottom += dy; break;
          default: break;
        }
        
        int minW = VsS(330), minH = VSEL_TITLE_H + VsS(60);
        
        if (g_vselBtnSpan > 0 && g_vselBtnSpan + VsS(30) > minW) minW = g_vselBtnSpan + VsS(30);
        if (r.right - r.left < minW) {
          if (g_vselDrag == VSEL_L || g_vselDrag == VSEL_TL || g_vselDrag == VSEL_BL)
            r.left = r.right - minW;
          else r.right = r.left + minW;
        }
        if (r.bottom - r.top < minH) {
          if (g_vselDrag == VSEL_T || g_vselDrag == VSEL_TL || g_vselDrag == VSEL_TR)
            r.top = r.bottom - minH;
          else r.bottom = r.top + minH;
        }
        SetWindowPos(h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        VselPaint(h);
        return 0;
      }
      int hit = VselHit(h, mx, my);
      int hov = (hit == VSEL_BTN_SHOT || hit == VSEL_BTN_CLOSE || hit == VSEL_BTN_AUTO) ? hit : VSEL_NONE;
      if (hov != g_vselHoverBtn) { g_vselHoverBtn = hov; VselPaint(h); }
      VselCursor(hit);
      return 0;
    }
    case WM_LBUTTONDOWN: {
      int hit = VselHit(h, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
      if (hit == VSEL_BTN_SHOT || hit == VSEL_BTN_CLOSE || hit == VSEL_BTN_AUTO) {
        g_vselPressBtn = hit; VselPaint(h);
        SetCapture(h);
        return 0;
      }
      if (hit == VSEL_NONE) return 0;
      g_vselDrag = hit;
      GetCursorPos(&g_vselDragPt);
      GetWindowRect(h, &g_vselDragRect);
      SetCapture(h);
      return 0;
    }
    case WM_LBUTTONUP: {
      ReleaseCapture();
      if (g_vselPressBtn != VSEL_NONE) {
        int hit = VselHit(h, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        int pressed = g_vselPressBtn;
        g_vselPressBtn = VSEL_NONE;
        if (hit == pressed) {
          if (pressed == VSEL_BTN_AUTO) {
            g_vselAuto = !g_vselAuto;
            VselSaveAuto(g_vselAuto);        
            LogMsg(std::string("[vis] auto snap ") + (g_vselAuto ? "on" : "off"));
            if (g_vselAuto) VselAutoScan(h); 
            VselPaint(h);
            return 0;
          }
          if (pressed == VSEL_BTN_SHOT) {
            VselShot(h);                     
          } else {
            LogMsg("[vis] hollow select closed");
            VselClose();
            PostToVisPageSoon("{\"type\":\"visShotCancel\"}");
          }
          return 0;
        }
        VselPaint(h);
        return 0;
      }
      g_vselDrag = VSEL_NONE;
      return 0;
    }
    case WM_TIMER:
      if (wp == 1 && g_vselAuto && g_vselDrag == VSEL_NONE) VselAutoScan(h);
      MarkerRaiseTopmost(h);   
      return 0;
    case VSEL_WM_SNAP: {
      
      RECT* rp = (RECT*)lp;
      if (!rp) return 0;
      RECT b = *rp;
      delete rp;
      if (!g_vselAuto || g_vselDrag != VSEL_NONE) return 0;
      
      LONG bw = b.right - b.left, bh = b.bottom - b.top;
      double step = (g_vselStep > 0) ? g_vselStep : (double)bw / 14.0;
      int pad = (int)(step * 0.6 + 0.5);
      if (pad < 6) pad = 6;
      LONG x = b.left - pad, y = b.top - pad - VSEL_TITLE_H;
      LONG w = bw + pad * 2;
      LONG hh = bh + pad * 2 + VSEL_TITLE_H;
      int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
      int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
      int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
      if (y < vy) y = vy;                      
      if (x < vx) { w -= (vx - x); x = vx; }   
      if (y + hh > vy + vh) hh = vy + vh - y;
      if (x + w > vx + vw) w = vx + vw - x;
      RECT cur;
      GetWindowRect(h, &cur);
      int dx = cur.left - x, dy = cur.top - y;
      int dw = (cur.right - cur.left) - (int)w, dh = (cur.bottom - cur.top) - (int)hh;
      if (dx > -6 && dx < 6 && dy > -6 && dy < 6 &&
          dw > -6 && dw < 6 && dh > -6 && dh < 6)
        return 0;                              
      MoveWindow(h, x, y, w, hh, TRUE);
      VselPaint(h);
      LogMsg("[vis] auto snap -> board rect");
      return 0;
    }
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) {
        LogMsg("[vis] hollow select cancelled (esc)");
        VselClose();
        PostToVisPageSoon("{\"type\":\"visShotCancel\"}");
      }
      return 0;
    case WM_SIZE:
      VselPaint(h);
      return 0;
    
    case WM_CLOSE:
      VselClose();
      return 0;
    case WM_DESTROY:
      KillTimer(h, 1);
      g_visSelHwnd = nullptr;
      return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

static void RunVisHollowSelect() {
  
  GdiplusEnsure();
  static const wchar_t* kCls = L"GbCalcVisHollow";
  WNDCLASSEXW wc;
  ZeroMemory(&wc, sizeof(wc));
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = VselProc;
  wc.hInstance = g_hInst;
  wc.lpszClassName = kCls;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  RegisterClassExW(&wc);
  RECT wa = { 0, 0, 0, 0 };
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
  int w = VsS(480), h = VsS(360) + VSEL_TITLE_H;     
  int x = wa.left + (wa.right - wa.left - w) / 2;
  int y = wa.top + (wa.bottom - wa.top - h) / 2;
  g_visSelHwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW,
                                 kCls, nullptr, WS_POPUP, x, y, w, h,
                                 nullptr, nullptr, g_hInst, nullptr);
  if (!g_visSelHwnd) {
    LogMsg("[vis] failed to create hollow select window");
    PostToVisPageSoon("{\"type\":\"visShotFail\"}");
    return;
  }
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif
  
  {
    char cap[8] = { 0 };
    if (GetEnvironmentVariableA("GB_TEST_CAPTURABLE", cap, sizeof(cap)) && cap[0] == '1') {
      LogMsg("[vis] (test) self-capture allowed -> hollow select left capturable on purpose");
    } else {
      MarkerExcludeFromCapture(g_visSelHwnd, "vis", false);
    }
  }
  ShowWindow(g_visSelHwnd, SW_SHOWNORMAL);
  VselPaint(g_visSelHwnd);
  SetTimer(g_visSelHwnd, 1, 1200, nullptr);   
  LogMsg("[vis] hollow select opened (drag title to move, edges to resize, ESC to cancel)");
  MSG msg;
  while (IsWindow(g_visSelHwnd) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  LogMsg("[vis] hollow select loop ended");
}

static void StartVisShotFlow() {
  LogMsg("[vis] screenshot requested (hollow select)");
  if (g_visSelHwnd && IsWindow(g_visSelHwnd)) return;   
  RunVisHollowSelect();
}

static std::wstring FindVisionExe() {
  
  std::wstring sub = Join(Join(ExeDir(), L"Vision"), L"GomokuVision.exe");
  if (FileExists(sub)) return sub;
  std::wstring c = Join(ExeDir(), L"GomokuVision.exe");
  if (FileExists(c)) return c;
  std::wstring up = ExeDir();
  for (int i = 0; i < 3; ++i) {
    size_t p = up.find_last_of(L"\\/");
    if (p == std::wstring::npos) break;
    up = up.substr(0, p);
    std::wstring c2 = Join(Join(up, L"desktop-vision"), L"build\\GomokuVision.exe");
    if (FileExists(c2)) return c2;
  }
  return L"";
}

static int VisionRecogPort() {
  static int p = 0;
  if (p) return p;
  char v[16] = {0};
  if (GetEnvironmentVariableA("GB_RECOG_PORT", v, sizeof(v)) && v[0]) {
    int n = atoi(v);
    if (n >= 1024 && n <= 65535) p = n;
  }
  if (!p) p = 8974;
  return p;
}
static int VisionScanPort() {
  static int p = 0;
  if (p) return p;
  char v[16] = {0};
  if (GetEnvironmentVariableA("GB_SCAN_PORT", v, sizeof(v)) && v[0]) {
    int n = atoi(v);
    if (n >= 1024 && n <= 65535) p = n;
  }
  if (!p) p = 8975;
  return p;
}

static bool VisionServiceUp(int idx);

// Priority state: recognition was slow late in the game because it competed for the vision lane -
// Priority state = WebView2 render HIGH / engine ABOVE_NORMAL / **vision NORMAL**.
// While the engine searches all cores with 12 threads, NORMAL recognition is scheduled last - increasingly visible in longer middlegames.
// Reserve 2 logical cores for recognition (GomokuVision pinned + HIGH, see CpuSplit):
// t=10 -> nps 2879K / nodes 5587K / depth 22 <- worst (neither fills SMT nor avoids scatter)
static void BoostVisionPriority(HANDLE h) {
  if (!h) return;
  if (SetPriorityClass(h, HIGH_PRIORITY_CLASS))
    LogMsg("[vis] vision process priority -> HIGH (识别优先于引擎搜索)");
}

static void BoostExistingVisionPriority() {
  static std::atomic<bool> done{ false };
  bool expect = false;
  if (!done.compare_exchange_strong(expect, true)) return;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return;
  PROCESSENTRY32W pe; pe.dwSize = sizeof(pe);
  int n = 0;
  if (Process32FirstW(snap, &pe)) {
    do {
      if (_wcsicmp(pe.szExeFile, L"GomokuVision.exe") == 0) {
        HANDLE h = OpenProcess(PROCESS_SET_INFORMATION, FALSE, pe.th32ProcessID);
        if (h) {
          if (SetPriorityClass(h, HIGH_PRIORITY_CLASS)) ++n;
          CloseHandle(h);
        }
      }
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  if (n > 0) LogMsg("[vis] reusing vision service -> priority HIGH (" + std::to_string(n) + " process)");
}

static void VisionSpawnDetached(const std::wstring& exe, const std::wstring& cwd) {
  std::wstring cmd = L"\"" + exe + L"\"";
  STARTUPINFOW si; ZeroMemory(&si, sizeof(si)); si.cb = sizeof(si);
  PROCESS_INFORMATION pi; ZeroMemory(&pi, sizeof(pi));
  std::vector<wchar_t> buf(cmd.begin(), cmd.end()); buf.push_back(0);
  
  if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE,
                     CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr,
                     cwd.empty() ? nullptr : cwd.c_str(), &si, &pi)) {
    CloseHandle(pi.hThread);
    if (g_job) AssignProcessToJobObject(g_job, pi.hProcess);   
    ApplyVisionAffinity(pi.hProcess);          
    BoostVisionPriority(pi.hProcess);
    ChildTrack(pi.hProcess);                   
    CloseHandle(pi.hProcess);
  } else {
    LogMsg("[vis] vision service spawn failed err=" + std::to_string(GetLastError()));
  }
}

static std::atomic<unsigned long long> g_visSpawnedAt(0);
static void EnsureVisionServer() {
  static std::atomic<int> seenAlive(0);
  static std::atomic<int> restarts(0);
  
  {
    static bool envPinned = false;
    if (!envPinned) {
      envPinned = true;
      SetEnvironmentVariableA("GB_RECOG_PORT", std::to_string(VisionRecogPort()).c_str());
      SetEnvironmentVariableA("GB_SCAN_PORT", std::to_string(VisionScanPort()).c_str());
      // On-machine measurement (2026-10-18 23:15): pinning the engine to engMask (0x5FFF, 14 LP) was **much slower** -
      // Recognition service screen capture (fast lane): host-side entry point - op=SCAN named pipe, handing 'full-screen capture + board
      SetEnvironmentVariableA("GB_VISION_HTTP", "0");
      SetEnvironmentVariableA("GB_PARENT_PID", std::to_string(GetCurrentProcessId()).c_str());
    }
  }
  BoostExistingVisionPriority();
  bool scanAlive = VisionServiceUp(1);              
  bool recogAlive = VisionServiceUp(0);
  if (scanAlive && recogAlive) {
    if (seenAlive.exchange(1) == 0) {
      static std::atomic<bool> told(false);
      if (!told.exchange(true))
        LogMsg("[vis] vision service :" + std::to_string(VisionRecogPort()) + "/:" +
               std::to_string(VisionScanPort()) + " already running, reusing it");
    }
    return;
  }
  if (seenAlive.exchange(0) == 1) {
    LogMsg("[vis] vision service went down (scan=" + std::string(scanAlive ? "up" : "down") +
           " recog=" + std::string(recogAlive ? "up" : "down") + ") -> restarting (restart #" +
           std::to_string(restarts.load() + 1) + ")");
  }
  std::wstring exe = FindVisionExe();
  if (exe.empty()) { LogMsg("[vis] GomokuVision.exe not found, cannot start vision service"); return; }
  unsigned long long now = GetTickCount64(), cur = g_visSpawnedAt.load();
  for (;;) {
    if (now - cur < 25000) return;                        
    if (g_visSpawnedAt.compare_exchange_weak(cur, now)) break;
  }
  std::wstring cwd = exe.substr(0, exe.find_last_of(L"\\/"));
  LogMsg("[vis] starting vision service GomokuVision.exe (both :" +
         std::to_string(VisionRecogPort()) + "/:" + std::to_string(VisionScanPort()) + ")");
  VisionSpawnDetached(exe, cwd);
  restarts.fetch_add(1);
}

static std::atomic<bool> g_visPrewarmStarted{ false };
static void PrewarmVisionServiceAsync() {
  bool expect = false;
  if (!g_visPrewarmStarted.compare_exchange_strong(expect, true)) return;
  std::thread([] {
    // vision exclusively takes the remaining 4 => long searches cannot crowd recognition. Disable with GB_CPU_SPLIT=0 (or GB_NO_CPU_SPLIT=1).
    // Fix: VisScanCall/VisPipeConnect do **not** start the service themselves; without an earlier EnsureVisionServer the fast lane could
    for (int i = 0; i < 60; ++i) {
      if (!g_running.load()) return;
      Sleep(100);
    }
    EnsureVisionServer();
    for (int i = 0; i < 40; ++i) {                        
      if (VisionServiceUp(0) && VisionServiceUp(1)) {
        LogMsg("[vis] prewarmed (vision service ready before first recognize)");
        return;
      }
      Sleep(300);
    }
    LogMsg("[vis] prewarm: service not ready in 12s (first recognize will retry)");
  }).detach();
}

namespace {

constexpr DWORD kVisPipeShmSize = 64u * 1024 * 1024;   
constexpr unsigned VISOP_SCAN = 2;                      
constexpr unsigned VISOP_SCAN_IMAGE = 3;                
constexpr unsigned VISOP_RECOGNIZE = 4;

struct VisPipeCtx {
  CRITICAL_SECTION cs;
  HANDLE pipe = nullptr;        
  bool hello = false;           
  HANDLE shm = nullptr;         
  void* view = nullptr;
  std::wstring shmName;         
  VisPipeCtx() { InitializeCriticalSection(&cs); }
  ~VisPipeCtx() {
    if (view) UnmapViewOfFile(view);
    if (shm) CloseHandle(shm);
    if (pipe) { DisconnectNamedPipe(pipe); CloseHandle(pipe); }
    DeleteCriticalSection(&cs);
  }
};
VisPipeCtx g_vpipe[2];          

bool VisPipeIo(HANDLE h, void* buf, DWORD n, bool write) {
  char* p = (char*)buf;
  while (n > 0) {
    DWORD x = 0;
    if (!(write ? WriteFile(h, p, n, &x, nullptr) : ReadFile(h, p, n, &x, nullptr)) || x == 0)
      return false;
    p += x; n -= x;
  }
  return true;
}

bool VisPipeFrame(HANDLE h, unsigned opcode, const void* payload, unsigned len, bool write) {
  unsigned char hdr[12];
  memcpy(hdr, "GBV1", 4);
  unsigned op = opcode;                     
  memcpy(hdr + 4, &op, 4);
  memcpy(hdr + 8, &len, 4);
  if (!VisPipeIo(h, hdr, 12, write)) return false;
  if (len && !VisPipeIo(h, (void*)payload, len, write)) return false;
  return true;
}

bool VisPipeConnect(VisPipeCtx& c, int idx) {
  
  wchar_t name[64];
  swprintf_s(name, L"\\\\.\\pipe\\GomokuVision.%s.%d",
             (idx == 0) ? L"recognize" : L"scan",
             (idx == 0) ? VisionRecogPort() : VisionScanPort());
  HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                         OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) { c.pipe = nullptr; c.hello = false; return false; }
  c.pipe = h;
  
  unsigned char hdr[12];
  if (!VisPipeFrame(h, 1, nullptr, 0, true) ||          
      !VisPipeIo(h, hdr, 12, false) ||
      memcmp(hdr, "GBV1", 4) != 0) {                    
    DisconnectNamedPipe(h); CloseHandle(h); c.pipe = nullptr; c.hello = false;
    return false;
  }
  unsigned plen = 0;
  memcpy(&plen, hdr + 8, 4);
  unsigned char pl[512];
  if (plen != 8 || plen > sizeof(pl) ||
      !VisPipeIo(h, pl, plen, false)) {                 
    DisconnectNamedPipe(h); CloseHandle(h); c.pipe = nullptr; c.hello = false;
    return false;
  }
  unsigned ver = 0, ready = 0;
  memcpy(&ver, pl, 4);
  memcpy(&ready, pl + 4, 4);
  if (ver != 1 || !ready) {                         
    DisconnectNamedPipe(h); CloseHandle(h); c.pipe = nullptr; c.hello = false;
    return false;
  }
  c.hello = true;
  return true;
}

bool VisPipeEnsureShm(VisPipeCtx& c) {
  if (c.shm && c.view) return true;
  wchar_t name[64];
  swprintf_s(name, L"GBV_SHM_%lu", (unsigned long)GetCurrentProcessId());
  HANDLE s = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                0, kVisPipeShmSize, name);
  if (!s) return false;
  void* v = MapViewOfFile(s, FILE_MAP_WRITE, 0, 0, 0);
  if (!v) { CloseHandle(s); return false; }
  c.shm = s; c.view = v; c.shmName = name;
  return true;
}

bool VisPipeCall(int idx, unsigned opcode, const unsigned char* img, int imgLen,
                 const std::string& extra, std::string& out) {
  VisPipeCtx& c = g_vpipe[idx];
  EnterCriticalSection(&c.cs);
  bool ok = false;
  std::string resp;
  if (VisPipeEnsureShm(c) && imgLen > 0 && (DWORD)imgLen <= kVisPipeShmSize) {
    for (int attempt = 0; attempt < 2 && !ok; ++attempt) {     
      if (!c.pipe && !VisPipeConnect(c, idx)) break;
      
      std::string nameUtf8;
      for (size_t i = 0; i < c.shmName.size(); ++i)
        nameUtf8.push_back((char)(c.shmName[i] & 0xFF));       
      std::vector<unsigned char> pl;
      unsigned nameLen = (unsigned)nameUtf8.size();
      const unsigned char* nm = (const unsigned char*)nameUtf8.data();
      pl.insert(pl.end(), (unsigned char*)&nameLen, (unsigned char*)&nameLen + 4);
      pl.insert(pl.end(), nm, nm + nameLen);
      unsigned off = 0, ilen = (unsigned)imgLen;
      pl.insert(pl.end(), (unsigned char*)&off, (unsigned char*)&off + 4);
      pl.insert(pl.end(), (unsigned char*)&ilen, (unsigned char*)&ilen + 4);
      if (opcode == VISOP_RECOGNIZE) {
        unsigned elen = (unsigned)extra.size();
        pl.insert(pl.end(), (unsigned char*)&elen, (unsigned char*)&elen + 4);
        if (elen) pl.insert(pl.end(), extra.begin(), extra.end());
      }
      
      memcpy(c.view, img, imgLen);
      unsigned char hdr[12];
      if (VisPipeFrame(c.pipe, opcode, pl.data(), (unsigned)pl.size(), true) &&
          VisPipeIo(c.pipe, hdr, 12, false) && memcmp(hdr, "GBV1", 4) == 0) {
        unsigned plen = 0;
        memcpy(&plen, hdr + 8, 4);
          if (plen >= 8 && plen <= 64u * 1024 * 1024) {
            std::vector<unsigned char> rp(plen);
            if (VisPipeIo(c.pipe, rp.data(), plen, false)) {
              unsigned status = 0, rlen = 0;
              memcpy(&status, rp.data(), 4);
              memcpy(&rlen, rp.data() + 4, 4);
              if (status == 0 && rlen + 8 == plen) {
                resp.assign((const char*)rp.data() + 8, rlen);
                ok = true;
              } else if (status == 2) {
                break;                                          
              }
            }
          }
        }
      if (!ok) {                                                
        DisconnectNamedPipe(c.pipe); CloseHandle(c.pipe);
        c.pipe = nullptr; c.hello = false;
      }
    }
  }
  if (ok) out = std::move(resp);
  LeaveCriticalSection(&c.cs);
  return ok;
}

}  

static bool VisionScanImage(const unsigned char* img, int len, std::string& out) {
  if (len <= 0) return false;
  EnsureVisionServer();          
  return VisPipeCall(1, VISOP_SCAN_IMAGE, img, len, std::string(), out);
}

static bool VisionRecognize(const unsigned char* img, int len, int size, bool nosnap,
                            const std::string& recogJson, std::string& out) {
  if (len <= 0) return false;
  EnsureVisionServer();
  // sync stone-reading branch via algo=sync + forceSync.
  // Log the key facts of a recognition result ('board found but 0 stones' vs 'sync loose thresholds / adaptive fallback saved it'):
  // This is the data path behind 'dragging a recognition parameter changes the recognition result'.
  std::string recog = recogJson.empty() ? VisRecogJson() : recogJson;
  std::string extra = std::string("{\"size\":") + std::to_string(size) +
                      (nosnap ? ",\"nosnap\":true" : "") +
                      ",\"algo\":\"sync\",\"recog\":" + recog + "}";
  return VisPipeCall(0, VISOP_RECOGNIZE, img, len, extra, out);
}

static bool VisScanCall(const std::string& body, std::string& out) {
  VisPipeCtx& c = g_vpipe[1];                           
  EnterCriticalSection(&c.cs);
  bool ok = false;
  std::string resp;
  for (int attempt = 0; attempt < 2 && !ok; ++attempt) {  
    if (!c.pipe && !VisPipeConnect(c, 1)) break;          
    
    std::vector<unsigned char> pl;
    unsigned blen = (unsigned)body.size();
    pl.insert(pl.end(), (unsigned char*)&blen, (unsigned char*)&blen + 4);
    if (blen) pl.insert(pl.end(), body.begin(), body.end());
    unsigned char hdr[12];
    if (VisPipeFrame(c.pipe, VISOP_SCAN, pl.data(), (unsigned)pl.size(), true) &&
        VisPipeIo(c.pipe, hdr, 12, false) && memcmp(hdr, "GBV1", 4) == 0) {
      unsigned plen = 0;
      memcpy(&plen, hdr + 8, 4);
      if (plen >= 8 && plen <= 64u * 1024 * 1024) {
        std::vector<unsigned char> rp(plen);
        if (VisPipeIo(c.pipe, rp.data(), plen, false)) {
          unsigned status = 0, rlen = 0;
          memcpy(&status, rp.data(), 4);
          memcpy(&rlen, rp.data() + 4, 4);
          if (status == 0 && rlen + 8 == plen) {
            resp.assign((const char*)rp.data() + 8, rlen);
            ok = true;
          } else if (status == 2) {
            break;                                       
          }
        }
      }
    }
    if (!ok) {                                           
      DisconnectNamedPipe(c.pipe); CloseHandle(c.pipe);
      c.pipe = nullptr; c.hello = false;
    }
  }
  if (ok) out = std::move(resp);
  LeaveCriticalSection(&c.cs);
  return ok;
}

// Consistent with the 2026-10-17 conclusion: **the engine is fastest when freely scheduled on all logical cores**;
// even if engine threads run on those cores they are only briefly interrupted by a recognition scan, far cheaper than cutting two cores itself.
// captures the screen itself or transfers a full-screen PNG. If the service cannot be reached, VisScanCall tries to start it and retries
// once; if it truly fails it returns false and the caller falls back to the image path.
// caller falls back to the image path as before
static bool VisionScanScreen(const std::string& body, std::string& out) {
  // Conclusion (same as 2026-10-17, do not flip again): **the engine is fastest freely scheduled on all logical cores**.
  // never connect => silently fell back to the old slow 'host captures full-screen PNG + spawn separate process' path
  // falling back to the old slow path was the direct cause of 'auto-snap / recognition is very slow'.
  EnsureVisionServer();
  return VisScanCall(body, out);
}

static bool VisionServiceUp(int idx) {
  idx &= 1;
  VisPipeCtx& c = g_vpipe[idx];
  EnterCriticalSection(&c.cs);
  bool ok = (c.pipe && c.hello) ? true : VisPipeConnect(c, idx);
  LeaveCriticalSection(&c.cs);
  return ok;
}

static void OpenImageFromPage(const std::string& s) {
  std::string data = JsonStrAfter(s, "\"data\":");
  std::string ext = JsonStrAfter(s, "\"ext\":");
  int idx = JsonIntAfter(s, "\"idx\":");
  for (size_t i = 0; i < ext.size(); i++) {         
    char ch = ext[i];
    if (ch >= 'A' && ch <= 'Z') ext[i] = (char)(ch - 'A' + 'a');
  }
  if (ext.empty() || ext.size() > 5 ||
      ext.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789") != std::string::npos) {
    ext = "png";                                  
  }
  size_t p = data.find("base64,");
  std::vector<unsigned char> bytes = (p == std::string::npos)
      ? std::vector<unsigned char>() : Base64Decode(data.substr(p + 7));
  if (bytes.empty()) { LogMsg("[vis] openImage: empty payload - nothing to open"); return; }

  wchar_t tmp[MAX_PATH] = { 0 };
  GetTempPathW(MAX_PATH, tmp);
  std::wstring path = Join(std::wstring(tmp), L"gbvis-open-" +
                           std::to_wstring(idx > 0 ? idx : 1) + L"." + Utf8ToWide(ext));
  {
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) { LogMsg("[vis] openImage: cannot write " + WideToUtf8(path)); return; }
    fwrite(bytes.data(), 1, bytes.size(), f);
    fclose(f);
  }
  if (TestFlag("GB_TEST_OPEN_IMAGE")) {
    LogMsg("[vis] openImage (test hook: not launching) -> " + WideToUtf8(path) +
           " (" + std::to_string(bytes.size()) + " bytes)");
    return;
  }
  HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
  LogMsg("[vis] openImage -> " + WideToUtf8(path) + " (" + std::to_string(bytes.size()) +
         " bytes), hinst=" + std::to_string((long long)(INT_PTR)r));
}

// Consistent with the 2026-10-17 conclusion: **the engine is fastest when freely scheduled on all logical cores**;
// '[recognize ok (244 bytes)]' alone cannot distinguish 'no board found', 'board found but zero stones', or a rescue by fallback.
// When spawning the fallback separate process, also send algo=sync plus the five thresholds, otherwise the only remaining channel
// Only string scanning, no full JSON parse (not needed here).
static int VisCountArrObjs(const std::string& s, const char* key) {
  size_t p = s.find(key);
  if (p == std::string::npos) return -1;
  p = s.find('[', p);
  if (p == std::string::npos) return -1;
  size_t q = s.find(']', p);
  if (q == std::string::npos) return -1;
  int n = 0;
  for (size_t i = p; i < q; ++i) if (s[i] == '{') ++n;
  return n;
}

static std::string VisResultSummary(const std::string& js) {
  std::string out = " found=";
  out += (js.find("\"found\": true") != std::string::npos ||
          js.find("\"found\":true") != std::string::npos) ? "1" : "0";
  out += " black=" + std::to_string(VisCountArrObjs(js, "\"black\""));
  out += " white=" + std::to_string(VisCountArrObjs(js, "\"white\""));
  std::string rd = JsonStrAfter(js, "\"reader\":");
  if (!rd.empty()) out += " reader=" + rd;
  if (js.find("\"sync_relaxed\"") != std::string::npos) {
    out += " relax=";
    std::string rb = JsonStrAfter(js, "\"sync_relax_black\":");
    std::string rw = JsonStrAfter(js, "\"sync_relax_white\":");
    out += rb.empty() ? "-" : rb;
    out += "/";
    out += rw.empty() ? "-" : rw;
  }
  if (js.find("\"sync_fallback\"") != std::string::npos) {
    std::string fbv = JsonStrAfter(js, "\"sync_fallback\":");
    out += " fallback=" + (fbv.empty() ? std::string("1") : fbv);
  }
  if (out.find("found=0") != std::string::npos) {
    std::string why = JsonStrAfter(js, "\"reason\":");
    if (!why.empty()) out += " reason=" + why;
  }
  return out;
}

static void RunVisionForVis(std::string req) {
  std::string mode = JsonStrAfter(req, "\"mode\":");
  std::string data = JsonStrAfter(req, "\"data\":");
  std::string seq = JsonStrAfter(req, "\"seq\":");     
  
  std::string nosnap = JsonStrAfter(req, "\"nosnap\":");
  bool skipSnap = nosnap.find("true") != std::string::npos;
  for (size_t i = 0; i < seq.size();) {                
    if (seq[i] < '0' || seq[i] > '9') { seq.erase(i, 1); continue; }
    ++i;
  }
  if (mode != "scan") mode = "image";

  // On-machine measurement (2026-10-18 23:15): pinning the engine to engMask (0x5FFF, 14 LP) was **much slower** -
  // Recognition params (five) were simply not sent with the recognition request - the host's extra held only size/nosnap,
  // so the server ran the old recognize() (dark-detail projection), for which thresholds are naturally ineffective.
  // on-machine log: pinned engMask (14 LP) = 644K nps, all-core free scheduling = 3392K nps (5x).
  int rcGray     = JsonIntAfter(req, "\"gray_offset\":");
  int rcBlackOff = JsonIntAfter(req, "\"black_offset\":");
  int rcWhiteOff = JsonIntAfter(req, "\"white_offset\":");
  int rcBlackPct = JsonIntAfter(req, "\"black_percent\":");
  int rcWhitePct = JsonIntAfter(req, "\"white_percent\":");
  if (rcGray < 0)     rcGray     = g_visRcGray.load();
  if (rcBlackOff < 0) rcBlackOff = g_visRcBlackOff.load();
  if (rcWhiteOff < 0) rcWhiteOff = g_visRcWhiteOff.load();
  if (rcBlackPct < 0) rcBlackPct = g_visRcBlackPct.load();
  if (rcWhitePct < 0) rcWhitePct = g_visRcWhitePct.load();
  ClampVisRecog(rcGray, rcBlackOff, rcWhiteOff, rcBlackPct, rcWhitePct);
  std::string recogJson = std::string("{\"gray_offset\":") + std::to_string(rcGray) +
      ",\"black_offset\":" + std::to_string(rcBlackOff) +
      ",\"white_offset\":" + std::to_string(rcWhiteOff) +
      ",\"black_percent\":" + std::to_string(rcBlackPct) +
      ",\"white_percent\":" + std::to_string(rcWhitePct) + "}";

  LogMsg("[vis] recognize requested (mode=" + mode + ", payload=" +
         std::to_string(data.size()) + " chars)");
  auto fail = [&](const char* why) {
    LogMsg(std::string("[vis] recognize failed: ") + why);
    PostToVisPageSoon("{\"type\":\"visResult\",\"mode\":\"" + mode +
                      (seq.empty() ? "" : "\",\"seq\":" + seq) +
                      "\",\"result\":{\"ok\":false,\"err\":" + JsonQuote(why) + "}}");
  };
  size_t p = data.find("base64,");
  std::vector<unsigned char> bytes = (p == std::string::npos)
      ? std::vector<unsigned char>() : Base64Decode(data.substr(p + 7));
  if (bytes.empty()) { fail("bad image payload"); return; }

  // Modular test model: when a Vision-test folder ships with the app, the
  // Vision capture window runs the one-shot Zhizi test recognizer; the shared
  // formal service (used by board-linking) is never touched. Deleting the
  // Vision-test folder restores the formal model for the capture window too.
  std::wstring testExe = Join(Join(ExeDir(), L"Vision-test"), L"GomokuVision.exe");
  bool visUseTest = FileExists(testExe);
  {
    int boardSize = JsonIntAfter(req, "\"size\":");
    if (boardSize < 9 || boardSize > 25) boardSize = 15;   
    std::string js;
    bool ok = false;
    if (!visUseTest) {
      // Conclusion (same as 2026-10-17, do not flip again): **the engine is fastest freely scheduled on all logical cores**.
      // Vision process is de-HTTPed: pure named pipe + shared memory (VisPipeCall => \\.\pipe\GomokuVision.<role>.<port>), no TCP at all.
      if (mode == "scan")
        ok = VisionScanImage(bytes.data(), (int)bytes.size(), js);
      else
        ok = VisionRecognize(bytes.data(), (int)bytes.size(), boardSize, skipSnap, recogJson, js);
      if (ok) {
        LogMsg("[vis] recognize ok (" + std::to_string(js.size()) +
               " bytes, mode=" + mode + ", via named pipe)" + VisResultSummary(js));
        PostToVisPageSoon("{\"type\":\"visResult\",\"mode\":\"" + mode +
                          (seq.empty() ? "" : "\",\"seq\":" + seq) +
                          "\",\"result\":" + js + "}");
        return;
      }
      LogMsg("[vis] pipe path unavailable -> spawn fallback (mode=" + mode + ")");
    } else {
      LogMsg("[vis] test model (Vision-test) -> one-shot CLI recognizer (mode=" + mode + ")");
    }
  }

  std::wstring exe = visUseTest ? testExe : FindVisionExe();
  if (exe.empty()) { fail("GomokuVision.exe not found"); return; }

  wchar_t tmp[MAX_PATH] = { 0 };
  GetTempPathW(MAX_PATH, tmp);
  std::wstring imgPath = Join(std::wstring(tmp), L"gbvis-req.img");
  {
    FILE* f = _wfopen(imgPath.c_str(), L"wb");
    if (!f) { fail("cannot write temp image"); return; }
    fwrite(bytes.data(), 1, bytes.size(), f);
    fclose(f);
  }
  
  // same position, same 2000 ms: pinned Speed 644K / Node 1272K, unpinned 3392K / Node 6690K (5x).
  // recognition fell back to the old algorithm (thresholds ineffective again).
  std::wstring syncArgs;
  if (mode != "scan") {
    syncArgs = L" --algo sync --recog " +
               Utf8ToWide(std::to_string(rcGray) + "," + std::to_string(rcBlackOff) + "," +
                          std::to_string(rcWhiteOff) + "," + std::to_string(rcBlackPct) + "," +
                          std::to_string(rcWhitePct));
  }
  std::wstring cmd = L"\"" + exe + L"\" " +
                     (mode == "scan" ? L"--scan-image" : L"--recognize-image") +
                     L" \"" + imgPath + L"\"" + (skipSnap ? L" --nosnap" : L"") + syncArgs;
  std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end()); cmdBuf.push_back(0);

  SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
  HANDLE rd = nullptr, wr = nullptr;
  if (!CreatePipe(&rd, &wr, &sa, 0)) { fail("cannot create pipe"); return; }
  SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);     
  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdOutput = wr;
  si.hStdError = wr;
  PROCESS_INFORMATION pi = {};
  std::wstring cwd = exe.substr(0, exe.find_last_of(L"\\/"));
  
  BOOL ok = CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, TRUE,
                           CREATE_NO_WINDOW, nullptr, cwd.c_str(), &si, &pi);
  CloseHandle(wr);                       
  if (!ok) { CloseHandle(rd); fail("spawn failed"); DeleteFileW(imgPath.c_str()); return; }
  CloseHandle(pi.hThread);
  ApplyVisionAffinity(pi.hProcess);      
  if (g_job) AssignProcessToJobObject(g_job, pi.hProcess);   
  ChildTrack(pi.hProcess);               

  std::string out;
  char buf[4096];
  DWORD n = 0;
  while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n > 0) out.append(buf, n);
  CloseHandle(rd);
  
  DWORD wait = WaitForSingleObject(pi.hProcess, 10000);
  if (wait != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
  CloseHandle(pi.hProcess);
  DeleteFileW(imgPath.c_str());

  while (!out.empty() && (unsigned char)out.front() <= ' ') out.erase(0, 1);
  while (!out.empty() && (unsigned char)out.back() <= ' ') out.pop_back();
  if (out.empty() || out[0] != '{') { fail("no recognizer output"); return; }
  LogMsg("[vis] recognize ok (" + std::to_string(out.size()) + " bytes, mode=" + mode + ")" +
         VisResultSummary(out));
  PostToVisPageSoon("{\"type\":\"visResult\",\"mode\":\"" + mode +
                    (seq.empty() ? "" : "\",\"seq\":" + seq) +
                    "\",\"result\":" + out + "}");
}

static std::wstring ReadClipboardText() {
  std::wstring out;
  if (!OpenClipboard(g_hwnd)) return out;
  HANDLE h = GetClipboardData(CF_UNICODETEXT);
  if (h) {
    const wchar_t* p = (const wchar_t*)GlobalLock(h);
    if (p) { out.assign(p); GlobalUnlock(h); }
  }
  CloseClipboard();
  return out;
}
// When an item is clicked in the Win+V clipboard panel the system does not always deliver a paste to the WebView.
// While the code panel is open, poll the clipboard sequence number and push the text to the page when it changes.
static bool g_clipWatchOn = false;
static DWORD g_clipWatchSeq = 0;
static std::wstring g_clipWatchLast;
static void StartClipWatch() {
  if (!g_hwnd || !IsWindow(g_hwnd)) return;
  g_clipWatchOn = true;
  g_clipWatchSeq = GetClipboardSequenceNumber();
  g_clipWatchLast = ReadClipboardText();
  SetTimer(g_hwnd, kMainTimerClipWatch, 250, nullptr);
}
static void StopClipWatch() {
  g_clipWatchOn = false;
  if (g_hwnd && IsWindow(g_hwnd)) KillTimer(g_hwnd, kMainTimerClipWatch);
}
static bool WriteClipboardText(const std::wstring& s) {
  if (!OpenClipboard(g_hwnd)) return false;
  EmptyClipboard();
  size_t bytes = (s.size() + 1) * sizeof(wchar_t);
  HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (!h) { CloseClipboard(); return false; }
  void* p = GlobalLock(h);
  if (p) {
    memcpy(p, s.c_str(), bytes);
    GlobalUnlock(h);
    SetClipboardData(CF_UNICODETEXT, h);
  } else {
    GlobalFree(h);
  }
  CloseClipboard();
  return true;
}

static int        g_threads = 0;      
static int        g_hashMB = 0;       

static int        g_linkCfgSeen = 0;

// Cache at startup: no later affinity/Job restriction may change this value -
// otherwise the chain 'pin cores -> smaller core count -> smaller drop-down cap -> user preference clamped' repeats.
static int CpuCount() {
  static const int cached = [] {
    SYSTEM_INFO si; GetNativeSystemInfo(&si);
    return (int)si.dwNumberOfProcessors;
  }();
  return cached > 0 ? cached : 4;
}
// Drop-down cap = local logical cores minus reserved cores (left for WebView2 render / vision / sub·fwd lanes).
// Thread cap changed from n-4 to n-2 (user: 'I want threads cooperating, not fighting'):
// Thread cap changed from `n-4` to `n-2` (user: 'I want multiple threads working together, not fighting').
// Measured (AMD 8845H, 8 cores / 16 threads, interleaved 4 rounds, cold start, same position, 2000 ms):
// t=16 -> nps 4678K / nodes 9334K / depth 30 <- full SMT, fastest
// t=12 -> nps 3567K / nodes 7117K / depth 29 <- old cap
// and save() froze it into localStorage => **all existing users** ran only half the threads (6); the engine loaded fine but nps/depth
// Pattern: **fast at both ends, slow in between** - 8-12 threads ('more than physical cores but not enough to fill SMT') fight:
// Windows puts two threads on the two SMT siblings of one physical core, and on this machine siblings have adjacent numbers
// (0,1)(2,3)... so two threads compete for the same execution units. Filling all logical cores gives one thread per LP,
// filling all logical cores gives one thread per LP, a natural 1:1 mapping, and is actually fastest.
// The recognition process stays pinned to visMask (2 LPs here) + HIGH - it uses the 'spare cores in the quota';
// this machine => 14 threads; a 4-core small machine => 3 threads + 1 core for recognition.
static int PhysCoreCount();   // Implementation is later in this file (used first at line ~2295).

// Recommended tier (auto): conservative optimum, used on first launch.
// Convention = physical core count, computed on each machine, no longer hard-coded 'logical cores - 2'.
// Basis: tools/thread-quality.js systematic bench on 8P/16L - T1 23.3 / T4 23.3 / T8 24.3 /
// T14 22.3, and 1->8 threads produced identical moves 100% of the time. Logical cores (SMT siblings) are **negative** for AB search:
// two threads compete for one set of execution units, the main thread slows, and thermal throttling becomes more likely.
// - 4-core thin laptop -> 4 - 8-core mainstream -> 8 - 16-core workstation -> 16 - <=2 cores -> unchanged
static int ThreadsMax() {
  int phys = PhysCoreCount();
  int n    = CpuCount();
  if (n < 1) n = 1;
  int t = (phys >= 2) ? phys : ((n >= 8) ? n - 2 : n - 1);
  if (t < 1) t = 1;
  if (t > n) t = n;
  return t;
}

// v4.39 used `S.cores = maxT` (16 logical cores here => 12 threads); a later build changed the factory default to 'half the cores'
// First-launch default = **drop-down cap** (user: 'speed and depth far below 4.39', 'not smart enough'):
// delaying real threads'): the previous 2/3 **physical core** split gave the engine only 6 physical cores (12 logical) here,
// were half of 4.39. Now aligned with ThreadsMax(); the UI's host message and CalcFullThreads() auto tier share the same value
// message and CalcFullThreads() auto tier share the same value (default convention lives only in the host).
// Do not revert to 'half the cores'.
static int ThreadsDefault() {
  int t = ThreadsMax();
  if (t < 1) t = 1;
  return t;
}

static int MemTotalMB() {
  MEMORYSTATUSEX ms;
  ms.dwLength = sizeof(ms);
  if (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys > 0)
    return (int)(ms.ullTotalPhys / (1024ull * 1024ull));
  return 4096;
}

static int MemAvailMB() {
  MEMORYSTATUSEX ms;
  ms.dwLength = sizeof(ms);
  if (GlobalMemoryStatusEx(&ms) && ms.ullAvailPhys > 0)
    return (int)(ms.ullAvailPhys / (1024ull * 1024ull));
  return MemTotalMB() / 2;
}

// Vendor and hybrid-architecture detection (user: 'different chip adaptation per machine, write optimization patches per Intel/AMD specs'):
// vendor and hybrid-architecture detection: write optimization / affinity patches per Intel / AMD spec
// - VendorIdentifier = "AuthenticAMD" / "GenuineIntel" (registry, same source as CpuName, zero cost)
// - hybrid architecture (Intel 12th gen+ P/E cores) = two EfficiencyClass values among physical cores.
// AMD reports all zeros => always classified non-hybrid, still using the 'one primary per core' policy.
static std::string CpuVendor() {
  HKEY hk = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                    L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                    0, KEY_READ, &hk) != ERROR_SUCCESS || !hk)
    return "";
  wchar_t buf[64] = {0};
  DWORD sz = sizeof(buf), ty = 0;
  LONG r = RegQueryValueExW(hk, L"VendorIdentifier", nullptr, &ty, (LPBYTE)buf, &sz);
  RegCloseKey(hk);
  if (r != ERROR_SUCCESS || ty != REG_SZ) return "";
  return WideToUtf8(buf);
}

static bool HasHybridCores() {
  DWORD len = 0;
  if (!GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len) || !len) return false;
  std::vector<char> buf(len);
  if (!GetLogicalProcessorInformationEx(RelationProcessorCore,
          (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &len)) return false;
  DWORD o = 0;
  bool perf = false, eff = false;
  while (o < len) {
    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX pi =
        (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf.data() + o);
    if (pi->Relationship == RelationProcessorCore) {
      if (pi->Processor.EfficiencyClass == 0) perf = true; else eff = true;
    }
    o += pi->Size;
  }
  return perf && eff;
}

static std::string CpuName() {
  HKEY hk = nullptr;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                    L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0",
                    0, KEY_READ, &hk) != ERROR_SUCCESS || !hk)
    return "";
  wchar_t buf[256] = {0};
  DWORD sz = sizeof(buf), ty = 0;
  LONG r = RegQueryValueExW(hk, L"ProcessorNameString", nullptr, &ty, (LPBYTE)buf, &sz);
  RegCloseKey(hk);
  if (r != ERROR_SUCCESS || ty != REG_SZ) return "";
  std::string v = WideToUtf8(buf);
  
  std::string o;
  bool sp = false;
  for (size_t i = 0; i < v.size(); ++i) {
    unsigned char c = (unsigned char)v[i];
    if (c == ' ' || c == '	') { if (!o.empty()) sp = true; continue; }
    if (sp) { o += ' '; sp = false; }
    o += (char)c;
  }
  return o;
}

static int PhysCoreCount() {
  DWORD len = 0;
  if (!GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len)) {
    if (GetLastError() != ERROR_INSUFFICIENT_BUFFER) return (int)std::thread::hardware_concurrency();
  }
  std::vector<char> buf(len ? len : 4096);
  if (!GetLogicalProcessorInformationEx(RelationProcessorCore,
                                        (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &len))
    return (int)std::thread::hardware_concurrency();
  int cores = 0;
  DWORD off = 0;
  while (off < len) {
    PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX pi =
        (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf.data() + off);
    if (pi->Relationship == RelationProcessorCore) cores++;
    off += pi->Size;
  }
  if (cores < 1) return (int)std::thread::hardware_concurrency();
  return cores;
}

struct CpuSplitInfo {
  bool active = false;
  int  physCores = 0, engCores = 0, visCores = 0;   
  int  engCPUs = 0,  visCPUs = 0;                   
  DWORD_PTR engMask = 0, visMask = 0;
  std::string why;                                  
};

// Forward declaration (CpuSplit needs the mask computed from the **current user thread count**)
static std::atomic<int> g_usrThreads{0};             // User thread preference (0 = auto = all cores)


static int PopCountPtr(DWORD_PTR v) {
  int n = 0;
  while (v) { v &= (v - 1); ++n; }
  return n;
}

static const CpuSplitInfo& CpuSplit() {
  // Mask recomputed from the current user thread count, not fixed once per process:
  // dropping threads from 12 to 8 should give vision four more logical cores - the literal reading of 'only idle cores go to recognition'.
  // the literal reading of 'only idle cores go to recognition': engine gets the cores it asks for, the rest to recognition.
  // **Fixed to ThreadsMax() (does not follow the current thread count)**: the mask must stay consistent for the process lifetime,
  // otherwise 'one mask at engine spawn, another at host pin' overlaps and makes them fight over cores.
  // when the user lowers threads the engine has fewer threads but the mask is unchanged, so vision keeps its cores - recognition does not slow.
  int needWanted = ThreadsMax();
  static std::mutex csMu;
  static CpuSplitInfo cache;
  static int cachedNeed = -1;
  std::lock_guard<std::mutex> lk(csMu);
  if (cachedNeed == needWanted) return cache;
  cachedNeed = needWanted;
  cache = [needWanted] {
    CpuSplitInfo inf;
    
    // Core isolation enabled by default (user: 'give vision unused cores, recognition will never slow down'):
    // only the idle logical CPUs beyond the thread cap go to recognition; the engine always has >= its thread cap.
    // the vision process is pinned to physical cores outside the engine's thread cap; 12 engine threads take 12 logical cores,
    // a natural 1:1 mapping, and is actually fastest.
    char on[4] = {0};
    bool want = true;
    if (GetEnvironmentVariableA("GB_CPU_SPLIT", on, sizeof(on)) > 0 && on[0] == '0') want = false;
    if (!want) {
      inf.physCores = PhysCoreCount();
      inf.why = "默认不切核（引擎/识别/宿主共用全部逻辑核；GB_CPU_SPLIT=1 可开启隔离）";
      return inf;
    }
    char off[4] = {0};
    if (GetEnvironmentVariableA("GB_NO_CPU_SPLIT", off, sizeof(off)) > 0 && off[0] == '1') {
      inf.physCores = PhysCoreCount();
      inf.why = "GB_NO_CPU_SPLIT=1（排障杀开关）";
      return inf;
    }
    
    // Collect each physical core together with its EfficiencyClass.
    // Intel 12th gen+ hybrids (P-core + E-core) are distinguished by this field:
    // a smaller EfficiencyClass means more performance-oriented. AMD is all 0, equivalent to 'all P cores'.
    // Sort so P cores get threads first - otherwise Windows spreads engine threads onto E cores,
    // where integer throughput is lower at the same thread count (no SMT, weaker frequency and cache).
    struct CoreGrp { DWORD_PTR mask; int eff; };
    std::vector<CoreGrp> groups;
    DWORD len = 0;
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &len) &&
        GetLastError() != ERROR_INSUFFICIENT_BUFFER) len = 0;
    if (len) {
      std::vector<char> buf(len);
      if (GetLogicalProcessorInformationEx(RelationProcessorCore,
              (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &len)) {
        DWORD o = 0;
        while (o < len) {
          PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX pi =
              (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf.data() + o);
          if (pi->Relationship == RelationProcessorCore && pi->Processor.GroupCount >= 1) {
            if (pi->Processor.GroupCount > 1 || pi->Processor.GroupMask[0].Group != 0) {
              inf.physCores = (int)groups.size();
              inf.why = "多处理器组（>64 逻辑核）";
              return inf;
            }
            groups.push_back({ (DWORD_PTR)pi->Processor.GroupMask[0].Mask,
                               (int)pi->Processor.EfficiencyClass });
          }
          o += pi->Size;
        }
      }
    }
    int n = (int)groups.size();
    if (n < 1) {
      inf.physCores = PhysCoreCount();
      inf.why = "取不到物理核拓扑";
      return inf;
    }
    inf.physCores = n;
    if (n < 3) { inf.why = "物理核不足 3 个"; return inf; }
    std::stable_sort(groups.begin(), groups.end(),
                     [](const CoreGrp& a, const CoreGrp& b) { return a.eff < b.eff; });
    // Second fix (user: 'user picked 8 threads but there are a dozen more in the system; give some spare ones to vision without
    // 2) add SMT siblings if not enough
    // two fewer than all cores - nps measurably dropped.
    // Correct convention: engine first takes 'the first logical CPU (primary) of each physical core'; N search threads each occupy
    // => host message becomes cpu=4 / threadsMax=3 / memMB=4096 (fallback)
    // Determined by the outer layer from the current user thread count
    int need = needWanted;                    // Consistent with the 2026-10-17 conclusion: the engine is fastest when freely scheduled on all logical cores;
    if (need < 1) need = 1;
    if (need > (int)CpuCount() - 1) {         // Reserve at least 1 logical core for recognition
      inf.why = "逻辑核不足（引擎上限 " + std::to_string(need) + " / 共 " +
                std::to_string(CpuCount()) + "）";
      return inf;
    }
    DWORD_PTR all = 0, em = 0;
    for (int i = 0; i < n; ++i) all |= groups[i].mask;
    for (int i = 0; i < n; ++i) {              // 1) one primary per physical core (already sorted by eff => P cores first)
      DWORD_PTR g = groups[i].mask;
      if (g) em |= (g & (~g + 1));
    }
    int have = PopCountPtr(em);
    for (int i = 0; i < n && have < need; ++i) {   // 2) add SMT siblings if not enough
      DWORD_PTR rest = groups[i].mask & ~em;
      while (rest && have < need) {
        DWORD_PTR low = rest & (~rest + 1);
        em |= low; rest &= ~low; ++have;
      }
    }
    DWORD_PTR vm = all & ~em;                  // 3) everything else goes to recognition
    inf.engMask = em; inf.visMask = vm;
    inf.engCPUs = PopCountPtr(em); inf.visCPUs = PopCountPtr(vm);
    inf.engCores = inf.engCPUs; inf.visCores = inf.visCPUs;
    inf.active = (em != 0 && vm != 0 && inf.engCPUs >= need && inf.visCPUs >= 1);
    if (!inf.active) inf.why = "掩码构造失败（引擎 " + std::to_string(inf.engCPUs) +
                               " 逻辑 / 识别 " + std::to_string(inf.visCPUs) + " 逻辑）";
    return inf;
  }();
  return cache;
}

static void LogCpuSplitOnce() {
  static std::atomic<bool> told{ false };
  bool e = false;
  if (!told.compare_exchange_strong(e, true)) return;
  const CpuSplitInfo& c = CpuSplit();
  if (!c.active) {
    LogMsg("[cpu] 核配额未启用（" + (c.why.empty() ? std::string("拓扑不支持") : c.why) +
           "）—— 引擎/识别共享全部 " + std::to_string(CpuCount()) + " 逻辑核");
    return;
  }
  char b[256];
  snprintf(b, sizeof(b),
           "[cpu] 核配额启用：物理核 %d → 引擎 %d 核/%d 逻辑(0x%llX) | 识别 %d 核/%d 逻辑(0x%llX)",
           c.physCores, c.engCores, c.engCPUs, (unsigned long long)c.engMask,
           c.visCores, c.visCPUs, (unsigned long long)c.visMask);
  LogMsg(b);
}

// When the engine is not pinned, budget by all logical cores (0 = unlimited); the thread cap is still managed by ThreadsMax().
static int EngThreadCPUs() { return 0; }

static std::string CpuSplitStatusJson() {
  const CpuSplitInfo& c = CpuSplit();
  return std::string(",\"cpuSplit\":") + (c.active ? "true" : "false") +
         ",\"engCores\":" + std::to_string(c.engCores) +
         ",\"visCores\":" + std::to_string(c.visCores) +
         ",\"engineCPUs\":" + std::to_string(EngThreadCPUs()) +
         ",\"visionCPUs\":" + std::to_string(c.visCPUs);
}

static bool ApplyEngineAffinity(HANDLE h) {
  if (!h) return false;
  // Final conclusion after two rounds of measurement (do not flip again; see the 23:15 on-machine record below):
  // an offline bench (affinity set via a PowerShell child process) once showed pinning engMask 15% faster, but that was measurement noise;
  // on-machine log: pinned engMask (14 LP) = 644K nps, all-core free scheduling = 3392K nps (5x).
  // drift between rounds); the on-machine log is the reliable convention.
  // the Windows scheduler spreads threads by itself; recognition stays pinned to visMask + HIGH, so neither drags the other.
  const CpuSplitInfo& c = CpuSplit();
  if (!c.active) return false;
  LogCpuSplitOnce();
  // Final conclusion after two rounds of measurement (do not flip again; see the 23:15 on-machine record below):
  // same position, same 2000 ms: pinned Speed 644K / Node 1272K, unpinned 3392K / Node 6690K (5x).
  // The offline bench's 'pinning faster' was measurement noise (affinity set from a PowerShell child and affected by power-wall
  // Conclusion (same as 2026-10-17, do not flip again): the engine is fastest freely scheduled on all logical cores.
  // Pinning only the recognition process is enough (it is the one that needs protection).
  // The Windows scheduler already spreads threads across physical cores; narrowing the mask manually removes SMT's throughput compensation.
  // the Windows scheduler spreads threads by itself; recognition stays pinned to visMask + HIGH, so neither drags the other.
  // dropping to NORMAL makes the WebView2 render process effectively unusable.
  SYSTEM_INFO si; GetNativeSystemInfo(&si);
  DWORD_PTR all = (DWORD_PTR)si.dwActiveProcessorMask;
  if (!SetProcessAffinityMask(h, all)) {
    LogMsg("[cpu] 引擎解钉失败 err=" + std::to_string(GetLastError()));
    return false;
  }
  LogMsg("[cpu] 引擎可调度 " + std::to_string(PopCountPtr(all)) +
         " 逻辑核（解回全核，识别独占 " + std::to_string(c.visCPUs) + " 核）");
  return true;
}

static bool ApplyVisionAffinity(HANDLE h) {
  if (!h) return false;
  const CpuSplitInfo& c = CpuSplit();
  if (!c.active) return false;
  LogCpuSplitOnce();
  if (!SetProcessAffinityMask(h, c.visMask)) {
    LogMsg("[cpu] 识别进程钉核失败 err=" + std::to_string(GetLastError()));
    return false;
  }
  return true;
}

static std::atomic<bool> g_hostPinned{ false };
static void CpuSplitPinHost() {
  // Reserve at least 1 logical core for recognition
  // Once pinned, GetNativeSystemInfo()/GetLogicalProcessorInformationEx() report only the 4 logical cores in the affinity mask
  // location + stone reading' entirely to the vision service process (same path as the link window's auto board find); the host no longer
  // 3) everything else goes to recognition
  // The correct way to yield to the search thread is to raise the engine (ABOVE_NORMAL_PRIORITY_CLASS after spawn),
  const CpuSplitInfo& c = CpuSplit();
  if (!c.active) return;
  LogCpuSplitOnce();
  LogMsg("[cpu] 宿主不钉核（保持系统探测准确），识别独占 " + std::to_string(c.visCPUs) + " 逻辑核");
  return;
  if (!SetProcessAffinityMask(GetCurrentProcess(), c.visMask)) {
    g_hostPinned.store(false);
    LogMsg("[cpu] 宿主钉核失败 err=" + std::to_string(GetLastError()) + "（引擎配额不受影响）");
    return;
  }
  LogMsg("[cpu] 宿主（截屏/识别驱动/消息泵）已归入识别核组 " + std::to_string(c.visCPUs) + " 逻辑核");
  LogCpuSplitOnce();
}
static void CpuSplitUnpinHost() {
  bool e = true;
  if (!g_hostPinned.compare_exchange_strong(e, false)) return;
  SYSTEM_INFO si; GetNativeSystemInfo(&si);
  if (SetProcessAffinityMask(GetCurrentProcess(), (DWORD_PTR)si.dwActiveProcessorMask))
    LogMsg("[cpu] 原生引擎不可用 → 宿主解钉，回到全核调度");
}

static LONG RegDword(HKEY root, const wchar_t* sub, const wchar_t* val, DWORD& out) {
  HKEY hk = nullptr;
  if (RegOpenKeyExW(root, sub, 0, KEY_READ, &hk) != ERROR_SUCCESS || !hk) return -1;
  DWORD v = 0, sz = sizeof(v), ty = 0;
  LONG r = RegQueryValueExW(hk, val, nullptr, &ty, (LPBYTE)&v, &sz);
  RegCloseKey(hk);
  if (r == ERROR_SUCCESS) out = v;
  return r;
}

// Performance: the render process **stays HIGH_PRIORITY_CLASS**.
// Lesson learned (do not change): lowering it to NORMAL made the page **completely silent** - the host could serve calc.html /
// calc.css / calc.js but the render process made no further requests and never received {type:'ready'}
// (log only 'main page still silent ... re-navigating'). The UI itself was fine (the same calc.js, decrypted, reached readySent=true
// with zero exceptions in headless Edge). The priority here is more than a 'preference':
// The correct way to yield to the search thread is to **raise the engine** (ABOVE_NORMAL_PRIORITY_CLASS after spawn),
// not to lower the render process.
// the 'Engine variant avx512vnni (native engine)' row refreshes in real time, no restart needed.
static void BoostWebViewPriority() {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE) return;
  DWORD me = GetCurrentProcessId();
  PROCESSENTRY32W pe; pe.dwSize = sizeof(pe);
  int boosted = 0;
  if (Process32FirstW(snap, &pe)) {
    do {
      if (pe.th32ParentProcessID == me && wcscmp(pe.szExeFile, L"msedgewebview2.exe") == 0) {
        HANDLE h = OpenProcess(PROCESS_SET_INFORMATION, FALSE, pe.th32ProcessID);
        if (h) {
          if (SetPriorityClass(h, HIGH_PRIORITY_CLASS)) boosted++;
          CloseHandle(h);
        }
      }
    } while (Process32NextW(snap, &pe));
  }
  CloseHandle(snap);
  if (boosted > 0) LogMsg("[ai] boosted " + std::to_string(boosted) + " webview child process(es) to High priority");
}

static std::string g_inboxSeen;

// Bookmarklet and browser drop-straight-into-history endpoint (kept: POST /history -> historyInbox).
// 2026-12-05 (vulnerability scan hardening):
// - only POST /history is accepted, every other path or method is 404;
// - Content-Length and the running body size are capped at 2 MB (there used to be no cap and any page could POST an enormous body to exhaust memory);
// - the client socket gets a 5 s receive timeout (so half-open connections cannot pin the receiving thread);
// - the review program does not start this endpoint (history import belongs to the trainer only).
static void HttpHistoryServer() {
  WSADATA wsd;
  if (WSAStartup(MAKEWORD(2, 2), &wsd) != 0) { LogMsg("[inbox] WSAStartup failed"); return; }
  SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (ls == INVALID_SOCKET) { WSACleanup(); return; }
  int one = 1;
  setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));
  sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  addr.sin_port = htons(8972);
  if (bind(ls, (sockaddr*)&addr, sizeof(addr)) != 0 || listen(ls, 8) != 0) {
    LogMsg("[inbox] :8972 bind/listen failed (port busy?)");
    closesocket(ls);
    WSACleanup();
    return;
  }
  LogMsg("[inbox] history endpoint listening on http://127.0.0.1:8972/history");
  const size_t kMaxBody = 2u * 1024u * 1024u;
  while (g_running.load()) {
    SOCKET cs = accept(ls, nullptr, nullptr);
    if (cs == INVALID_SOCKET) break;
    DWORD rcvTo = 5000;
    setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, (const char*)&rcvTo, sizeof(rcvTo));
    std::string req;
    char buf[4096];
    int n = recv(cs, buf, sizeof(buf) - 1, 0);
    if (n > 0) { buf[n] = 0; req = buf; }

    size_t he = req.find("\r\n\r\n");
    std::string body;
    if (he != std::string::npos) body = req.substr(he + 4);
    size_t cl = std::string::npos;
    {
      std::string low = req;
      for (auto& c : low) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
      size_t p = low.find("content-length:");
      if (p != std::string::npos) cl = (size_t)strtoull(low.c_str() + p + 15, nullptr, 10);
    }
    bool tooBig = (cl != std::string::npos && cl > kMaxBody);
    while (!tooBig && cl != std::string::npos && body.size() < cl) {
      int k = recv(cs, buf, sizeof(buf) - 1, 0);
      if (k <= 0) break;
      body.append(buf, (size_t)k);
      if (body.size() > kMaxBody) { tooBig = true; break; }
    }
    std::string resp;
    if (tooBig) {
      LogMsg("[inbox] HTTP /history rejected: body too large");
      resp = "HTTP/1.1 413 Payload Too Large\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    } else if (req.rfind("POST /history", 0) == 0 && !body.empty()) {
      std::string msg = "{\"type\":\"historyInbox\",\"text\":";
      msg += JsonQuote(body);
      msg += "}";
      PostToPage(msg);
      LogMsg("[inbox] HTTP /history " + std::to_string(body.size()) + " bytes");
      resp = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
             "Access-Control-Allow-Origin: *\r\nAccess-Control-Allow-Methods: POST,OPTIONS\r\n"
             "Access-Control-Allow-Headers: Content-Type\r\n"
             "Access-Control-Allow-Private-Network: true\r\n"
             "Content-Length: 15\r\nConnection: close\r\n\r\n{\"ok\":true}\n";
    } else if (req.rfind("OPTIONS", 0) == 0) {
      resp = "HTTP/1.1 204 No Content\r\nAccess-Control-Allow-Origin: *\r\n"
             "Access-Control-Allow-Methods: POST,OPTIONS\r\n"
             "Access-Control-Allow-Headers: Content-Type\r\n"
             "Access-Control-Allow-Private-Network: true\r\n"
             "Content-Length: 0\r\nConnection: close\r\n\r\n";
    } else {
      resp = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    }
    send(cs, resp.c_str(), (int)resp.size(), 0);
    closesocket(cs);
  }
  closesocket(ls);
  WSACleanup();
}


static void InboxFileWatcher() {
  wchar_t tmp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, tmp);
  std::wstring path = Join(std::wstring(tmp), L"gb-calc-inbox.json");
  while (g_running.load()) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
      LARGE_INTEGER sz;
      if (GetFileSizeEx(h, &sz) && sz.QuadPart > 0 && sz.QuadPart < (1 << 20)) {
        std::string data((size_t)sz.QuadPart, '\0');
        DWORD rd = 0;
        ReadFile(h, &data[0], (DWORD)sz.QuadPart, &rd, nullptr);
        data.resize(rd);
        if (!data.empty() && data != g_inboxSeen) {
          g_inboxSeen = data;
          std::string msg = "{\"type\":\"historyInbox\",\"text\":";
          msg += JsonQuote(data);
          msg += "}";
          PostToPage(msg);
          LogMsg("[inbox] file inbox picked up " + std::to_string(data.size()) + " bytes");
        }
      }
      CloseHandle(h);
    }
    Sleep(1200);
  }
}

// ---- Job object (KILL_ON_JOB_CLOSE) ----
// Engine child processes are assigned to this Job via AssignProcessToJobObject: when the host exits (even if hard-killed) the kernel
// reclaims them, leaving no orphan RapfiEngine processes.
static void EnsureJob() {
  if (g_job) return;
  g_job = CreateJobObjectW(nullptr, nullptr);
  if (!g_job) return;
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli = {};
  jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (!SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli))) {
    CloseHandle(g_job);
    g_job = nullptr;
  }
}
static void CloseJobHandle() { if (g_job) { CloseHandle(g_job); g_job = nullptr; } }

template <class T> class Cb : public T {
 public:
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** pp) override {
    if (pp) *pp = nullptr;
    return E_NOINTERFACE;
  }
};

static std::wstring UiDir() { return Join(ExeDir(), L"calc"); }

static std::wstring UiPathFromUri(const std::wstring& uri) {
  const std::wstring prefix = L"https://gbcalc.test/";
  size_t p = uri.find(prefix);
  std::wstring rest = (p == std::wstring::npos) ? uri : uri.substr(p + prefix.size());
  size_t q = rest.find_first_of(L"?#");
  if (q != std::wstring::npos) rest = rest.substr(0, q);
  while (!rest.empty() && rest[0] == L'/') rest.erase(0, 1);
  if (rest.empty()) rest = L"calc.html";
  if (rest.find(L"..") != std::wstring::npos) rest = L"__deny__";   
  return rest;
}
static const wchar_t* UiMimeFor(const std::wstring& p) {
  if (p.size() >= 5 && p.compare(p.size() - 5, 5, L".html") == 0) return L"text/html; charset=utf-8";
  if (p.size() >= 3 && p.compare(p.size() - 3, 3, L".js") == 0) return L"text/javascript; charset=utf-8";
  if (p.size() >= 4 && p.compare(p.size() - 4, 4, L".css") == 0) return L"text/css; charset=utf-8";
  if (p.size() >= 4 && p.compare(p.size() - 4, 4, L".png") == 0) return L"image/png";
  if (p.size() >= 4 && p.compare(p.size() - 4, 4, L".ico") == 0) return L"image/x-icon";
  return L"application/octet-stream";
}

static void RespondMem(ICoreWebView2WebResourceRequestedEventArgs* args, int status,
                       const wchar_t* reason, const std::wstring& mime,
                       const wchar_t* extraName, const wchar_t* extraValue,
                       const std::vector<uint8_t>& body) {
  if (!g_env || !args) return;
  IStream* st = body.empty() ? SHCreateMemStream((const BYTE*)"", 0)
                             : SHCreateMemStream(body.data(), (UINT)body.size());
  if (!st) { LogMsg("[res] SHCreateMemStream failed"); return; }
  ICoreWebView2WebResourceResponse* resp = nullptr;
  HRESULT hr = g_env->CreateWebResourceResponse(st, status, reason, mime.c_str(), &resp);
  if (SUCCEEDED(hr) && resp) {
    ICoreWebView2HttpResponseHeaders* hs = nullptr;
    if (SUCCEEDED(resp->get_Headers(&hs)) && hs) {
      hs->AppendHeader(L"Cross-Origin-Opener-Policy", L"same-origin");
      hs->AppendHeader(L"Cross-Origin-Embedder-Policy", L"require-corp");
      if (extraName && *extraName) hs->AppendHeader(extraName, extraValue);
      if (!mime.empty()) hs->AppendHeader(L"Content-Type", mime.c_str());
      hs->AppendHeader(L"Cache-Control", L"no-store");
      hs->Release();
    }
    HRESULT pr = args->put_Response(resp);
    if (FAILED(pr)) { char rb[128]; snprintf(rb, sizeof(rb), "[res] put_Response hr=0x%08lX", (unsigned long)pr); LogMsg(rb); }
    resp->Release();
  } else {
    char rb[128]; snprintf(rb, sizeof(rb), "[res] CreateWebResourceResponse hr=0x%08lX", (unsigned long)hr); LogMsg(rb);
  }
  st->Release();
}
static std::wstring AiMimeFor(const std::wstring& p) {
  if (p.size() >= 5 && p.compare(p.size() - 5, 5, L".wasm") == 0) return L"application/wasm";
  if (p.size() >= 3 && p.compare(p.size() - 3, 3, L".js") == 0) return L"text/javascript; charset=utf-8";
  return L"application/octet-stream";
}

// UI package (calc/ui.pak) quarantined by antivirus (user: 'some PCs get a 360 false positive and the app will not open'):
// the host used to just 404 -> the user stared at a blank screen with no idea what happened.
// A minimal built-in diagnostic page now writes 'file missing / quarantined / what to do' directly into the window.
static const char* kUiMissingHtml =
  "<!doctype html><meta charset=\"utf-8\"><title>\xE7\x95\x8C\xE9\x9D\xA2\xE7\xBC\xBA\xE5\xA4\xB1</title>"
  "<style>html,body{height:100%;margin:0;background:#1b1f24;color:#e6edf3;"
  "font:15px/1.7 'Segoe UI','Microsoft YaHei',sans-serif;display:flex;align-items:center;"
  "justify-content:center}main{max-width:34rem;padding:2rem;border:1px dashed #3d444d;"
  "border-radius:12px}h1{font-size:1.15rem;margin:0 0 .6rem;color:#e5534b}p{margin:.4rem 0;color:#c9d1d9}"
  "code{background:#262c34;padding:.1rem .35rem;border-radius:5px}</style>"
  "<main><h1>\xE7\x95\x8C\xE9\x9D\xA2\xE8\xB5\x84\xE6\xBA\x90\xE7\xBC\xBA\xE5\xA4\xB1</h1>"
  "<p>\xE7\xA8\x8B\xE5\xBA\x8F\xE6\x89\xBE\xE4\xB8\x8D\xE5\x88\xB0 <code>calc\\ui.pak</code>"
  "\xEF\xBC\x88\xE7\x95\x8C\xE9\x9D\xA2\xE8\xB5\x84\xE6\xBA\x90\xE5\x8C\x85\xEF\xBC\x89\xE3\x80\x82</p>"
  "<p>\xE5\xB8\xB8\xE8\xA7\x81\xE5\x8E\x9F\xE5\x9B\xA0\xEF\xBC\x9A\xE5\xAE\x89\xE5\x85\xA8\xE8\xBD\xAF\xE4\xBB\xB6"
  "\xEF\xBC\x88\xE5\xA6\x82 360\xE3\x80\x81\xE9\x82\x81\xE6\x8A\xA4\xEF\xBC\x89\xE5\xB0\x86\xE5\xAE\x83\xE9\x9A\x94"
  "\xE7\xA6\xBB\xE6\x88\x96\xE5\x88\xA0\xE9\x99\xA4\xEF\xBC\x8C\xE6\x88\x96\xE5\x8D\x87\xE7\xBA\xA7\xE5\xAE\x89"
  "\xE8\xA3\x85\xE6\x97\xB6\xE6\xAE\x8B\xE7\x95\x99\xE4\xBA\x86\xE6\x97\xA7\xE7\x9B\xAE\xE5\xBD\x95\xE3\x80\x82</p>"
  "<p>\xE5\xA4\x84\xE7\x90\x86\xEF\xBC\x9A\xE6\x8A\x8A\xE5\xAE\x89\xE8\xA3\x85\xE7\x9B\xAE\xE5\xBD\x95\xE5\x8A\xA0"
  "\xE5\x85\xA5\xE6\x9D\x80\xE8\xBD\xAF\xE7\x99\xBD\xE5\x90\x8D\xE5\x8D\x95\xEF\xBC\x8C\xE7\x84\xB6\xE5\x90\x8E"
  "\xE9\x87\x8D\xE8\xA3\x85\xE4\xB8\x80\xE6\xAC\xA1\xE5\x8D\xB3\xE5\x8F\xAF\xE3\x80\x82</p>"
  "<p style=\"opacity:.7\">UI package missing. Whitelist the install folder in your antivirus, "
  "then reinstall.</p></main>";

class ResHandler : public Cb<ICoreWebView2WebResourceRequestedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) override {
    if (!args) return S_OK;
    ICoreWebView2WebResourceRequest* req = nullptr;
    if (FAILED(args->get_Request(&req)) || !req) return S_OK;
    LPWSTR uriW = nullptr;
    req->get_Uri(&uriW);
    std::wstring uri = uriW ? uriW : L"";
    if (uriW) CoTaskMemFree(uriW);
    if (uri.find(L"gbcalc.test") == std::wstring::npos) { req->Release(); return S_OK; }  
    
    if (uri.find(L"/engine/out") == std::wstring::npos)
      LogMsg("[res] enter " + WideToUtf8(uri).substr(0, 100));

    std::string reqBody;
    {
      IStream* cs = nullptr;
      if (SUCCEEDED(req->get_Content(&cs)) && cs) {
        char cb[8192]; ULONG rd = 0;
        for (;;) {
          if (FAILED(cs->Read(cb, sizeof(cb), &rd)) || rd == 0) break;
          reqBody.append(cb, rd);
          if (reqBody.size() > ((size_t)4 << 20)) break;
        }
        cs->Release();
      }
    }
    req->Release();

    std::wstring path = UiPathFromUri(uri);
    std::string query;
    {
      size_t q = uri.find(L'?');
      if (q != std::wstring::npos) {
        std::wstring qw = uri.substr(q + 1);
        size_t h = qw.find(L'#');
        if (h != std::wstring::npos) qw = qw.substr(0, h);
        query = WideToUtf8(qw);
      }
    }

    if (path.rfind(L"ai/", 0) == 0) {
      std::wstring name = path.substr(3);
      bool nameOk = !name.empty() && name.find(L"..") == std::wstring::npos &&
                    name.find(L'/') == std::wstring::npos && name.find(L'\\') == std::wstring::npos;
      std::vector<uint8_t> ai;
      if (nameOk) {
        std::wstring f = Join(Join(ExeDir(), L"resources"), name);
        if (FileExists(f)) {
          std::ifstream ff(f, std::ios::binary);
          if (ff) ai.assign((std::istreambuf_iterator<char>(ff)), std::istreambuf_iterator<char>());
        }
      }
      if (!ai.empty()) RespondMem(args, 200, L"OK", AiMimeFor(name), L"Cache-Control", L"max-age=86400", ai);
      else             RespondMem(args, 404, L"Not Found", L"text/plain", L"Cache-Control", L"no-store", {});
      return S_OK;
    }
    
    std::vector<uint8_t> content;
    bool ok = false;
    const char* how = "none";
    // Prefer the single ui.pak (binary container, see the ui_crypto.h header); still fall back to .enc,
    // then to plain text (used when editing ui/ sources directly during development).
    std::wstring enc = Join(UiDir(), path + L".enc");
    if (gbCalcReadUiPak(Join(UiDir(), L"ui.pak"), WideToUtf8(path), content)) { ok = true; how = "pak"; }
    else if (FileExists(enc) && gbCalcReadEncFile(enc, content)) { ok = true; how = "enc"; }
    else if (FileExists(enc)) { how = "enc-decrypt-FAILED"; }
    if (!ok) {
      std::wstring plain = Join(UiDir(), path);
      if (FileExists(plain)) {
        std::ifstream f(plain, std::ios::binary);
        if (f) { content.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); ok = true; how = "plain"; }
      }
    }
    if (!ok || content.empty()) {
      
      // If calc.html cannot be served, show the built-in diagnostic page (a blank screen is the hardest to diagnose and looks like 'the app will not open').
      if (path == L"calc.html") {
        std::string page(kUiMissingHtml);
        LogMsg("[res] calc.html MISSING -> built-in notice page (ui.pak 被隔离/删除？)");
        RespondMem(args, 200, L"OK", L"text/html; charset=utf-8", L"Cache-Control", L"no-store",
                   std::vector<uint8_t>(page.begin(), page.end()));
        return S_OK;
      }
      LogMsg("[res] MISS " + WideToUtf8(path) + " (404)");
      RespondMem(args, 404, L"Not Found", L"text/plain", L"Cache-Control", L"no-store", {});
      return S_OK;
    }
    { char rb[512];
      snprintf(rb, sizeof(rb), "[res] serve %ls how=%s bytes=%zu", path.c_str(), how, content.size());
      LogMsg(rb); }
    
    RespondMem(args, 200, L"OK", UiMimeFor(path), L"Cache-Control", L"no-store", content);
    return S_OK;
  }
};

static ResHandler g_resHandler;   

static void LayoutWebView() {
  if (!g_controller || !g_hwnd) return;
  RECT r;
  GetClientRect(g_hwnd, &r);
  g_controller->put_Bounds(r);
}

// Forensics probe for a 'silent' main page: silence = the host served calc.html/css/js,
// then the page sent no messages and never received ready. Two very different causes must be distinguished:
// - replies exist => render process alive and JS running => stuck in boot() / chrome.webview missing;
// - no replies => render process never came up (browser / GPU process problem).
static const char* kSilentProbeJs =
    "(function(){try{return JSON.stringify({rs:document.readyState,"
    "cv:(window.chrome&&window.chrome.webview)?1:0,title:document.title,"
    "boot:!!window.GBUI,errs:(window.__gbErrs||[]).slice(0,3),"
    "htmlLen:document.documentElement?document.documentElement.innerHTML.length:-1});"
    "}catch(e){return 'EVALERR '+e.message}})()";

class MainProbeHandler : public Cb<ICoreWebView2ExecuteScriptCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT errorCode, LPCWSTR result) override {
    if (result && *result) LogMsg("[ui] silent-probe reply: " + WideToUtf8(result));
    else LogMsg("[ui] silent-probe: 渲染进程无回话（hr=0x" +
                std::to_string((unsigned)errorCode) + "）⇒ 渲染进程未起来");
    return S_OK;
  }
};

class EvalHandler : public Cb<ICoreWebView2ExecuteScriptCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT errorCode, LPCWSTR result) override {
    if (result && *result) LogMsg("[eval] " + WideToUtf8(result));
    else LogMsg("[eval] (empty result)");
    return S_OK;
  }
};

// The update link here is **no longer** tied to GB_SUITE_ENGINE.
// This fork (desktop-connect) is the standalone trainer / link build; its build script defines /DGB_SUITE_ENGINE to get
// the engine watchdog in host.cpp, so the old code also switched the update link to the three-piece bundle's
// b016l4d3id / 55555; clicking Check Update then navigated to the **wrong installer**.
// The link follows this fork's own identity only: link build = standalone trainer = b016l49aqj / 15
// (matching UPDATE_URL / UPDATE_PWD in desktop-connect/ui/calc.js
// and TRAINER_URL in tools/build-installer.js).
static const char* kUpdateShareUrl = "https://wwbbj.lanzout.com/b016l49aqj";
static const char* kUpdateSharePwd = "15";

static HWND g_updHwnd = nullptr;                 
static ICoreWebView2Controller* g_updController = nullptr;   
static ICoreWebView2* g_updWebview = nullptr;
static bool g_updCreating = false;

static ICoreWebView2Controller* g_updToolController = nullptr;   
static ICoreWebView2* g_updToolWebview = nullptr;

static ICoreWebView2Controller* g_updSuggestController = nullptr;
static ICoreWebView2* g_updSuggestWebview = nullptr;

static HWND g_updSuggestWnd = nullptr;
static int g_updSuggestH = 300;   
static double g_updZoom = 1.0;   
static void UpdShowSuggest(const std::wstring& json);   

static int UpdBarH(HWND h, int clientPxH) {
  int dpi = GbDpiFor(h);
  int cssH = MulDiv(clientPxH, 96, dpi);
  int css = (cssH < 560) ? 40 : (cssH > 900 ? 48 : 46);
  return MulDiv(css, dpi, 96);
}

static const int kUpdDefCssW = 1100, kUpdDefCssH = 780;
static const int kUpdMinCssW = 520,  kUpdMinCssH = 560;

static bool g_updSearchMode = false;             

static std::wstring UpdUrlEncode(const std::wstring& w) {
  std::string u8 = WideToUtf8(w);
  static const char* hex = "0123456789ABCDEF";
  std::string o;
  for (size_t i = 0; i < u8.size(); ++i) {
    unsigned char c = (unsigned char)u8[i];
    bool safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                c == '-' || c == '_' || c == '.' || c == '~';
    if (safe) o += (char)c; else { o += '%'; o += hex[c >> 4]; o += hex[c & 15]; }
  }
  return Utf8ToWide(o);
}

static void UpdNavigateTo(const std::wstring& raw) {
  if (!g_updWebview) return;
  std::wstring u = raw;
  while (!u.empty() && (u[0] == L' ' || u[0] == L'\t')) u.erase(0, 1);
  while (!u.empty() && (u[u.size()-1] == L' ' || u[u.size()-1] == L'\t')) u.erase(u.size()-1);
  if (u.empty()) { g_updWebview->Navigate(Utf8ToWide(std::string(kUpdateShareUrl)).c_str()); return; }
  
  bool hasScheme = u.find(L"://") != std::wstring::npos;
  bool hasHttp = _wcsnicmp(u.c_str(), L"http://", 7) == 0 || _wcsnicmp(u.c_str(), L"https://", 8) == 0;
  
  while (u.size() >= 8 && _wcsnicmp(u.c_str(), L"https://", 8) == 0 &&
         (_wcsnicmp(u.c_str() + 8, L"https://", 8) == 0 || _wcsnicmp(u.c_str() + 8, L"http://", 7) == 0))
    u.erase(0, 8);
  bool looksUrl = !hasScheme && !hasHttp && u.find(L'.') != std::wstring::npos &&
                  u.find(L' ') == std::wstring::npos && u.find(L'\t') == std::wstring::npos;
  if (hasScheme || hasHttp) {
    
  } else if (looksUrl) {
    u = L"https://" + u;
  } else {
    u = L"https://www.bing.com/search?q=" + UpdUrlEncode(u);
  }
  g_updWebview->Navigate(u.c_str());
}

static void UpdAutofillPwd() {
  if (!g_updWebview) return;
  
  LPWSTR cur = nullptr;
  if (FAILED(g_updWebview->get_Source(&cur)) || !cur) return;
  std::wstring url = cur;
  CoTaskMemFree(cur);
  std::wstring low = url;
  for (auto& c : low) c = towlower(c);
  if (low.find(L"lanzou") == std::wstring::npos && low.find(L"lanzo") == std::wstring::npos) return;
  
  static std::wstring lastUrl;
  if (lastUrl == url) return;
  lastUrl = url;
  
  std::wstring js =
    std::wstring(L"(function(){try{var P='") + Utf8ToWide(std::string(kUpdateSharePwd)) + L"';"
    L"var inp=document.querySelector('input[type=password],#pwd,#p,input[name=p],input[name=pwd]');"
    L"if(!inp)return;"
    L"inp.value=P;inp.dispatchEvent(new Event('input',{bubbles:true}));"
    L"var f=inp.closest('form');if(!f)return;"
    L"var b=f.querySelector('input[type=submit],button[type=submit],button');"
    L"if(b){b.click();}else{f.submit();}"
    L"}catch(e){}})();";
  g_updWebview->ExecuteScript(js.c_str(), nullptr);
}

static std::wstring WebView2UserDataDir();   

  static std::wstring UpdToolBarHtml(bool dark, bool langEn) {
    std::wstring bodyCls = dark ? L"" : L" class=\"light\"";   
    std::wstring h =
      L"<!doctype html><html><head><meta charset=\"utf-8\"><style>"
      L":root{--bg:#26272a;--fg:#e6e7ea;--sub:#9aa0a6;--field:#1c1e21;--hover:rgba(255,255,255,.07);--border:rgba(255,255,255,.09);--accent:#2fc1d8}"
      L"body.light{--bg:#f4f5f7;--fg:#2d2f32;--sub:#87888b;--field:#ffffff;--hover:rgba(0,0,0,.05);--border:rgba(0,0,0,.10);--accent:#137f98}"
      L"*{margin:0;padding:0;box-sizing:border-box}"
      L"html,body{height:100%}"
      L"body{background:var(--bg);color:var(--fg);display:flex;align-items:center;gap:6px;padding:0 10px;font:14px/1 'Segoe UI','Microsoft YaHei UI',system-ui,sans-serif;user-select:none}"
      L".nav{width:34px;height:34px;flex:none;border:0;border-radius:10px;background:transparent;color:var(--sub);font-size:15px;cursor:pointer;display:inline-flex;align-items:center;justify-content:center;transition:background .12s,color .12s}"
      L".nav:hover{background:var(--hover);color:var(--fg)}"
      L".nav:disabled{opacity:.25;cursor:default}"
      L"#box{flex:1;display:flex;align-items:center;gap:8px;height:34px;background:var(--field);border:1px solid var(--border);border-radius:16px;padding:0 14px}"
      L"#box:focus-within{border-color:var(--accent);box-shadow:0 0 0 3px color-mix(in srgb,var(--accent) 20%,transparent)}"
      L"#q{flex:1;border:0;outline:0;background:transparent;color:var(--fg);font-size:14px;min-width:0}"
      L"#q::placeholder{color:var(--sub)}"
      L".ico{color:var(--sub);font-size:13px;flex:none}"
      L"</style></head><body" + bodyCls + L">" +
      std::wstring(L"<button class=\"nav\" id=\"bBack\" title=\"") + (langEn ? L"Back" : L"后退") + L"\">&#9664;</button>" +
      std::wstring(L"<button class=\"nav\" id=\"bFwd\" title=\"") + (langEn ? L"Forward" : L"前进") + L"\">&#9654;</button>" +
      std::wstring(L"<button class=\"nav\" id=\"bRel\" title=\"") + (langEn ? L"Refresh" : L"刷新") + L"\">&#10227;</button>" +
      L"<div id=\"box\"><span class=\"ico\">&#128269;</span><input id=\"q\" spellcheck=\"false\" autocomplete=\"off\"></div>"
      L"<script>"
      L"(function(){"
      L"var wv=(window.chrome&&chrome.webview)?chrome.webview:null;"
      L"var Q=document.getElementById('q');"
      L"var hist=[];try{hist=JSON.parse(localStorage.getItem('gbUpdHist')||'[]');}catch(e){hist=[];}"
      L"if(!Array.isArray(hist))hist=[];"
      L"var EN=(navigator.language&&navigator.language.indexOf('en')===0);"
      L"function post(o){if(wv)wv.postMessage(o);}"
      L"function save(){try{localStorage.setItem('gbUpdHist',JSON.stringify(hist.slice(0,30)));}catch(e){}}"
      L"function send(){var v=Q.value.trim();var items=[];if(!v){items=hist.slice(0,30);}else{var lw=v.toLowerCase();for(var i=0;i<hist.length;i++){var t=String(hist[i]);if(t.toLowerCase().indexOf(lw)>=0)items.push(t);}}"
      L"post({tool:'suggest',items:items,act:v,lang:EN?1:0,dark:document.body.classList.contains('light')?0:1});}"
      L"function setLang(en){EN=!!en;Q.placeholder=en?'Search or enter a URL':'搜索或输入网址';}"
      L"Q.addEventListener('keydown',function(e){if(e.key==='Enter'){var q=Q.value.trim();if(q)post({tool:'go',q:q});post({tool:'suggestHide'});}});"
      L"Q.addEventListener('input',function(){send();});"
      L"Q.addEventListener('focus',function(){send();});"
      L"Q.addEventListener('blur',function(){setTimeout(function(){post({tool:'suggestHide'});},150);});"
      L"document.getElementById('bBack').addEventListener('click',function(){post({tool:'back'});});"
      L"document.getElementById('bFwd').addEventListener('click',function(){post({tool:'fwd'});});"
      L"document.getElementById('bRel').addEventListener('click',function(){post({tool:'reload'});});"
      L"if(wv)wv.addEventListener('message',function(e){"
      L"var d=e.data;if(typeof d==='string'){try{d=JSON.parse(d);}catch(x){return;}}"
      L"if(!d)return;"
      L"if(typeof d.url==='string'){Q.value=d.url;hist=[d.url].concat(hist.filter(function(x){return x!==d.url;}));hist=hist.slice(0,30);save();}"
      L"if(typeof d.canBack==='boolean')document.getElementById('bBack').disabled=!d.canBack;"
      L"if(typeof d.canFwd==='boolean')document.getElementById('bFwd').disabled=!d.canFwd;"
      L"if(typeof d.lang==='number')setLang(!!d.lang);"
      L"if(typeof d.dark==='number')document.body.classList.toggle('light',!d.dark);"
      L"});"
      L"if(navigator.language&&navigator.language.indexOf('en')===0)setLang(true);"
      L"})();"
      L"</script></body></html>";
    return h;
  }
  
  static std::wstring UpdSuggestHtml(bool dark, bool langEn) {
    std::wstring bodyCls = dark ? L"" : L" class=\"light\"";
    return
      L"<!doctype html><html><head><meta charset=\"utf-8\"><style>"
      L":root{--bg:#202124;--fg:#e6e7ea;--sub:#9aa0a6;--hover:rgba(255,255,255,.12);--accent:#8ab4f8;--border:rgba(255,255,255,.18);--shadow:rgba(0,0,0,.30)}"
      L"body.light{--bg:#ffffff;--fg:#2d2f32;--sub:#87888b;--hover:rgba(0,0,0,.08);--accent:#1a73e8;--border:rgba(0,0,0,.14);--shadow:rgba(0,0,0,.10)}"
      L"*{margin:0;padding:0;box-sizing:border-box}"
      L"html,body{height:100%}"
      L"body{background:var(--bg);font:14px/1 'Segoe UI','Microsoft YaHei UI',system-ui,sans-serif;user-select:none;padding:0}"
      L"#wrap{background:var(--bg);border:1px solid var(--border);border-radius:10px;height:100%;max-height:100%;overflow:hidden}"
      L"#list{overflow-y:auto;scrollbar-width:thin;scrollbar-color:rgba(128,128,128,.4) transparent;max-height:278px}"
      L"#list::-webkit-scrollbar{width:6px}"
      L"#list::-webkit-scrollbar-thumb{background:rgba(128,128,128,.4);border-radius:3px}"
      L".it{padding:10px 14px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;cursor:pointer;color:var(--fg);display:flex;align-items:center;gap:8px;border-radius:6px;font-size:14px;line-height:1.3}"
      L".it:hover{background:var(--hover)}"
      L".it .act{flex:none;font-size:11px;color:var(--accent);margin-left:auto;opacity:.85}"
      L".empty{padding:7px 14px;font-size:12px;color:var(--sub)}"
      L"</style></head><body" + bodyCls + L"><div id=\"wrap\"><div id=\"list\"></div></div><script>"
      L"(function(){"
      L"var L=document.getElementById('list');"
      L"window.__upd=function(d){"
      L"if(!d)return;"
      L"document.body.classList.toggle('light',!(d.dark===undefined||d.dark));"
      L"var EN=!!d.lang;"
      L"L.innerHTML='';"
      L"var items=(d.items||[]),act=String(d.act||'');"
      L"if(!items.length&&!act){var e=document.createElement('div');e.className='empty';e.textContent=EN?'No suggestions':'暂无建议';L.appendChild(e);return;}"
      L"if(act){var a=document.createElement('div');a.className='it';a.innerHTML='<span></span><span class=\"act\">'+(EN?'Search':'搜索')+'</span>';a.firstChild.textContent=act;a.setAttribute('data-q',act);L.appendChild(a);}"
      L"for(var i=0;i<items.length;i++){var d2=document.createElement('div');d2.className='it';d2.textContent=items[i];d2.setAttribute('data-q',items[i]);L.appendChild(d2);}"
      L"};"
      L"document.addEventListener('click',function(e){"
      L"var t=e.target&&e.target.closest?e.target.closest('.it'):null;if(!t)return;var wv=window.chrome&&chrome.webview?chrome.webview:null;if(wv)wv.postMessage({tool:'pick',q:t.getAttribute('data-q')});});"
      L"})();"
      L"</script></body></html>";
  }
  
  static std::wstring JsonQuoteW(const std::wstring& s) {
    std::wstring o = L"\"";
    for (wchar_t c : s) { if (c == L'"' || c == L'\\') o += L'\\'; o += c; }
    o += L"\"";
    return o;
  }
  
  static void UpdNavSync() {
    if (!g_updToolWebview || !g_updWebview) return;
    LPWSTR u = nullptr;
    std::wstring url;
    if (SUCCEEDED(g_updWebview->get_Source(&u)) && u) { url = u; CoTaskMemFree(u); }
    BOOL canBack = FALSE, canFwd = FALSE;
    g_updWebview->get_CanGoBack(&canBack);
    g_updWebview->get_CanGoForward(&canFwd);
    std::wstring j = L"{\"url\":" + JsonQuoteW(url) +
                     L",\"canBack\":" + (canBack ? L"true" : L"false") +
                     L",\"canFwd\":" + (canFwd ? L"true" : L"false") + L"}";
    g_updToolWebview->PostWebMessageAsJson(j.c_str());
  }
  
  class UpdToolMsgHandler : public Cb<ICoreWebView2WebMessageReceivedEventHandler> {
   public:
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* a) override {
      LPWSTR raw = nullptr;
      if (FAILED(a->get_WebMessageAsJson(&raw)) || !raw) return S_OK;
      std::wstring s = raw;
      CoTaskMemFree(raw);
      if (s.find(L"\"tool\":\"back\"") != std::wstring::npos && g_updWebview) g_updWebview->GoBack();
      else if (s.find(L"\"tool\":\"fwd\"") != std::wstring::npos && g_updWebview) g_updWebview->GoForward();
      else if (s.find(L"\"tool\":\"reload\"") != std::wstring::npos && g_updWebview) g_updWebview->Reload();
      else if (s.find(L"\"tool\":\"suggest\"") != std::wstring::npos) { UpdShowSuggest(s); }
      else if (s.find(L"\"tool\":\"panel\"") != std::wstring::npos) { UpdShowSuggest(s); }
      else if (s.find(L"\"tool\":\"unfav\"") != std::wstring::npos) {
        if (g_updToolWebview) {
          std::wstring js = L"try{window.__unfav&&window.__unfav(" + s + L");}catch(e){}";
          g_updToolWebview->ExecuteScript(js.c_str(), nullptr);
        }
      }
      else if (s.find(L"\"tool\":\"suggestHide\"") != std::wstring::npos) {
        if (g_updSuggestController) g_updSuggestController->put_IsVisible(FALSE);
        if (g_updSuggestWnd) ShowWindow(g_updSuggestWnd, SW_HIDE);
      }
      else if (s.find(L"\"tool\":\"go\"") != std::wstring::npos) {
        size_t p = s.find(L"\"q\":\"");
        if (p != std::wstring::npos) {
          std::wstring q = s.substr(p + 5);
          size_t e = q.find(L'"');
          if (e != std::wstring::npos) q = q.substr(0, e);
          std::wstring dq;
          for (size_t i = 0; i < q.size(); ++i) {
            if (q[i] == L'\\' && i + 1 < q.size()) { dq += q[i + 1]; ++i; } else dq += q[i];
          }
          UpdNavigateTo(dq);
        }
      }
      return S_OK;
    }
  };
  
  static void UpdLayoutSuggest(int h) {
    if (!g_updHwnd || !g_updSuggestWnd) return;
    RECT rc;
    GetClientRect(g_updHwnd, &rc);
    RECT rc0; GetClientRect(g_updHwnd, &rc0);
    int bar = UpdBarH(g_updHwnd, rc0.bottom);
    
    int x = GbPx(g_updHwnd, 130);
    int w = rc.right - GbPx(g_updHwnd, 140);
    POINT pt = {x, bar - GbPx(g_updHwnd, 6)};   
    ClientToScreen(g_updHwnd, &pt);
    SetWindowPos(g_updSuggestWnd, nullptr, pt.x, pt.y, w, h,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    
    if (g_updSuggestController) {
      RECT cr;
      GetClientRect(g_updSuggestWnd, &cr);
      g_updSuggestController->put_Bounds(RECT{0, 0, cr.right, cr.bottom});
    }
  }
  
  static void UpdShowSuggest(const std::wstring& json) {
    (void)json;   
    return;
    if (!g_updSuggestWebview) { LogMsg("[upd] SUGGEST skip: no suggest webview"); return; }
    
    int rows = 0;
    size_t ap = json.find(L"\"act\":\"");
    if (ap != std::wstring::npos) { size_t av = ap + 7; if (av < json.size() && json[av] != L'"') rows++; }
    size_t ip = json.find(L"\"items\":[");
    if (ip != std::wstring::npos) {
      size_t st = ip + 9, en = json.find(L']', st);
      if (en != std::wstring::npos && en > st) {
        std::wstring seg = json.substr(st, en - st);
        int n = 1;
        for (wchar_t c : seg) if (c == L',') n++;
        rows += n;
      }
    }
    int sh = rows > 0 ? (42 * (rows > 8 ? 8 : rows)) : 1;   
    g_updSuggestH = GbPx(g_updHwnd, sh);
    
    UpdLayoutSuggest(g_updSuggestH);
    if (g_updSuggestWnd) {
      SetWindowPos(g_updSuggestWnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
      ShowWindow(g_updSuggestWnd, SW_SHOW);
    }
    if (g_updSuggestController) g_updSuggestController->put_IsVisible(TRUE);
    std::wstring js = L"try{window.__upd&&window.__upd(" + json + L");}catch(e){}";
    g_updSuggestWebview->ExecuteScript(js.c_str(), nullptr);
  }
  
  class UpdSuggestMsgHandler : public Cb<ICoreWebView2WebMessageReceivedEventHandler> {
   public:
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* a) override {
      LPWSTR raw = nullptr;
      if (FAILED(a->get_WebMessageAsJson(&raw)) || !raw) return S_OK;
      std::wstring s = raw;
      CoTaskMemFree(raw);
      if (g_updSuggestController) g_updSuggestController->put_IsVisible(FALSE);
      if (g_updSuggestWnd) ShowWindow(g_updSuggestWnd, SW_HIDE);
      if (s.find(L"\"tool\":\"pick\"") != std::wstring::npos) {
        size_t p = s.find(L"\"q\":\"");
        if (p != std::wstring::npos) {
          std::wstring q = s.substr(p + 5);
          size_t e = q.find(L'"');
          if (e != std::wstring::npos) q = q.substr(0, e);
          std::wstring dq;
          for (size_t i = 0; i < q.size(); ++i) {
            if (q[i] == L'\\' && i + 1 < q.size()) { dq += q[i + 1]; ++i; } else dq += q[i];
          }
          UpdNavigateTo(dq);
        }
      }
      return S_OK;
    }
  };
  
  class UpdSuggestNavHandler : public Cb<ICoreWebView2NavigationCompletedEventHandler> {
   public:
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) override {
      
      if (g_updSuggestWnd) ShowWindow(g_updSuggestWnd, SW_HIDE);
      if (g_updSuggestController) g_updSuggestController->put_IsVisible(FALSE);
      return S_OK;
    }
  };
  
  class UpdSuggestCtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
   public:
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
      if (FAILED(hr) || !ctl || !g_updSuggestWnd) return S_OK;
      g_updSuggestController = ctl;
      ctl->AddRef();
      ctl->get_CoreWebView2(&g_updSuggestWebview);
      if (!g_updSuggestWebview) return S_OK;
      g_updSuggestWebview->AddRef();
      g_updSuggestWebview->add_WebMessageReceived(new UpdSuggestMsgHandler(), nullptr);
      SetWebviewBg(ctl, g_uiDark ? RGB(32, 33, 36) : RGB(255, 255, 255));   
      RECT rc;
      GetClientRect(g_updSuggestWnd, &rc);
      ctl->put_Bounds(RECT{0, 0, rc.right, rc.bottom});   
      
      g_updSuggestWebview->add_NavigationCompleted(new UpdSuggestNavHandler(), nullptr);
      ctl->put_IsVisible(TRUE);
      g_updSuggestWebview->NavigateToString(UpdSuggestHtml(g_uiDark, g_uiLangEn).c_str());
      return S_OK;
    }
  };
  
  class UpdToolCtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
   public:
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
      if (FAILED(hr) || !ctl || !g_updHwnd) return S_OK;
      g_updToolController = ctl;
      ctl->AddRef();
      ctl->get_CoreWebView2(&g_updToolWebview);
      if (!g_updToolWebview) return S_OK;
      g_updToolWebview->AddRef();
      g_updToolWebview->add_WebMessageReceived(new UpdToolMsgHandler(), nullptr);
      RECT rc;
      GetClientRect(g_updHwnd, &rc);
      RECT rcT; GetClientRect(g_updHwnd, &rcT);
      int bar = UpdBarH(g_updHwnd, rcT.bottom);
      ctl->put_Bounds(RECT{0, 0, rc.right, bar});
      ctl->put_IsVisible(TRUE);
      g_updToolWebview->NavigateToString(UpdToolBarHtml(g_uiDark, g_uiLangEn).c_str());
      
      if (!g_updSuggestWnd) {
        WNDCLASSEXW sw = {};
        sw.cbSize = sizeof(sw);
        sw.lpfnWndProc = DefWindowProcW;
        sw.hInstance = g_hInst;
        sw.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        sw.lpszClassName = L"GbUpdSuggestWnd";
        RegisterClassExW(&sw);
        
        g_updSuggestWnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST, L"GbUpdSuggestWnd", L"",
                                          WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, g_hInst, nullptr);   
      }
      if (g_env && g_updSuggestWnd) g_env->CreateCoreWebView2Controller(g_updSuggestWnd, new UpdSuggestCtlHandler());
      return S_OK;
    }
  };

class UpdNavDoneHandler : public Cb<ICoreWebView2NavigationCompletedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) override {
    if (!g_updWebview) return S_OK;
    UpdAutofillPwd();
    UpdNavSync();
    return S_OK;
  }
};

class UpdHistHandler : public Cb<ICoreWebView2HistoryChangedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, IUnknown*) override {  
    UpdNavSync();
    return S_OK;
  }
};

class UpdDownloadHandler : public Cb<ICoreWebView2DownloadStartingEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* a) override {
    if (!a || !g_updHwnd) return S_OK;
    ICoreWebView2DownloadOperation* op = nullptr;
    if (FAILED(a->get_DownloadOperation(&op)) || !op) return S_OK;
    std::wstring defName = L"download";
    LPWSTR rfp = nullptr;
    if (SUCCEEDED(op->get_ResultFilePath(&rfp)) && rfp) {
      std::wstring p = rfp;
      CoTaskMemFree(rfp);
      size_t bs = p.find_last_of(L'\\'), sl = p.find_last_of(L'/');
      size_t at = (bs == std::wstring::npos) ? sl : ((sl == std::wstring::npos) ? bs : (bs > sl ? bs : sl));
      if (at != std::wstring::npos && at + 1 < p.size()) defName = p.substr(at + 1);
    }
    op->Release();
    std::wstring path = PickSavePathAs(defName, g_updHwnd,
                                       L"所有文件 (*.*)\0*.*\0", L"",
                                       g_uiLangEn ? L"Save Download As" : L"保存下载文件");
    if (path.empty()) { a->put_Cancel(TRUE); return S_OK; }
    a->put_ResultFilePath(path.c_str());
    return S_OK;
  }
};

class UpdCtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
    g_updCreating = false;
    if (FAILED(hr) || !ctl || !g_updHwnd) { LogMsg("[upd] popup controller failed"); return S_OK; }
    g_updController = ctl;
    ctl->AddRef();
    ctl->get_CoreWebView2(&g_updWebview);
    if (!g_updWebview) return S_OK;
    g_updWebview->AddRef();
    EventRegistrationToken tok = {};
    g_updWebview->add_NavigationCompleted(new UpdNavDoneHandler(), &tok);
    g_updWebview->add_HistoryChanged(new UpdHistHandler(), &tok);       
    
    ICoreWebView2_4* wv2 = nullptr;
    if (SUCCEEDED(g_updWebview->QueryInterface(IID_PPV_ARGS(&wv2)))) {
      wv2->add_DownloadStarting(new UpdDownloadHandler(), &tok);
      wv2->Release();
    }
    SetWebviewBg(ctl, g_uiBg);
    RECT rc;
    GetClientRect(g_updHwnd, &rc);
    int bar = UpdBarH(g_updHwnd, rc.bottom);
    ctl->put_Bounds(RECT{0, bar, rc.right, rc.bottom});   
    ctl->put_IsVisible(TRUE);
    
    if (g_updSearchMode) g_updWebview->Navigate(L"https://www.bing.com/");
    else g_updWebview->Navigate(Utf8ToWide(std::string(kUpdateShareUrl)).c_str());
    
    if (g_env) g_env->CreateCoreWebView2Controller(g_updHwnd, new UpdToolCtlHandler());
    return S_OK;
  }
};

static LRESULT CALLBACK UpdWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_CREATE:
      SetTimer(h, 2, 400, NULL);   
      return 0;
    case WM_TIMER:
      if (w == 2) {
        double z = 1.0;
        if (g_updController && SUCCEEDED(g_updController->get_ZoomFactor(&z)) && z != g_updZoom) {
          g_updZoom = z;
          if (g_updSuggestController) g_updSuggestController->put_IsVisible(FALSE);
          if (g_updSuggestWnd) ShowWindow(g_updSuggestWnd, SW_HIDE);
          g_updSuggestH = 0;
        }
      }
      return 0;
    case WM_SIZE: {
      RECT rc;
      GetClientRect(h, &rc);
      int bar = UpdBarH(h, rc.bottom);            
      
      if (g_updController) g_updController->put_Bounds(RECT{0, bar, rc.right, rc.bottom});
      if (g_updToolController) g_updToolController->put_Bounds(RECT{0, 0, rc.right, bar});
      
      if (g_updSuggestController) g_updSuggestController->put_IsVisible(FALSE);
      if (g_updSuggestWnd) ShowWindow(g_updSuggestWnd, SW_HIDE);
      g_updSuggestH = 0;
      UpdLayoutSuggest(0);
      return 0;
    }
    case WM_MOVE:
      UpdLayoutSuggest(g_updSuggestH);
      return 0;
    case WM_GETMINMAXINFO: {   
      MINMAXINFO* mm = (MINMAXINFO*)l;
      if (mm) { mm->ptMinTrackSize.x = GbPx(h, kUpdMinCssW); mm->ptMinTrackSize.y = GbPx(h, kUpdMinCssH); }
      return 0;
    }
    case WM_CLOSE:
      if (g_updSuggestController) g_updSuggestController->put_IsVisible(FALSE);
      if (g_updSuggestWnd) ShowWindow(g_updSuggestWnd, SW_HIDE);
      ShowWindow(h, SW_HIDE);
      return 0;
    case WM_ERASEBKGND:
      return 1;
    default:
      return DefWindowProcW(h, m, w, l);
  }
  return DefWindowProcW(h, m, w, l);
}

static void OpenUpdateWindow(bool asSearch) {
  if (!g_env) { LogMsg("[upd] webview env not ready"); return; }
  g_updSearchMode = asSearch;
  
  if (!asSearch) WriteClipboardText(Utf8ToWide(std::string(kUpdateSharePwd)));
  if (!g_updHwnd) {
    if (g_updCreating) return;
    static const wchar_t* kUpdCls = L"GbUpdWnd";
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = UpdWndProc;
    wc.hInstance = g_hInst;
    wc.lpszClassName = kUpdCls;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
    wc.hIconSm = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);
    int w = GbPx(nullptr, kUpdDefCssW), hgt = GbPx(nullptr, kUpdDefCssH);
    GbClampToWorkArea(nullptr, w, hgt);   
    RECT mw = {0, 0, 0, 0};
    int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
    if (g_hwnd && GetWindowRect(g_hwnd, &mw)) {
      x = mw.left + ((mw.right - mw.left) - w) / 2;
      y = mw.top + ((mw.bottom - mw.top) - hgt) / 3;
    }
    g_updHwnd = CreateWindowExW(0, kUpdCls,
                                asSearch ? L"全网搜索 · Web Search"
                                         : (g_uiLangEn ? L"Get Latest Version" : L"获取最新版本"),
                                WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                x, y, w, hgt, nullptr, nullptr, g_hInst, nullptr);
    if (!g_updHwnd) { LogMsg("[upd] CreateWindowEx failed"); return; }
    
    g_updCreating = true;
    g_env->CreateCoreWebView2Controller(g_updHwnd, new UpdCtlHandler());
    LogMsg("[upd] embedded-browser window created (toolbar via 2nd WebView2)");
  } else {
    
    SetWindowTextW(g_updHwnd, asSearch ? L"全网搜索 · Web Search"
                                      : (g_uiLangEn ? L"Get Latest Version" : L"获取最新版本"));
    if (g_updWebview) {
      if (asSearch) g_updWebview->Navigate(L"https://www.bing.com/");
      else g_updWebview->Navigate(Utf8ToWide(std::string(kUpdateShareUrl)).c_str());
    }
  }
  ShowWindow(g_updHwnd, SW_SHOWNORMAL);
  SetForegroundWindow(g_updHwnd);
}

// ================================================================ Engine-layer host callbacks
// The **only** reverse dependency between engine_host.cpp and the host (small surface, easy to audit).
static std::string SysInfoJson();   // Forward declaration: OnVariantChanged uses it before its definition (defined near line 4200).
namespace eng {
namespace host {

HANDLE Job() { return g_job; }
void PostPage(const std::string& json) { PostToPageSoon(json); }
void PostLink(const std::string& json) { PostToLinkPageSoon(json); }
void Log(const std::string& s) { LogMsg(s); }
std::wstring EngineDir() { return ExeDir(); }
void ChildTracked(HANDLE h) { ChildTrack(h); }
bool ApplyAffinity(HANDLE h) { return ApplyEngineAffinity(h); }
void PinHostAway() { CpuSplitPinHost(); }
void UnpinHost() { CpuSplitUnpinHost(); }
// User preferences enter the host engine layer (THREAD_NUM / HASH_SIZE and clamping are there).
// 'Engine variant avx512vnni (native engine)' row refreshes in real time, no restart needed.
// The overlay (top-level popup) sits above the WebView and cannot simply be removed - wait 300 ms for the page to finish
void OnVariantChanged() { PostToPage(SysInfoJson()); }

int PhysCores() { return PhysCoreCount(); }
int LogicCores() { return CpuCount(); }
int ThreadsMaxHost() { return ThreadsMax(); }
long long TotalPhysKB() { return (long long)MemTotalMB() * 1024; }

}  // namespace host
}  // namespace eng

// Remember micro-operations too (user request): closing the app after placing only a few stones, or a hard kill, must restore state.
// localStorage flush timing is up to Chromium (a killed process may not flush) and cannot be atomic.
// The host provides stateSave/stateLoad: temp file + FlushFileBuffers +
// MoveFileExW(REPLACE_EXISTING|WRITE_THROUGH), so any interruption leaves only a 'complete old file' or
// a 'complete new file', never half a JSON; a bad file is validated and safely discarded by the page.
// Extract the **raw object substring** of "data":{...} from the whole message (with brace matching and string escapes handled),
static std::wstring StateDir() {
  std::wstring d;
  wchar_t b[MAX_PATH] = {0};
  if (GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH) && b[0])
    d = std::wstring(b) + L"\\MeterGomoku";
  else
    d = ExeDir();
  CreateDirectoryW(d.c_str(), nullptr);
  return d;
}
static std::wstring StateFile() { return Join(StateDir(), L"state.json"); }

// without deserialize+reserialize, so no field can be lost.
// Micro-state persistence / read-back at startup (user: 'remember micro-operations too').
static std::string JsonObjAfter(const std::string& s, const char* key) {
  size_t p = s.find(key);
  if (p == std::string::npos) return "";
  p = s.find('{', p);
  if (p == std::string::npos) return "";
  int depth = 0; bool inStr = false, esc = false;
  for (size_t i = p; i < s.size(); ++i) {
    char c = s[i];
    if (inStr) {
      if (esc) esc = false;
      else if (c == '\\') esc = true;
      else if (c == '"') inStr = false;
      continue;
    }
    if (c == '"') { inStr = true; continue; }
    if (c == '{') depth++;
    else if (c == '}') { if (--depth == 0) return s.substr(p, i - p + 1); }
  }
  return "";
}

static bool WriteStateAtomic(const std::string& json) {
  if (json.empty() || json.size() > (256u << 10)) return false;
  std::wstring f = StateFile(), tmp = f + L".tmp";
  HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL, nullptr);
  if (!h) return false;
  bool ok = true;
  const char* p = json.data();
  size_t left = json.size();
  while (left) {
    DWORD n = 0;
    if (!WriteFile(h, p, (DWORD)left, &n, nullptr) || n == 0) { ok = false; break; }
    p += n; left -= n;
  }
  FlushFileBuffers(h);
  CloseHandle(h);
  if (!ok) { DeleteFileW(tmp.c_str()); return false; }
  if (!MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(tmp.c_str());
    return false;
  }
  return true;
}

static std::string ReadStateFile() {
  HANDLE h = CreateFileW(StateFile().c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                         OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (!h) return "";
  std::string o;
  char buf[4096];
  DWORD n = 0;
  while (ReadFile(h, buf, sizeof(buf), &n, nullptr) && n) {
    if (o.size() + n > (256u << 10)) { o.clear(); break; }
    o.append(buf, n);
  }
  CloseHandle(h);
  return o;
}

class MsgHandler : public Cb<ICoreWebView2WebMessageReceivedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* e) override {
    LPWSTR raw = nullptr;
    if (FAILED(e->get_WebMessageAsJson(&raw)) || !raw) return S_OK;
     std::string s = WideToUtf8(raw);
     CoTaskMemFree(raw);
     // 2026-12-05 (vulnerability scan): accept messages only from the built-in UI origin. The message bridge can trigger
     // file writes, program launches and other host capabilities, so it must never be reachable from a remote page that was navigated to by accident.
     LPWSTR src = nullptr;
     if (SUCCEEDED(e->get_Source(&src)) && src) {
       std::wstring su(src);
       CoTaskMemFree(src);
       if (su.rfind(L"https://gbcalc.test/", 0) != 0 && su != L"https://gbcalc.test") {
         LogMsg("[msg] dropped untrusted source: " + WideToUtf8(su).substr(0, 120));
         return S_OK;
       }
     }
     LogMsg("[msg] " + s.substr(0, 200));

    // The page sends the whole data object; the host writes it as-is (atomic replace) and returns it as-is on read;
    // version and validity are checked by the page, and a bad file is safely discarded with an empty board fallback.
    // Engine call-layer rebuild: the page sends one op (ask/stop/caps/config);
    if (s.find("\"stateSave\"") != std::string::npos) {
      std::string obj = JsonObjAfter(s, "\"data\":");
      bool ok = WriteStateAtomic(obj);
      if (!ok) LogMsg("[state] 写入失败（保留上一份完整文件）");
      return S_OK;
    }
    if (s.find("\"stateLoad\"") != std::string::npos) {
      std::string st = ReadStateFile();
      PostToPageSoon(std::string("{\"type\":\"stateLoaded\",\"data\":") +
                     (st.empty() ? "null" : st) + "}");
      return S_OK;
    }

    // all protocol orchestration and parsing lives in the host (engine_host.cpp), the only parser.
    // After config (including an engine variant switch), immediately re-push sysInfo so the ISA card's variant row refreshes live.
    if (s.find("\"engine\"") != std::string::npos && s.find("\"op\":") != std::string::npos) {
      std::string op = JsonStrAfter(s, "\"op\":");
      int id = JsonIntAfter(s, "\"id\":");
      eng::HandleOp(op, id, s, false);
      // User preferences enter the host engine layer (THREAD_NUM / HASH_SIZE and clamping are there).
      // Signal from the page that 'the first frame has rendered' (user: no blank fill on startup).
      if (op == "config") PostToPage(SysInfoJson());
      return S_OK;
    }
    if (s.find("\"engineConfig\"") != std::string::npos) {
      int t = JsonIntAfter(s, "\"threads\":");
      int h = JsonIntAfter(s, "\"hashMB\":");
      bool cfgChanged = (t != g_threads || h != g_hashMB);
      g_threads = t; g_hashMB = h;
      LogMsg("[ai] engineConfig threads=" + std::to_string(t) + " hashMB=" + std::to_string(h) + " (in-page)");
      // The overlay (top-level popup) sits above the WebView and cannot simply be removed - wait 300 ms for the page to finish
      eng::SetUserPrefs(t, h);
      if (cfgChanged || g_linkCfgSeen == 0) {
        g_linkCfgSeen = 1;
        PostToLinkPageSoon(std::string("{\"type\":\"engineCfg\",\"threads\":") +
                           std::to_string(t) + ",\"hashMB\":" + std::to_string(h) + "}");
      }
      return S_OK;
    }

    // the last bits of boot work (drawer / fonts / dashboard first frame), then remove it to reveal the complete UI.
    // Keep the overlay in place; the page sends painted when the first frame is drawn, then remove it (600 ms fallback for a lost message).
    // Keep the overlay in place; the page sends painted when the first frame is drawn, then remove it (600 ms fallback for a lost message).
    if (s.find("\"painted\"") != std::string::npos) {
      if (!g_mainPageShown) {
        // Settings / review windows are not prewarmed here: that happens after the main UI is visible, and the review window is queued
        if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kMainTimerRevealFallback, 1200, nullptr);
        LogBoot("UI FIRST FRAME");
        if (g_hwnd && IsWindow(g_hwnd))
          SetTimer(g_hwnd, kMainTimerRevealSettle, kMainRevealSettleMs, nullptr);
        else
          RevealMainPage();
      }
      return S_OK;
    }

    if (s.find("\"ready\"") != std::string::npos) {
      if (!g_pending.empty()) {
        std::string p = g_pending; g_pending.clear();
        PostToPage(p);
      }
      
      SaveUiPrefs(s);
      g_uiDark = (JsonStrAfterDecoded(s, JKey("theme").c_str()) != "light");
      ApplyDarkTitleBar(g_hwnd, g_uiDark);
      KillTimer(g_hwnd, kMainTimerReload);
      LogBoot("PAGE READY");
      LogMsg("[ui] main page ready - splash stays until the first UI frame is painted");
      // [{"name":"...","recog":{"interval":..,...},"ts":1690000000000}, ...].
      SetTimer(g_hwnd, kMainTimerRevealFallback, 600, nullptr);
      
      SetTimer(g_hwnd, kMainTimerHook, 50, nullptr);
      // Rule changes did not switch rules and evaluate correctly (user report):
      // the main window sends {type:'linkCfgSync', rule:N} on a rule change (see sel_rule.onchange /
      return S_OK;
    }
    
    if (s.find("uiTheme") != std::string::npos) {
      std::string th = JsonStrAfterDecoded(s, JKey("theme").c_str());
      if (th != "light" && th != "dark") th = "dark";
      
      std::string lg = JsonStrAfterDecoded(s, JKey("lang").c_str());
      if (lg == "en" || lg == "zh") g_uiLangEn = (lg == "en");
      SaveUiPrefs(s);
      g_uiDark = (th != "light");
      ApplyDarkTitleBar(g_hwnd, g_uiDark);
      ApplyDarkTitleBar(g_rvHwnd, g_uiDark);
      ApplyDarkTitleBar(g_visHwnd, g_uiDark);
      PostToRvPageSoon(std::string("{") + JKey("type") + JsonQuote(std::string("uiTheme")) + "," +
                       JKey("theme") + JsonQuote(th) + "," +
                       JKey("lang") + JsonQuote(g_uiLangEn ? "en" : "zh") + "}");
      PostToVisPageSoon(std::string("{") + JKey("type") + JsonQuote(std::string("uiTheme")) + "," +
                        JKey("theme") + JsonQuote(th) + "," +
                        JKey("lang") + JsonQuote(g_uiLangEn ? "en" : "zh") + "}");
      
      if (g_updToolWebview) {
        std::wstring tj = g_uiLangEn ? L"{\"lang\":1,\"dark\":" : L"{\"lang\":0,\"dark\":";
        tj += g_uiDark ? L"1}" : L"0}";
        g_updToolWebview->PostWebMessageAsJson(tj.c_str());
      }
      LogMsg("[ui] theme switched to " + th + " (all windows)");
      return S_OK;
    }
    
    if (s.find("\"ensureEngine\"") != std::string::npos) {
      
      LogMsg("[ai] ensureEngine requested (no host engine anymore, ignored)");
      return S_OK;
    }
    
    if (s.find("\"paste\"") != std::string::npos) {
      std::wstring txt = ReadClipboardText();
      LogMsg("[clip] paste -> " + std::to_string(txt.size()) + " chars");
      PostToPageSoon("{\"type\":\"clip\",\"text\":" + JsonQuote(WideToUtf8(txt)) + "}");
      return S_OK;
    }
    
    if (s.find("\"copy\"") != std::string::npos) {
      std::string t = JsonStrAfter(s, "\"text\":");
      if (!t.empty()) WriteClipboardText(Utf8ToWide(t));
      LogMsg("[clip] copy -> " + std::to_string(t.size()) + " chars");
      return S_OK;
    }
    
    if (s.find("\"checkUpdate\"") != std::string::npos) {
      OpenUpdateWindow(false);
      LogMsg("[update] share page window requested");
      return S_OK;
    }
    
    if (s.find("\"openShell\"") != std::string::npos) {
      OpenUpdateWindow(true);
      LogMsg("[shell] web search window requested");
      return S_OK;
    }
    
    if (s.find("\"openUrl\"") != std::string::npos) {
      std::string u = JsonStrAfter(s, "\"url\":");
      if (!u.empty() && (u.rfind("https://", 0) == 0 || u.rfind("http://", 0) == 0)) {
        ShellExecuteW(nullptr, L"open", Utf8ToWide(u).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        LogMsg("[update] open url -> " + u);
      } else {
        LogMsg("[update] open url rejected (not http/https)");
      }
      return S_OK;
    }
    
    if (s.find("\"openReview\"") != std::string::npos) {
      OpenReviewWindow(JsonSubObject(s, "\"record\""));
      return S_OK;
    }
    
    if (s.find("\"openVis\"") != std::string::npos) {
      
      if (g_linkHwnd) PostMessageW(g_linkHwnd, WM_CLOSE, 0, 0);
      OpenVisWindow();
      return S_OK;
    }
    
    if (s.find("\"openSettings\"") != std::string::npos) {
      OpenSetWindow();
      return S_OK;
    }
    if (s.find("\"mainSync\"") != std::string::npos) {
      // the main window changed settings (AI sides, think time, ...): the settings window
      // is the master panel and follows immediately
      std::string patch = JsonStrAfterDecoded(s, "\"patch\":");
      if (!patch.empty()) {
        g_mainPatch = patch;
        if (g_setWebview) {
          g_setWebview->PostWebMessageAsJson(
              Utf8ToWide("{\"type\":\"setSync\",\"patch\":" + patch + "}").c_str());
        }
      }
      return S_OK;
    }
    if (s.find("\"openLink\"") != std::string::npos) {
      
      if (g_visHwnd) PostMessageW(g_visHwnd, WM_CLOSE, 0, 0);
      OpenLinkWindow();
      return S_OK;
    }
    
    // setLinkMode), but MsgHandler had **no such branch** - the message was silently swallowed, the link window
    // never learned the rule change and kept computing balance/eval under the old rule. Forward it here:
    // the link page's calc.js receives it and runs lkBridgeRule() -> highlight + BS.rule sync -> bridge.js clears the TT and recomputes.
    // Chart window title follows the UI language (English UI shows an English title)
    // Review main window -> detached chart window: forward the whole snapshot verbatim (the chart window only draws and sends control commands back)
    if (s.find("\"linkCfgSync\"") != std::string::npos) {
      std::string payload = s;
      size_t p = payload.find('{');
      if (p != std::string::npos) payload = payload.substr(p);
      PostToLinkPageSoon(payload);
      LogMsg("[link] rule sync main -> link: " + payload.substr(0, 120));
      return S_OK;
    }
    
    if (s.find("\"linkDrop\"") != std::string::npos) {
      int lx = JsonIntAfter(s, "\"x\":"), ly = JsonIntAfter(s, "\"y\":");
      
      bool lforce = s.find("\"force\":true") != std::string::npos;
      
      bool lreal = s.find("\"real\":true") != std::string::npos;
      LogMsg("[link] AI drop received at (" + std::to_string(lx) + "," + std::to_string(ly) +
             (lforce ? ") [force]" : "") + (lreal ? "[real]" : "") + " -> target click");
      if (lx >= 0 && lx < 25 && ly >= 0 && ly < 25) LinkAutoDropAt(lx, ly, lforce, lreal);
      return S_OK;
    }
    
    if (s.find("\"linkStats\"") != std::string::npos ||
        s.find("\"linkEval\"") != std::string::npos) {
      std::string payload = s;
      size_t pp = payload.find('{');
      if (pp != std::string::npos) payload = payload.substr(pp);
      PostToLinkPageSoon(payload);
      
      if (s.find("\"linkStats\"") != std::string::npos) LinkParseBest(s);
      return S_OK;
    }
    
    if (s.find("\"saveSgf\"") != std::string::npos) {
      SaveSgfFromPage(s, g_hwnd);
      return S_OK;
    }

    if (s.find("\"savePng\"") != std::string::npos) {
      SavePngFromPage(s, g_hwnd);
      return S_OK;
    }
    
    if (s.find("\"saveDocx\"") != std::string::npos) {
      DocxSaveResult r = SaveDocxFromPage(s, g_hwnd);
      PostToPage(std::string("{\"type\":\"docxSaved\",\"ok\":") + (r.ok ? "true" : "false") +
                 ",\"path\":" + JsonQuote(WideToUtf8(r.path)) + "}");
      return S_OK;
    }
    
    if (s.find("\"openReviewApp\"") != std::string::npos) {
      std::wstring exe = Join(ExeDir(), L"Review and analyze.exe");
      if (!FileExists(exe)) { LogMsg("[review] not found: " + WideToUtf8(exe)); return S_OK; }
      HINSTANCE hr = ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr,
                                   ExeDir().c_str(), SW_SHOWNORMAL);
      LogMsg("[review] launch " + WideToUtf8(exe) +
             (((INT_PTR)hr > 32) ? " ok" : " failed"));
      return S_OK;
    }

    // ---- Batch analysis section: tsv / folder / Analyze history ----
    if (s.find("\"chartTitle\"") != std::string::npos) {
      if (g_rvcHwnd && IsWindow(g_rvcHwnd))
        SetWindowTextW(g_rvcHwnd, kRvcTitle);
      return S_OK;
    }
    // Batch analysis: the code input reads the system clipboard (navigator.clipboard is refused when the WebView loses focus)
    if (s.find("\"chartSync\"") != std::string::npos) {
      g_chartSnap = s;
      if (g_rvcHwnd && g_rvcPageReady) PostToChartPage(s);
      return S_OK;
    }
    if (s.find("\"openChart\"") != std::string::npos) {
      OpenChartWindow();
      return S_OK;
    }

    if (s.find("\"saveTxt\"") != std::string::npos) {
      TxtSaveResult r = SaveTxtFromPage(s, g_hwnd);
      if (r.ok) {
        PostToPage("{\"type\":\"histExported\",\"n\":" + std::to_string(r.n) + "}");
        
        if (TestFlag("GB_TEST_HIST_ROUNDTRIP")) PostToPage("{\"type\":\"testHistNowImport\"}");
      }
      return S_OK;
    }
    
    if (s.find("\"openTxt\"") != std::string::npos) {
      std::string m = ReadTxtMessage(g_hwnd);
      if (!m.empty()) PostToPage(m);
      return S_OK;
    }
    
    if (s.find("\"histImported\"") != std::string::npos) {
      LogMsg("[hist] imported n=" + std::to_string(JsonIntAfter(s, "\"n\":")) +
             " fp=" + JsonStrAfter(s, "\"fp\":"));
      return S_OK;
    }

    // Use the latest and most scientific rendering for the WebView render process (user request):
    if (s.find("\"saveTsv\"") != std::string::npos) {
      TsvSaveResult r = SaveTsvFromPage(s, g_hwnd);
      PostToPage(std::string("{\"type\":\"tsvSaved\",\"ok\":") + (r.ok ? "true" : "false") +
                 ",\"path\":" + JsonQuote(WideToUtf8(r.path)) + "}");
      return S_OK;
    }
    if (s.find("\"batchPickFolder\"") != std::string::npos) {
      std::wstring p = PickBatchFolder(g_hwnd);
      PostToPage("{\"type\":\"batchFolderPicked\",\"path\":" + JsonQuote(WideToUtf8(p)) + "}");
      return S_OK;
    }
    if (s.find("\"batchWriteToFolder\"") != std::string::npos) {
      std::string dir = JsonStrAfterDecoded(s, "\"path\":");
      std::string name = JsonStrAfterDecoded(s, "\"name\":");
      std::string data = JsonStrAfterDecoded(s, "\"data\":");
      std::wstring out;
      bool ok = BatchWriteFile(Utf8ToWide(dir), Utf8ToWide(name), data, &out);
      PostToPage(std::string("{\"type\":\"batchFileSaved\",\"ok\":") + (ok ? "true" : "false") +
                 ",\"name\":" + JsonQuote(name) + ",\"path\":" + JsonQuote(WideToUtf8(out)) + "}");
      return S_OK;
    }
    if (s.find("\"batchHistSave\"") != std::string::npos) {
      BatchHistorySave(s);
      return S_OK;
    }
    // the old code unconditionally deleted Cache / Code Cache / GPUCache / ShaderCache on **every launch**.
    if (s.find("\"batchClipWatchOn\"") != std::string::npos) {
      StartClipWatch();
      return S_OK;
    }
    if (s.find("\"batchClipWatchOff\"") != std::string::npos) {
      StopClipWatch();
      return S_OK;
    }
    if (s.find("\"batchClipRead\"") != std::string::npos) {
      std::wstring txt = ReadClipboardText();
      PostToPage("{\"type\":\"batchClip\",\"text\":" + JsonQuote(WideToUtf8(txt)) + "}");
      return S_OK;
    }
    if (s.find("\"batchHistList\"") != std::string::npos) {
      BatchHistoryList();
      return S_OK;
    }
    if (s.find("\"batchHistRead\"") != std::string::npos) {
      BatchHistoryRead(s);
      return S_OK;
    }
    if (s.find("\"batchHistDelete\"") != std::string::npos) {
      BatchHistoryDelete(s);
      return S_OK;
    }
    return S_OK;
  }
};

class PermHandler : public Cb<ICoreWebView2PermissionRequestedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                   ICoreWebView2PermissionRequestedEventArgs* e) override {
    COREWEBVIEW2_PERMISSION_KIND k = COREWEBVIEW2_PERMISSION_KIND_UNKNOWN_PERMISSION;
    if (SUCCEEDED(e->get_PermissionKind(&k)) && k == COREWEBVIEW2_PERMISSION_KIND_CLIPBOARD_READ) {
      e->put_State(COREWEBVIEW2_PERMISSION_STATE_ALLOW);
    }
    return S_OK;
  }
};

static void RemoveDirRecursive(const std::wstring& dir) {
  WIN32_FIND_DATAW fd = {};
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return;
  do {
    std::wstring name = fd.cFileName;
    if (name == L"." || name == L"..") continue;
    std::wstring p = dir + L"\\" + name;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirRecursive(p);
    else DeleteFileW(p.c_str());
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  RemoveDirectoryW(dir.c_str());
}

static long long DirSizeRecursive(const std::wstring& dir) {
  long long sum = 0;
  WIN32_FIND_DATAW fd = {};
  HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) return 0;
  do {
    std::wstring name = fd.cFileName;
    if (name == L"." || name == L"..") continue;
    std::wstring p = dir + L"\\" + name;
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) sum += DirSizeRecursive(p);
    else sum += ((long long)fd.nFileSizeHigh << 32) | (long long)fd.nFileSizeLow;
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  return sum;
}

// Use the latest and most scientific rendering for the WebView render process (user request):
// the old code unconditionally deleted Cache / Code Cache / GPUCache / ShaderCache on **every launch**.
// That was a textbook anti-pattern: without Code Cache the whole calc.js (320 KB) is re-parsed/recompiled;
// without GPUCache + ShaderCache the GPU process rebuilds its shader cache every time;
// at best the first screen is slow, at worst the GPU process fails and falls back to software rendering. Clean **by size threshold**:
// only clear once the cache exceeds 96 MB (so long-term use cannot grow without bound); normal launches keep the hot cache.
static const long long kCachePurgeMinBytes = 96LL * 1024 * 1024;
static void ClearWebViewCache(const std::wstring& udf, const char* when) {
  if (udf.empty()) return;
  static const wchar_t* kDirs[] = {
    L"Cache", L"Code Cache", L"GPUCache", L"ShaderCache", L"VideoDecodeStats",
    L"blob_storage", L"Service Worker\\CacheStorage", L"Service Worker\\ScriptCache",
  };
  // 2026-12-05: the real layout is <udf>\EBWebView\Default\<cache> (some cache folders sit under
  // <udf>\EBWebView\<cache>). Only <udf>\Cache used to be checked, so 0 MB matched and nothing was ever cleaned.
  const std::wstring roots[] = {
    Join(Join(udf, L"EBWebView"), L"Default"),
    Join(udf, L"EBWebView"),
  };
  long long total = 0;
  for (const auto& root : roots)
    for (const wchar_t* d : kDirs) total += DirSizeRecursive(Join(root, d));
  if (total < kCachePurgeMinBytes) {
    LogMsg("[wv2] " + std::string(when) + " 缓存 " + std::to_string(total / (1024 * 1024)) +
           " MB < " + std::to_string(kCachePurgeMinBytes / (1024 * 1024)) +
           " MB 阈值，保留（热 Code/GPU/Shader 缓存 = 首屏更快、无需重建着色器）");
    return;
  }
  long long freed = 0;
  int n = 0;
  for (const auto& root : roots) {
    for (const wchar_t* d : kDirs) {
      std::wstring p = Join(root, d);
      if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
      long long sz = DirSizeRecursive(p);
      RemoveDirRecursive(p);
      if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) { freed += sz; n++; }
    }
  }
  if (n > 0)
    LogMsg("[wv2] " + std::string(when) + " 清掉 WebView2 缓存 " + std::to_string(n) +
           " 项目，约 " + std::to_string(freed / (1024 * 1024)) + " MB");
}

static std::string SysInfoJson() {
  std::string o = "{\"type\":\"sysInfo\"";

  o += ",\"cpuName\":" + JsonQuote(CpuName());
  o += ",\"physCores\":" + std::to_string(PhysCoreCount());
  o += ",\"logiCores\":" + std::to_string((int)std::thread::hardware_concurrency());
  DWORD mhz = 0;
  if (RegDword(HKEY_LOCAL_MACHINE,
               L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz", mhz) != ERROR_SUCCESS)
    mhz = 0;
  o += ",\"mhz\":" + std::to_string((int)mhz);

  eng::Caps ec = eng::GetCaps();
  o += std::string(",\"isa\":{\"avx2\":") + (ec.hasAVX2 ? "true" : "false") +
       ",\"avx512\":" + (ec.hasAVX512 ? "true" : "false") +
       ",\"avx512vnni\":" + (ec.hasAVX512VNNI ? "true" : "false") +
       ",\"avxvnni\":" + (ec.hasAVXVNNI ? "true" : "false") + "}";


  int l1 = 0, l2 = 0, l3 = 0;
  {
    DWORD len = 0;
    if (!GetLogicalProcessorInformationEx(RelationCache, nullptr, &len) &&
        GetLastError() == ERROR_INSUFFICIENT_BUFFER && len > 0) {
      std::vector<char> buf(len);
      if (GetLogicalProcessorInformationEx(RelationCache,
              (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &len)) {
        DWORD off = 0;
        while (off < len) {
          PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX pi =
              (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf.data() + off);
          if (pi->Relationship == RelationCache) {
            int kb = (int)(pi->Cache.CacheSize / 1024);
            if (pi->Cache.Level == 1 && kb > l1) l1 = kb;
            else if (pi->Cache.Level == 2 && kb > l2) l2 = kb;
            else if (pi->Cache.Level == 3 && kb > l3) l3 = kb;
          }
          if (pi->Size == 0) break;
          off += pi->Size;
        }
      }
    }
  }
  o += std::string(",\"cache\":{\"l1\":") + std::to_string(l1) +
       ",\"l2\":" + std::to_string(l2) + ",\"l3\":" + std::to_string(l3) + "}";

  MEMORYSTATUSEX ms = {};
  ms.dwLength = sizeof(ms);
  GlobalMemoryStatusEx(&ms);
  o += ",\"memTotalMB\":" + std::to_string((long long)(ms.ullTotalPhys / (1024 * 1024)));
  o += ",\"memAvailMB\":" + std::to_string((long long)(ms.ullAvailPhys / (1024 * 1024)));
  o += ",\"memLoad\":" + std::to_string((int)ms.dwMemoryLoad);

  HKEY hk = nullptr;
  std::wstring prod, build;
  if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                    L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_READ, &hk) == ERROR_SUCCESS && hk) {
    wchar_t b1[256] = {0}; DWORD sz = sizeof(b1), ty = 0;
    if (RegQueryValueExW(hk, L"ProductName", nullptr, &ty, (LPBYTE)b1, &sz) == ERROR_SUCCESS) prod = b1;
    wchar_t b2[64] = {0}; sz = sizeof(b2);
    if (RegQueryValueExW(hk, L"CurrentBuildNumber", nullptr, &ty, (LPBYTE)b2, &sz) == ERROR_SUCCESS) build = b2;
    else { DWORD nb = 0; if (RegDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber", nb) == ERROR_SUCCESS) build = std::to_wstring(nb); }
    RegCloseKey(hk);
  }
  o += ",\"osName\":" + JsonQuote(WideToUtf8(prod));
  o += ",\"osBuild\":" + JsonQuote(WideToUtf8(build));

  {
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t root[4] = {exe[0], L':', L'\\', 0};
    ULARGE_INTEGER freeBytes = {}, totalBytes = {}, totalFree = {};
    if (root[0] && GetDiskFreeSpaceExW(root, &freeBytes, &totalBytes, &totalFree))
      o += ",\"diskFreeGB\":" + std::to_string((long long)(totalFree.QuadPart / (1024ull * 1024 * 1024)));
    else
      o += ",\"diskFreeGB\":0";
  }

  o += ",\"variant\":" + JsonQuote(ec.variant);
  // Fastest variant measured on this machine (auto-bench cache, empty = not measured) - the ISA card labels it 'measured fastest'
  o += ",\"variantBench\":" + JsonQuote(ec.benchVariant);
  o += ",\"native\":" + std::string(ec.available ? "true" : "false");

  o += "}";
  return o;
}

static std::string SysMemJson() {
  MEMORYSTATUSEX ms;
  ms.dwLength = sizeof(ms);
  int totalMB = 0, availMB = 0, load = 0;
  if (GlobalMemoryStatusEx(&ms)) {
    totalMB = (int)(ms.ullTotalPhys / (1024ull * 1024ull));
    availMB = (int)(ms.ullAvailPhys / (1024ull * 1024ull));
    load = (int)ms.dwMemoryLoad;
  }
  return std::string("{\"type\":\"sysMem\",\"memTotalMB\":") + std::to_string(totalMB) +
         ",\"memAvailMB\":" + std::to_string(availMB) +
         ",\"memLoad\":" + std::to_string(load) + "}";
}

// host handshake: CPU/engine capability snapshot shared by the main page and the settings page
static std::string HostHandshakeJson() {
  eng::Caps ec = eng::GetCaps();
  // Switched to string concatenation (the old fixed 640-byte snprintf would truncate into invalid JSON when fields were added).
  int phys = PhysCoreCount();
  int logi = CpuCount();

  std::string o = "{\"type\":\"host\"";
  o += ",\"cpu\":" + std::to_string(logi);
  o += ",\"threadsDefault\":" + std::to_string(ThreadsDefault());
  o += ",\"threadsMax\":" + std::to_string(ThreadsMax());
  o += ",\"physCores\":" + std::to_string(phys);
  o += ",\"memMB\":" + std::to_string(MemTotalMB());
  o += ",\"memAvailMB\":" + std::to_string(MemAvailMB());
  o += std::string(",\"native\":") + (ec.available ? "true" : "false");
  // User thread / hash preferences are sent with the handshake; the page treats the host as the only source of truth (0 = unset)
  o += ",\"userThreads\":" + std::to_string(ec.userThreads);
  o += ",\"userHashMB\":" + std::to_string(ec.userHashMB);
  o += ",\"variant\":" + JsonQuote(ec.variant);
  o += ",\"cpuName\":" + JsonQuote(CpuName());
  // CPU ISA capabilities are sent with the host handshake (user: 'cannot switch engine variant manually'):
  // previously the page could only use `engine caps` (which requires waiting for engine probe/smoke, 3-8 s) and often got nothing =>
  // the variant drop-down only ever showed 'Auto'. The host message is sent right after page ready, so it arrives synchronously.
  o += std::string(",\"sse\":") + (ec.hasSSE ? "true" : "false");
  o += std::string(",\"avx2\":") + (ec.hasAVX2 ? "true" : "false");
  o += std::string(",\"avx512\":") + (ec.hasAVX512 ? "true" : "false");
  o += std::string(",\"avx512vnni\":") + (ec.hasAVX512VNNI ? "true" : "false");
  o += std::string(",\"avxvnni\":") + (ec.hasAVXVNNI ? "true" : "false");
  o += ",\"variantBench\":" + JsonQuote(ec.benchVariant);
  o += "}";

  LogMsg(std::string("[host] probe cpu=") + std::to_string(logi) +
         " threadsDefault=" + std::to_string(ThreadsDefault()) +
         " threadsMax=" + std::to_string(ThreadsMax()) +
         " phys=" + std::to_string(phys) +
         " smt=" + std::to_string(phys > 0 ? logi / phys : 0) +
         " memMB=" + std::to_string(MemTotalMB()) +
         " hw=" + std::to_string((int)std::thread::hardware_concurrency()));
  return o;
}

class DomHandler : public Cb<ICoreWebView2DOMContentLoadedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2DOMContentLoadedEventArgs*) override {

    PostToPage(HostHandshakeJson());
    PostToPage(SysInfoJson());   
    
    if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kMainTimerSysMem, kSysMemIntervalMs, nullptr);
    // Preload settings-window resources along with the main UI at startup (user request):
    // move prewarming to after the main UI is visible (StartBootPrewarm / kMainTimerPrewarmAll): creating it at DOM-ready
    // kept the host UI thread busy ~0.9 s, delaying the splash fade timer and visibly slowing startup.
    LogBoot("dom content loaded");
    FireTestHooks();
    return S_OK;
  }
};

static bool g_testHooksFired = false;
static void FireTestHooks() {
  if (g_testHooksFired) return;
  g_testHooksFired = true;
  
  char tv[8] = {0};
  
  if (GetEnvironmentVariableA("GB_TEST_OPEN_REVIEW", tv, sizeof(tv)) && tv[0] == '1') {
    char dv[16] = {0};
    UINT delayMs = 0;
    if (GetEnvironmentVariableA("GB_TEST_OPEN_REVIEW_DELAY_MS", dv, sizeof(dv))) {
      delayMs = (UINT)atoi(dv);
    }
    if (delayMs && g_hwnd && IsWindow(g_hwnd)) {
      SetTimer(g_hwnd, kRvTimerTestOpen, delayMs, nullptr);
      LogMsg("[rv] test hook: opening a review window in " + std::to_string(delayMs) + " ms");
    } else {
      PostToPage("{\"type\":\"testOpenReview\"}");
      LogMsg("[rv] test hook: asked the page to open a review window");
    }
  }
  memset(tv, 0, sizeof(tv));
  if (GetEnvironmentVariableA("GB_TEST_OPEN_SETTINGS", tv, sizeof(tv)) && tv[0] == '1') {
    OpenSetWindow();
    LogMsg("[set] test hook: settings window opened");
  }
  memset(tv, 0, sizeof(tv));
  if (GetEnvironmentVariableA("GB_TEST_SET_MINIMIZE", tv, sizeof(tv)) && tv[0] == '1') {
    UINT delayMs = 4000;                 // the settings window prewarm lands ~1.5 s after boot
    char dv[16] = {0};
    if (GetEnvironmentVariableA("GB_TEST_SET_MINIMIZE_DELAY_MS", dv, sizeof(dv)) && atoi(dv) > 0)
      delayMs = (UINT)atoi(dv);
    SetTimer(g_hwnd, kMainTimerTestSetMin, delayMs, nullptr);
    LogMsg("[set] test hook: minimizing the settings window in " + std::to_string(delayMs) + " ms");
  }
  memset(tv, 0, sizeof(tv));
  if (GetEnvironmentVariableA("GB_TEST_SAVE_POS", tv, sizeof(tv)) && tv[0] == '1') {
    PostToPage("{\"type\":\"testSavePos\"}");
    LogMsg("[save] test hook: asked the page to save the position");
  }
  
  memset(tv, 0, sizeof(tv));
  if (GetEnvironmentVariableA("GB_TEST_HIST_ROUNDTRIP", tv, sizeof(tv)) && tv[0] == '1') {
    PostToPage("{\"type\":\"testHistRoundtrip\"}");
    LogMsg("[hist] test hook: asked the page to export the history as txt");
  }
  
  memset(tv, 0, sizeof(tv));
  if (GetEnvironmentVariableA("GB_TEST_AI_BOTH", tv, sizeof(tv)) && tv[0] == '1') {
    PostToPage("{\"type\":\"testAiBoth\"}");
    LogMsg("[ai] test hook: asked the page to run the AI-vs-AI self-play walkthrough");
  }

  // Link-chain E2E test hook, no real game window needed:
  // GB_TEST_OPEN_LINK=1: open the link window after a delay, and once the page is ready inject 'I am Black + a synthetic 4B4W scan frame',
  // exercising the full chain analyze -> engine ack -> engineOut push -> recommended move.
  memset(tv, 0, sizeof(tv));
  if (GetEnvironmentVariableA("GB_TEST_OPEN_LINK", tv, sizeof(tv)) && tv[0] == '1') {
    UINT delayMs = 2500;
    char dv[16] = {0};
    if (GetEnvironmentVariableA("GB_TEST_LINK_DELAY_MS", dv, sizeof(dv))) delayMs = (UINT)atoi(dv);
    if (delayMs < 500) delayMs = 500;
    if (g_hwnd && IsWindow(g_hwnd)) {
      SetTimer(g_hwnd, kMainTimerTestLink, delayMs, nullptr);
      LogMsg("[test] GB_TEST_OPEN_LINK: link window opens in " + std::to_string(delayMs) + " ms");
    }
  }

  // Persistence regression hook: inject JS into the main page (for scenarios only verifiable on a real machine, e.g. 'change a
  // drop-down -> restart -> value persists'). Only active when GB_TEST_EVAL is set, zero cost in normal startup.
  {
    char ev[2048] = {0};
    if (GetEnvironmentVariableA("GB_TEST_EVAL", ev, sizeof(ev)) && ev[0] && g_webview) {
      g_webview->ExecuteScript(Utf8ToWide(ev).c_str(), nullptr);
      LogMsg("[test] GB_TEST_EVAL injected (" + std::to_string(strlen(ev)) + " chars)");
    }
  }
}

static unsigned long long UiStamp() {
  static unsigned long long stamp = 0;
  if (!stamp) {
    wchar_t exe[MAX_PATH] = { 0 };
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    WIN32_FILE_ATTRIBUTE_DATA fa = {};
    if (GetFileAttributesExW(exe, GetFileExInfoStandard, &fa))
      stamp = ((unsigned long long)fa.ftLastWriteTime.dwHighDateTime << 32) |
              (unsigned long long)fa.ftLastWriteTime.dwLowDateTime;
    if (!stamp) stamp = 1;
  }
  return stamp;
}

static std::wstring MainNavUrl(const wchar_t* def) {
  char nu[300] = { 0 };
  if (GetEnvironmentVariableA("GB_NAV_URL", nu, sizeof(nu)) && nu[0]) return Utf8ToWide(nu);
  std::wstring url(def);
  url += (url.find(L'?') == std::wstring::npos) ? L'?' : L'&';
  url += L"v=" + std::to_wstring(UiStamp());
  return url;
}

class NavHandler : public Cb<ICoreWebView2NavigationCompletedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                   ICoreWebView2NavigationCompletedEventArgs* e) override {
    BOOL ok = FALSE;
    if (e) e->get_IsSuccess(&ok);
    if (ok) {
      LogBoot("navigation completed");
    } else {
      COREWEBVIEW2_WEB_ERROR_STATUS es = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
      if (e) e->get_WebErrorStatus(&es);
      LogMsg("[boot] navigation FAILED err=" + std::to_string((int)es));
    }
    return S_OK;
  }
};

static void RecoverMainWebView();   // Declared after EnvHandler

class ProcFailHandler : public Cb<ICoreWebView2ProcessFailedEventHandler> {
 public:
  explicit ProcFailHandler(std::wstring url) : url_(std::move(url)) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2ProcessFailedEventArgs* e) override {
    COREWEBVIEW2_PROCESS_FAILED_KIND k = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
    if (e) e->get_ProcessFailedKind(&k);
    if (k == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
      // Measured cause: the review program killed the shared msedgewebview2.exe on exit, so the trainer's window stayed but its page went white.
      // Once the browser process is gone the old WebView cannot be re-navigated: the main-window timer takes over
      // and rebuilds the environment plus controller (RecoverMainWebView).
      LogMsg("[wv2] browser process exited - scheduling full controller rebuild");
      g_wvFailKind.store((int)k);
      if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kMainTimerRecoverWv, 300, nullptr);
      return S_OK;
    }
    if (k == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE ||
        k == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) {
      LogMsg("[wv2] render process died (kind=" + std::to_string((int)k) + ") - re-navigating");
      if (sender) sender->Navigate(url_.c_str());
    }
    return S_OK;
  }
 private:
  std::wstring url_;
};

static std::wstring UiBaseUrl(const char* tag) {
  std::wstring url = L"https://gbcalc.test/calc.html";
  if (tag && std::string(tag) == "rv")  url += L"?rv=1";
  if (tag && std::string(tag) == "vis") url += L"?vis=1";
  
  if (tag && std::string(tag) == "link") url += L"?link=1";
  if (tag && std::string(tag) == "set") url += L"?set=1";
  if (tag && std::string(tag) == "rva") url += L"?rva=1";
  if (tag && std::string(tag) == "rvc") url += L"?rvc=1";
  if (tag && std::string(tag) == "setrva") url += L"?set=1&rva=1";
  return url;
}

static void SetupUiServing(ICoreWebView2* wv, const char* tag) {
  std::wstring base = UiBaseUrl(tag);
  
  EventRegistrationToken rtok = {};
  HRESULT rh = wv->add_WebResourceRequested(&g_resHandler, &rtok);
  HRESULT hf = wv->AddWebResourceRequestedFilter(L"https://gbcalc.test/*",
                                                 COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);
  char bb[220];
  snprintf(bb, sizeof(bb),
           "[%s] UI via in-process interceptor (zero-TCP hardlink) add=0x%08lX filter=0x%08lX base=%ls",
           tag ? tag : "wv2", (unsigned long)rh, (unsigned long)hf, base.c_str());
  LogMsg(bb);
  EventRegistrationToken ptok = {};
  wv->add_ProcessFailed(new ProcFailHandler(base), &ptok);
}

// (Forward declaration: defined before EnvHandler but used inside CtlHandler)
static void HardenWebviewSettings(ICoreWebView2* wv, const char* tag);

class CtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
    if (FAILED(hr) || !ctl) {
      LogMsg("[wv2] controller creation failed");
      // On some machines the browser process has not fully exited / the user-data dir is briefly locked, and controller creation fails.
      // The old code simply gave up = permanent splash, looking like 'the app will not open'. Now retry automatically three times.
      static int s_retry = 0;
      if (s_retry < 3 && g_hwnd && IsWindow(g_hwnd)) {
        s_retry++;
        LogMsg("[wv2] retry controller creation #" + std::to_string(s_retry) + "/3 in 1.2s");
        SetTimer(g_hwnd, kMainTimerRetryCtl, 1200, nullptr);
      } else {
        LogMsg("[wv2] controller creation failed permanently");
      }
      return S_OK;
    }
    g_controller = ctl;
    ctl->AddRef();
    ctl->get_CoreWebView2(&g_webview);
    if (g_webview) {
      g_webview->AddRef();
      HardenWebviewSettings(g_webview, "wv2");
      
      ICoreWebView2_2* wv2 = nullptr;
      if (SUCCEEDED(g_webview->QueryInterface(__uuidof(ICoreWebView2_2), (void**)&wv2)) && wv2) {
        EventRegistrationToken t = {};
        wv2->add_DOMContentLoaded(new DomHandler(), &t);
        wv2->Release();
      }
      EventRegistrationToken tok = {};
      g_webview->add_WebMessageReceived(new MsgHandler(), &tok);
      EventRegistrationToken ntok = {};
      g_webview->add_NavigationCompleted(new NavHandler(), &ntok);
      EventRegistrationToken ptok = {};
      g_webview->add_PermissionRequested(new PermHandler(), &ptok);
      
#ifdef GB_REVIEW_APP
      SetupUiServing(g_webview, "rva");
#else
      SetupUiServing(g_webview, "wv2");
#endif
      LogBoot("controller ready");
#ifdef GB_REVIEW_APP
      /* Review and analyze: the main window goes straight to the review-analysis page (no history / recite-review chooser) */
      g_webview->Navigate(MainNavUrl(UiBaseUrl("rva").c_str()).c_str());
      LogMsg("[wv2] navigated to " + WideToUtf8(MainNavUrl(UiBaseUrl("rva").c_str())));
#else
      g_webview->Navigate(MainNavUrl(UiBaseUrl(nullptr).c_str()).c_str());
      LogMsg("[wv2] navigated to " + WideToUtf8(MainNavUrl(UiBaseUrl(nullptr).c_str())));   
#endif
    }
    
    SetWebviewBg(ctl, g_uiBg);
    // Do not flash multiple logos / black or white screens / blank fill on startup (user request):
    // no longer hide the WebView waiting for the first frame: it is visible immediately and composites in the background,
    // with a native splash overlay on top. When the page is ready the overlay is removed and the final UI is already underneath
    // => no 'theme-color blank window' in between (hide->show would wait 70-230 ms for the compositor's first frame).
    if (GbPageSplashMode()) {
      // Experiment: transparent WebView + in-page #boot splash, no popup overlay (compositor never occluded, cheapest frame chase).
      SetWebviewBgTransparent(ctl);
      LayoutWebView();
      ctl->put_IsVisible(TRUE);
      LogMsg("[ui] page-splash mode (transparent webview, no popup cover)");
      return S_OK;
    }
    ctl->put_IsVisible(FALSE);      // Do not reveal the base color at creation (the overlay covers it immediately)
    LayoutWebView();
    ShowSplashLayer();
    ctl->put_IsVisible(TRUE);
    return S_OK;
  }
};

// Use the latest and most scientific rendering for the WebView render process (user request):
// three WebView2 switches for 'scientific rendering / no throttling'. Passing nullptr as the third argument to
// CreateCoreWebView2EnvironmentWithOptions used to mean pure Chromium defaults - the worst possible set for desktop apps:
// (1) occluded/minimized windows are treated as occluded/backgrounded, the render process is deprioritized and timers
// are throttled to 1 Hz or frozen. The main window is often covered by the link-select / recognition / review windows;
// once bridge.js's 60 ms polling or waitForMove's 5 ms polling is throttled, the engine may be computing but
// the page cannot read its output = the user's 'engine will not connect / no evaluation' report.
// (2) canvas curves / board use software raster, so the UI visibly drops frames when the engine saturates the CPU.
// Explicitly disable throttling, enable GPU raster + zero-copy, and disable Windows native occlusion computation (it pauses
// frame submission for covered windows, a pure negative for a layout with overlay windows over the main window).
// The GB_WV2_ARGS environment variable can override the whole set (diagnostics), or GB_WV2_ARGS_EXTRA to append.
static std::wstring GbWv2BrowserArgs() {
  auto getenvW = [](const char* n) -> std::wstring {
    char b[2048] = {0};
    DWORD n2 = GetEnvironmentVariableA(n, b, sizeof(b));
    return (n2 > 0 && n2 < sizeof(b)) ? Utf8ToWide(std::string(b, n2)) : std::wstring();
  };
  std::wstring over = getenvW("GB_WV2_ARGS");
  // GB_WV2_ARGS=none => explicitly 'no extra arguments' (diagnostics; an empty value would be treated as unset on Windows)
  if (_wcsicmp(over.c_str(), L"none") == 0) return L"";
  if (!over.empty()) return over;
  // Note: Chromium honors only the **last** --enable-features / --disable-features, so each kind appears once
  // (combine multiple features with commas).
  std::wstring a =
      L"--disable-background-timer-throttling"          // setInterval/setTimeout not throttled
      L" --disable-backgrounding-occluded-windows"      // keep normal priority even when occluded
      L" --disable-renderer-backgrounding"              // no render-priority drop in background/occluded state
      L" --disable-features=CalculateNativeWinOcclusion"; // do not pause frame submission when occluded
  // Low-end machines (<8 GB RAM or <4 physical/logical cores) do not force GPU raster / zero-copy / OOP canvas:
  // on old integrated GPUs and drivers these experimental paths can slow or even hang the first UI; Chromium defaults are safer.
  {
    MEMORYSTATUSEX ms = {}; ms.dwLength = sizeof(ms);
    SYSTEM_INFO si = {};
    GetSystemInfo(&si);
    bool lowRes = false;
    if (GlobalMemoryStatusEx(&ms))
      lowRes = (ms.ullTotalPhys < (8ull << 30)) || (si.dwNumberOfProcessors < 4);
    if (!lowRes)
      a += L" --enable-gpu-rasterization"               // GPU raster (smoother board / curves)
           L" --enable-zero-copy"                       // zero-copy composition
           L" --enable-features=CanvasOopRasterization"; // canvas uses out-of-process raster
  }
  a +=
      // Startup slimming: disable the first-run wizard, background component updates/sync/crash reporting and other cold-start work
      // unrelated to the UI. On low-end machines / mechanical disks these background tasks visibly slow the first screen.
      L" --no-first-run --no-default-browser-check"
      L" --disable-background-networking --disable-component-update --disable-sync"
      L" --disable-default-apps --disable-breakpad --disable-crash-reporter"
      L" --metrics-recording-only --disable-domain-reliability"
      L" --disable-client-side-phishing-detection";
  std::wstring extra = getenvW("GB_WV2_ARGS_EXTRA");
  if (!extra.empty()) { a += L" "; a += extra; }
  return a;
}

// Minimal ICoreWebView2EnvironmentOptions implementation (only used to inject AdditionalBrowserArguments).
// TargetCompatibleBrowserVersion must be **lower** than the installed runtime: too high makes environment creation fail
// outright (no UI at all); too low merely means 'do not exclude any installed runtime'.
class EnvOptions : public ICoreWebView2EnvironmentOptions {
 public:
  explicit EnvOptions(std::wstring args) : m_args(std::move(args)) {}
  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&m_rc); }
  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = InterlockedDecrement(&m_rc);
    if (r == 0) delete this;
    return r;
  }
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** pp) override {
    if (!pp) return E_POINTER;
    *pp = nullptr;
    if (riid == __uuidof(ICoreWebView2EnvironmentOptions) || riid == IID_IUnknown) {
      *pp = static_cast<ICoreWebView2EnvironmentOptions*>(this);
      AddRef();
      return S_OK;
    }
    return E_NOINTERFACE;
  }
  HRESULT STDMETHODCALLTYPE get_AdditionalBrowserArguments(LPWSTR* value) override {
    return Dup(value, m_args);
  }
  HRESULT STDMETHODCALLTYPE put_AdditionalBrowserArguments(LPCWSTR value) override {
    m_args = value ? value : L"";
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE get_Language(LPWSTR* value) override { return Dup(value, L""); }
  HRESULT STDMETHODCALLTYPE put_Language(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_TargetCompatibleBrowserVersion(LPWSTR* value) override {
    return Dup(value, L"100.0.0.0");
  }
  HRESULT STDMETHODCALLTYPE put_TargetCompatibleBrowserVersion(LPCWSTR) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE get_AllowSingleSignOnUsingOSPrimaryAccount(BOOL* allow) override {
    if (allow) *allow = FALSE;
    return S_OK;
  }
  HRESULT STDMETHODCALLTYPE put_AllowSingleSignOnUsingOSPrimaryAccount(BOOL) override { return S_OK; }
  std::wstring args() const { return m_args; }

 private:
  static HRESULT Dup(LPWSTR* value, const std::wstring& s) {
    if (!value) return E_POINTER;
    size_t n = s.size() + 1;
    *value = (LPWSTR)CoTaskMemAlloc(n * sizeof(wchar_t));
    if (!*value) return E_OUTOFMEMORY;
    memcpy(*value, s.c_str(), n * sizeof(wchar_t));
    return S_OK;
  }
  ULONG m_rc = 1;
  std::wstring m_args;
};

// ---- WebView2 safety and stability rails ---------------------------------------------------------
// 2026-12-05 (vulnerability scan): the app window may only load the built-in UI (https://gbcalc.test/).
// Otherwise any accidental navigation (an external link, an injection) would hand chrome.webview's message bridge
// to a remote page, which could then call the host's file write and program launch interfaces. This is rejected in NavigationStarting.
class NavGuardHandler : public Cb<ICoreWebView2NavigationStartingEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                   ICoreWebView2NavigationStartingEventArgs* e) override {
    if (!e) return S_OK;
    LPWSTR uriW = nullptr;
    std::wstring u;
    if (SUCCEEDED(e->get_Uri(&uriW)) && uriW) {
      u = uriW;
      CoTaskMemFree(uriW);
    }
    bool allowed = (u.rfind(L"https://gbcalc.test/", 0) == 0) ||
                   (u == L"https://gbcalc.test") || (u == L"about:blank");
    if (!allowed) {
      e->put_Cancel(TRUE);
      LogMsg("[nav] blocked navigation -> " + WideToUtf8(u).substr(0, 160));
    }
    return S_OK;
  }
};

// window.open and target=_blank: WebView2 would open a window without UI (carrying the same message bridge).
// Mark them all as handled; external links go to the system browser and built-in pages (never reached in HOST mode) are ignored.
class NewWinGuardHandler : public Cb<ICoreWebView2NewWindowRequestedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                   ICoreWebView2NewWindowRequestedEventArgs* e) override {
    if (!e) return S_OK;
    LPWSTR uriW = nullptr;
    std::wstring u;
    if (SUCCEEDED(e->get_Uri(&uriW)) && uriW) {
      u = uriW;
      CoTaskMemFree(uriW);
    }
    e->put_Handled(TRUE);
    if (u.rfind(L"https://gbcalc.test/", 0) != 0 &&
        (u.rfind(L"https://", 0) == 0 || u.rfind(L"http://", 0) == 0)) {
      ShellExecuteW(nullptr, L"open", u.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    LogMsg("[nav] new-window request handled: " + WideToUtf8(u).substr(0, 160));
    return S_OK;
  }
};

// Apply to every WebView2: unify 'disable unneeded built-in UI/interactions + keep an engineering scale convention'.
// Only add items that **do not change existing interactions**: status bar, context menu, zoom, pinch, swipe navigation, autofill,
// file drag-and-drop, built-in error page. Deliberately **leave** AreBrowserAcceleratorKeysEnabled alone (disabling it would also kill
// Ctrl+C, removing the keyboard path for the Copy Code button).
static void HardenWebviewSettings(ICoreWebView2* wv, const char* tag) {
  if (!wv) return;
  ICoreWebView2Settings* st = nullptr;
  if (FAILED(wv->get_Settings(&st)) || !st) return;
  st->put_IsStatusBarEnabled(FALSE);
  st->put_AreDefaultContextMenusEnabled(FALSE);
  // Built-in developer tools are disabled, so F12 and Ctrl+Shift+I cannot be used to edit the page and then call the host's file write API.
  // Editing shortcuts such as Ctrl+C and Ctrl+V are unaffected (AreBrowserAcceleratorKeysEnabled stays at its default).
  st->put_AreDevToolsEnabled(FALSE);
  ICoreWebView2Settings3* st3 = nullptr;
  if (SUCCEEDED(st->QueryInterface(__uuidof(ICoreWebView2Settings3), (void**)&st3)) && st3) {
    st3->put_IsZoomControlEnabled(FALSE);
    st3->Release();
  }
  ICoreWebView2Settings4* st4 = nullptr;
  if (SUCCEEDED(st->QueryInterface(__uuidof(ICoreWebView2Settings4), (void**)&st4)) && st4) {
    st4->put_IsGeneralAutofillEnabled(FALSE);
    st4->put_IsPasswordAutosaveEnabled(FALSE);
    st4->Release();
  }
  ICoreWebView2Settings5* st5 = nullptr;
  if (SUCCEEDED(st->QueryInterface(__uuidof(ICoreWebView2Settings5), (void**)&st5)) && st5) {
    st5->put_IsPinchZoomEnabled(FALSE);
    st5->Release();
  }
  ICoreWebView2Settings6* st6 = nullptr;
  if (SUCCEEDED(st->QueryInterface(__uuidof(ICoreWebView2Settings6), (void**)&st6)) && st6) {
    st6->put_IsSwipeNavigationEnabled(FALSE);
    st6->Release();
  }
  st->Release();
  EventRegistrationToken navTok = {};
  wv->add_NavigationStarting(new NavGuardHandler(), &navTok);
  EventRegistrationToken newWinTok = {};
  wv->add_NewWindowRequested(new NewWinGuardHandler(), &newWinTok);
  LogMsg(std::string("[wv2] ") + (tag ? tag : "?") + " settings hardened (throttle-free render)");
}

class EnvHandler : public Cb<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler> {
 public:
  explicit EnvHandler(bool allowFallback) : m_allowFallback(allowFallback) {}
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Environment* env) override {
    if (FAILED(hr) || !env) {
      char hrbuf[24] = {0};
      sprintf_s(hrbuf, "0x%08X", (unsigned)hr);
      // Safety fallback: on some old-driver / enterprise-policy machines custom browser args make environment creation fail asynchronously.
      // Retry once with Chromium defaults first, to avoid 'runtime installed but app will not open'.
      if (m_allowFallback) {
        LogMsg(std::string("[wv2] env create with args failed hr=") + hrbuf +
               " -> retry with defaults");
        HRESULT hr2 = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, WebView2UserDataDir().c_str(), nullptr, new EnvHandler(false));
        if (SUCCEEDED(hr2)) return S_OK;
        sprintf_s(hrbuf, "0x%08X", (unsigned)hr2);
      }
      LogMsg(std::string("[wv2] environment creation failed - is WebView2 Runtime installed? hr=") + hrbuf);
      // Ensure it runs properly on other machines too (Windows 10 or later, user request):
      // the old code wrote one log line and returned - on a machine without the WebView2 runtime
      // (stripped Win10 / LTSC / Edge never installed), the user saw a blank dead window with no idea what
      // happened or how to fix it; clicking No in the installer to skip the runtime check also lands here. Show an explicit
      // bilingual hint plus a one-click link to the official download page (same link as the MeterGomokuLink.iss installer).
      static const wchar_t* kUrl = L"https://go.microsoft.com/fwlink/p/?LinkId=2124703";
      std::wstring msg =
          L"本软件需要「Microsoft Edge WebView2 运行时」。\n"
          L"Windows 11 及绝大多数 Windows 10 已随 Edge 预装，本机未检测到。\n\n"
          L"点「是」立即打开官方下载页，装完后重新启动本软件即可。\n\n"
          L"This app needs the Microsoft Edge WebView2 Runtime, which was not found on "
          L"this machine.\nClick Yes to open the official download page, then restart the "
          L"app.\n\n";
      msg += kUrl;
      int r = MessageBoxW(g_hwnd, msg.c_str(),
                          GB_BRAND_NAME L" - 缺少 WebView2 运行时 / WebView2 Runtime missing",
                          MB_ICONERROR | MB_YESNO | MB_SETFOREGROUND);
      if (r == IDYES)
        ShellExecuteW(nullptr, L"open", kUrl, nullptr, nullptr, SW_SHOWNORMAL);
      return S_OK;
    }
    g_env = env;
    env->AddRef();
    LogBoot("wv2 env ready");
    // Record the WebView2 runtime version actually in use in the log ('latest and most scientific rendering'
    // must be verifiable: the log shows the render engine version directly instead of guessing).
    {
      LPWSTR bv = nullptr;
      if (SUCCEEDED(env->get_BrowserVersionString(&bv)) && bv) {
        LogMsg("[wv2] runtime " + WideToUtf8(bv));
        CoTaskMemFree(bv);
      }
      LogMsg("[wv2] browser args: " + WideToUtf8(GbWv2BrowserArgs()));
    }
    env->CreateCoreWebView2Controller(g_hwnd, new CtlHandler());
    return S_OK;
  }
 private:
  bool m_allowFallback;
};

// 2026-12-05 (stability fix): self-healing after the WebView2 process fails as a whole.
// Measured cause: the review program's exit killed the msedgewebview2.exe shared by both, leaving the trainer window
// with a permanently white page and no recovery path. User data folders are now isolated and WebView2 processes are no longer killed;
// this is the last line: a renderer or GPU exit triggers Reload, a browser-process exit rebuilds the environment and controller.
static void RecoverMainWebView() {
  if (!g_hwnd || !IsWindow(g_hwnd)) return;
  int kind = g_wvFailKind.exchange(-1);
  if (kind < 0) return;
  static DWORD lastRecover = 0;
  DWORD now = GetTickCount();
  if (lastRecover && now - lastRecover < 3000) return;
  lastRecover = now;
  if (kind == (int)COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
    LogMsg("[wv2] browser process exited -> rebuild environment/controller");
    if (g_webview) { g_webview->Release(); g_webview = nullptr; }
    if (g_controller) { g_controller->Release(); g_controller = nullptr; }
    if (g_env) { g_env->Release(); g_env = nullptr; }
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, WebView2UserDataDir().c_str(), nullptr, new EnvHandler(true));
    if (FAILED(hr)) {
      char b[48] = {0};
      sprintf_s(b, "0x%08X", (unsigned)hr);
      LogMsg(std::string("[wv2] recovery env create failed hr=") + b);
    }
  } else {
    LogMsg("[wv2] render/gpu process exited -> reload page");
    if (g_webview) g_webview->Reload();
  }
}

static std::wstring UiFile() {
  wchar_t tmp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, tmp);
  return Join(std::wstring(tmp), L"GomokuTrainer.ui");
}

static void LoadUiPrefs() {
  FILE* f = _wfopen(UiFile().c_str(), L"rb");
  if (!f) return;
  char buf[128] = {0};
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  std::string s(buf, n);
  std::string theme = "dark", bg, lang = "zh";
  size_t p1 = s.find('|');
  if (p1 != std::string::npos) {
    theme = s.substr(0, p1);
    size_t p2 = s.find('|', p1 + 1);
    if (p2 != std::string::npos) {
      bg = s.substr(p1 + 1, p2 - p1 - 1);
      lang = s.substr(p2 + 1);
    } else {
      bg = s.substr(p1 + 1);
    }
  }
  while (!lang.empty() && (unsigned char)lang[lang.size() - 1] <= 32) lang.erase(lang.size() - 1);
  g_uiDark = (theme != "light");
  g_uiFg = g_uiDark ? RGB(0x9a, 0xa0, 0xa6) : RGB(0x8a, 0x8a, 0x86);
  if (bg.size() >= 7 && bg[0] == '#') {
    unsigned r = 0, g = 0, b = 0;
    if (sscanf(bg.substr(0, 7).c_str(), "#%2x%2x%2x", &r, &g, &b) == 3) {
      g_uiBg = RGB((BYTE)r, (BYTE)g, (BYTE)b);
    }
  }
  g_uiText = (lang.rfind("en", 0) == 0) ? L"Loading…" : L"加载中…";
  
  g_uiLangEn = (lang.rfind("en", 0) == 0);
  LogMsg("[ui] splash prefs loaded (theme=" + theme + " bg=" + bg + " lang=" + lang + ")");
}

static void SaveUiPrefs(const std::string& s) {
  std::string theme = JsonStrAfterDecoded(s, JKey("theme").c_str());
  std::string bg = JsonStrAfterDecoded(s, JKey("bg").c_str());
  std::string lang = JsonStrAfterDecoded(s, JKey("lang").c_str());
  if (!lang.empty()) g_uiLangEn = (lang.rfind("en", 0) == 0);
  if (theme != "light" && theme != "dark") theme = "dark";
  if (lang != "en") lang = "zh";
  std::string line = theme + "|" + bg + "|" + lang;
  FILE* f = _wfopen(UiFile().c_str(), L"wb");
  if (!f) return;
  fwrite(line.data(), 1, line.size(), f);
  fclose(f);
}

// Persist point for the user's engine prefs (threads / hash) - the single source of truth.
// Root cause of "thread count is not saved": the value only lived in page localStorage,
// which Chromium commits lazily (~5s) while the app terminates the WebView2 child on exit,
// so the write was lost (observed: set 5 -> restart read back 3). engineConfig reaches the
// host synchronously, so writing here bypasses that async commit entirely.
// Persist point for the link Recognition Params overlay (single source of truth). Same rationale as
// EnginePrefFile: the host gets the message synchronously, so writing here beats the page's
// lazily-committed localStorage. Format: `interval|gray|blackOff|whiteOff|blackPct|whitePct`.
static std::wstring LinkRecogPrefFile() {
  wchar_t tmp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, tmp);
  return Join(std::wstring(tmp), L"GomokuTrainer.linkrecog");
}

static void ClampLinkRecog(int& interval, int& gray, int& blackOff, int& whiteOff,
                           int& blackPct, int& whitePct) {
  auto clamp = [](int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); };
  interval = clamp(interval, 40, 2000);   // Sync interval (ms): lower bound 40 to avoid busy looping
  gray     = clamp(gray, 0, 255);
  blackOff = clamp(blackOff, 0, 255);
  whiteOff = clamp(whiteOff, 0, 255);
  blackPct = clamp(blackPct, 0, 100);
  whitePct = clamp(whitePct, 0, 100);
}

static std::string LinkRecogJson() {
  char b[256];
  snprintf(b, sizeof(b),
           "{\"interval\":%d,\"gray_offset\":%d,\"black_offset\":%d,"
           "\"white_offset\":%d,\"black_percent\":%d,\"white_percent\":%d}",
           g_syncInterval.load(), g_syncGray.load(), g_syncBlackOff.load(),
           g_syncWhiteOff.load(), g_syncBlackPct.load(), g_syncWhitePct.load());
  return std::string(b);
}

static void LoadLinkRecogPrefs() {
  FILE* f = _wfopen(LinkRecogPrefFile().c_str(), L"rb");
  if (!f) return;
  char buf[96] = {0};
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  int iv = 200, gr = 50, bo = 96, wo = 96, bp = 33, wp = 33;
  if (n == 0 || sscanf(buf, "%d|%d|%d|%d|%d|%d", &iv, &gr, &bo, &wo, &bp, &wp) < 1) return;
  ClampLinkRecog(iv, gr, bo, wo, bp, wp);
  g_syncInterval.store(iv);
  g_syncGray.store(gr);
  g_syncBlackOff.store(bo);
  g_syncWhiteOff.store(wo);
  g_syncBlackPct.store(bp);
  g_syncWhitePct.store(wp);
  LogMsg("[link] loaded recog prefs: " + LinkRecogJson());
}

static void SaveLinkRecogPrefs() {
  std::string line = std::to_string(g_syncInterval.load()) + "|" +
                     std::to_string(g_syncGray.load()) + "|" +
                     std::to_string(g_syncBlackOff.load()) + "|" +
                     std::to_string(g_syncWhiteOff.load()) + "|" +
                     std::to_string(g_syncBlackPct.load()) + "|" +
                     std::to_string(g_syncWhitePct.load());
  FILE* f = _wfopen(LinkRecogPrefFile().c_str(), L"wb");
  if (!f) return;
  fwrite(line.data(), 1, line.size(), f);
  fflush(f);                        // flush now: survives a hard kill
  fclose(f);
}

// Save-list for link Recognition Params (user: up to 50 entries), of the form
// [{"name":"...","recog":{"interval":..,...},"ts":1690000000000}, ...].
// Windows' window-opening animation scales the main window from 0.85x to 100% (~250 ms). The splash overlay
// the EnginePrefFile comment), so the host is again the **single authority** on disk:
// - the page sends the whole JSON package only on Save / Delete / Undo (linkRecogSlots); the host writes it verbatim;
// - when the link window is ready the host fills the package back into the page.
// The host **does not parse** the package: the page builds it with JSON.stringify and reads it with JSON.parse; C++ only checks
// 'is an array, reasonable size', avoiding a JSON parser (quotes/backslashes in names round-trip via JSON escaping).
// Corrupt or hand-edited into something else
static std::wstring LinkRecogSlotsFile() {
  wchar_t tmp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, tmp);
  return Join(std::wstring(tmp), L"GomokuTrainer.linkrecog.slots");
}

static std::string ReadLinkRecogSlots() {
  FILE* f = _wfopen(LinkRecogSlotsFile().c_str(), L"rb");
  if (!f) return std::string("[]");
  std::string out;
  char buf[4096];
  size_t n;
  while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
  fclose(f);
  size_t p = out.find_first_not_of(" \r\n\t");
  if (p == std::string::npos || out[p] != '[') return std::string("[]");   // Startup splash / multiple logos (user request):
  return out;
}

static void WriteLinkRecogSlots(const std::string& blob) {
  FILE* f = _wfopen(LinkRecogSlotsFile().c_str(), L"wb");
  if (!f) return;
  fwrite(blob.data(), 1, blob.size(), f);
  fflush(f);                        // flush now: survives a hard kill
  fclose(f);
}

static void ApplyDarkTitleBar(HWND h, bool dark) {
  if (!h || !IsWindow(h)) return;
  BOOL v = dark ? TRUE : FALSE;
  if (FAILED(DwmSetWindowAttribute(h, 20, &v, sizeof(v)))) {
    DwmSetWindowAttribute(h, 19, &v, sizeof(v));
  }
}

// Windows' window-opening animation scales the main window from 0.85x to 100% (~250 ms). The splash overlay
// Windows' window-opening animation scales the main window from 0.85x to 100% (about 250 ms). The splash overlay
// with no popup layer needed over the WebView (and no 200-400 ms frame chase after occlusion).
// "Meter Gomoku" stacked on itself (what the user called "several logos loading"), with a frame of plain background in between.
// Disable the DWM transition at open time (avoid the '0.85x main window + half splash' double logo / white flash);
static void DisableDwmTransitions(HWND h) {
  if (!h || !IsWindow(h)) return;
  BOOL on = TRUE;
  DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &on, sizeof(on));
}

// but maximize/minimize also need system animation, so re-enable the transition once the window is really visible.
// Restore with a one-shot thread timer to avoid each window hanging its own WM_TIMER branch.
// Fully transparent default background (alpha=0): before WebView draws anything, the host's GDI-painted branded splash
static void EnableDwmTransitions(HWND h) {
  if (!h || !IsWindow(h)) return;
  BOOL off = FALSE;
  DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof(off));
}
static std::vector<HWND> g_transPending;
static void CALLBACK TransRestoreProc(HWND, UINT, UINT_PTR id, DWORD) {
  for (size_t i = 0; i < g_transPending.size(); i++) EnableDwmTransitions(g_transPending[i]);
  g_transPending.clear();
  KillTimer(nullptr, id);
}
static void EnableTransitionsSoon(HWND h) {
  if (!h || !IsWindow(h)) return;
  bool first = g_transPending.empty();
  g_transPending.push_back(h);
  if (first) SetTimer(nullptr, 0x5452, 420, TransRestoreProc);
}

static void SetWebviewBg(ICoreWebView2Controller* ctl, COLORREF c) {
  if (!ctl) return;
  ICoreWebView2Controller2* c2 = nullptr;
  if (FAILED(ctl->QueryInterface(__uuidof(ICoreWebView2Controller2), (void**)&c2)) || !c2) return;
  COREWEBVIEW2_COLOR col = { 255, GetRValue(c), GetGValue(c), GetBValue(c) };   
  c2->put_DefaultBackgroundColor(col);
  c2->Release();
}

// shows straight through - so 'host splash -> page #boot splash' is a pixel-perfect handoff,
// with no popup layer needed over the WebView (and no 200-400 ms frame chase after occlusion).
// another 300 ms and remove the popup => the screen goes directly 'splash -> complete UI' with no blank transition.
static void SetWebviewBgTransparent(ICoreWebView2Controller* ctl) {
  if (!ctl) return;
  ICoreWebView2Controller2* c2 = nullptr;
  if (FAILED(ctl->QueryInterface(__uuidof(ICoreWebView2Controller2), (void**)&c2)) || !c2) return;
  COREWEBVIEW2_COLOR col = { 0, 0, 0, 0 };
  c2->put_DefaultBackgroundColor(col);
  c2->Release();
}

// Remove the top-level popup overlay: the WebView underneath has stayed visible (occlusion disabled) and the first frame is drawn,
static bool GbPageSplashMode() {
  char b[8] = {0};
  return GetEnvironmentVariableA("GB_SPLASH_PAGE", b, sizeof(b)) && b[0] == '1';
}

static void RevealMainPage() {
  if (g_mainPageShown) return;                    
  g_mainPageShown = true;
  if (g_hwnd && IsWindow(g_hwnd)) {
    KillTimer(g_hwnd, kMainTimerRevealSettle);
    KillTimer(g_hwnd, kMainTimerRevealFallback);
  }
  // so this is a direct 'splash -> complete UI' switch with no blank screen in between.
  // With an overlay, prewarming is scheduled by FinishSplashLayer after the fade (moving it to the fade start would compete with DWM
  HideSplashLayer();
  if (g_controller) g_controller->put_IsVisible(TRUE);
  if (g_hwnd && IsWindow(g_hwnd)) InvalidateRect(g_hwnd, nullptr, TRUE);
  // and slow the settings page). Only when there is no overlay (creation failed / diagnostics) schedule it directly here.
  // No multiple logos / black or white screens / blank fill on startup (user request):
  if (!g_splashLayer && g_hwnd && IsWindow(g_hwnd))
    SetTimer(g_hwnd, kMainTimerPrewarmAll, kMainPrewarmDelayMs, nullptr);
}

#ifdef GB_REVIEW_APP
static const wchar_t* kBrandName = GB_BRAND_NAME L" Review";
#else
static const wchar_t* kBrandName = GB_BRAND_NAME;
#endif

static const wchar_t* kBrandNameRv = L"Gomoku Review";

static COLORREF BrandFg() {
  return g_uiDark ? RGB(0x8c, 0xa6, 0xc0) : RGB(0x5b, 0x7a, 0x99);
}

static const wchar_t* BrandFontFace() {
  static const wchar_t* kFaces[] = {L"Source Han Sans SC", L"Source Han Sans CN", L"Noto Sans SC",
                                    L"思源黑体", L"Source Han Sans", L"Microsoft YaHei", L"Segoe UI"};
  static const wchar_t* picked = nullptr;
  if (picked) return picked;
  struct Ctx { const wchar_t* want; bool found; };
  for (const wchar_t* face : kFaces) {
    Ctx ctx{face, false};
    LOGFONTW lf = {};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcscpy_s(lf.lfFaceName, face);
    HDC screen = GetDC(nullptr);
    EnumFontFamiliesExW(screen, &lf,
        [](const LOGFONTW* f, const TEXTMETRICW*, DWORD, LPARAM lp) -> int {
          Ctx* c = (Ctx*)lp;
          if (f && _wcsicmp(f->lfFaceName, c->want) == 0) { c->found = true; return 0; }
          return 1;
        },
        (LPARAM)&ctx, 0);
    ReleaseDC(nullptr, screen);
    if (ctx.found) { picked = face; return picked; }
  }
  picked = L"Segoe UI";
  return picked;
}

static void PaintSplash(HWND h, bool pageShown, const wchar_t* brand) {
  PAINTSTRUCT ps;
  HDC dc = BeginPaint(h, &ps);
  RECT rc;
  GetClientRect(h, &rc);
  HBRUSH br = CreateSolidBrush(g_uiBg);
  FillRect(dc, &rc, br);
  DeleteObject(br);
  if (!pageShown) {
    
    int dpi = GetDeviceCaps(dc, LOGPIXELSY);
    HFONT f = CreateFontW(-MulDiv(22, dpi, 72), 0, 0, 0, FW_SEMIBOLD, TRUE , FALSE, FALSE,
                          ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                          CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, BrandFontFace());
    HGDIOBJ old = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    
    const wchar_t* kAccent = GB_BRAND_ACCENT;
    size_t alen = wcslen(kAccent);
    bool hasAccent = (wcsncmp(brand, kAccent, alen) == 0 && brand[alen] == L' ');
    const wchar_t* rest = hasAccent ? (brand + alen) : brand;   
    SIZE sm = { 0, 0 }, sr = { 0, 0 };
    GetTextExtentPoint32W(dc, kAccent, (int)alen, &sm);
    GetTextExtentPoint32W(dc, rest, (int)wcslen(rest), &sr);
    RECT rc2;
    GetClientRect(h, &rc2);
    
    int totalW = hasAccent ? (sm.cx + sr.cx) : sr.cx;
    int tx = rc2.left + ((rc2.right - rc2.left) - totalW) / 2;
    int ty = rc2.top + ((rc2.bottom - rc2.top) - sr.cy) / 2;
    if (hasAccent) {
      SetTextColor(dc, RGB(0x3d, 0x9b, 0xd6));                 
      TextOutW(dc, tx, ty, kAccent, (int)alen);
    }
    SetTextColor(dc, BrandFg());
    if (hasAccent) tx += sm.cx;   
    TextOutW(dc, tx, ty, rest, (int)wcslen(rest));
    SelectObject(dc, old);
    DeleteObject(f);
  }
  EndPaint(h, &ps);
}

// right after WebView2 creation the window has only DefaultBackgroundColor (the theme color); it needs the render process's
// first frame to have content - that gap is the user's 'blank fill'.
// Use a **top-level popup** (owner = main window) painting the branded splash above the WebView:
// the WebView is visible from creation and composites normally (native occlusion disabled via
// --disable-features=CalculateNativeWinOcclusion); after the page's first frame (painted), wait
// another 300 ms and remove the popup => the screen goes directly 'splash -> complete UI' with no blank transition.
// alpha down to 0 (~230 ms) and only then destroy the window.
static LRESULT CALLBACK SplashLayerProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_CREATE:
      DisableDwmTransitions(h);                   // Fill the theme color ourselves to avoid a flash of the system brush
      return 0;
    case WM_ERASEBKGND:
      return 1;                                  // Paints the same splash as the host window
    case WM_PAINT:
      PaintSplash(h, false, kBrandName);          // Mouse hits pass through to the main window (the overlay only paints)
      return 0;
    case WM_NCHITTEST:
      return HTTRANSPARENT;                       // The overlay is a **top-level popup (owner = main window)**, not a child window - measured: WebView2 content is drawn
    case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_GETDLGCODE:
      return DLGC_STATIC;
    default:
      break;
  }
  return DefWindowProcW(h, m, w, l);
}

// by the DWM compositor directly into the main window's client area and covers any GDI child window; only a top-level window sits above it.
// Inserted after the main window = directly above it (an owner popup does not jump in front of other apps).
static void SplashLayerPlace() {
  if (!g_splashLayer || !IsWindow(g_splashLayer) || !g_hwnd || !IsWindow(g_hwnd)) return;
  RECT cr;
  GetClientRect(g_hwnd, &cr);
  if (cr.right <= 0 || cr.bottom <= 0) return;
  POINT pt = { cr.left, cr.top };
  ClientToScreen(g_hwnd, &pt);
  // WS_EX_NOACTIVATE: no focus steal; WS_EX_TOOLWINDOW: absent from taskbar/Alt+Tab;
  SetWindowPos(g_splashLayer, g_hwnd, pt.x, pt.y, cr.right - cr.left, cr.bottom - cr.top,
               SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void ShowSplashLayer() {
  if (!g_hwnd || !IsWindow(g_hwnd)) return;
  RECT rc;
  GetClientRect(g_hwnd, &rc);
  if (rc.right <= 0 || rc.bottom <= 0) return;
  if (g_splashLayer && IsWindow(g_splashLayer)) {
    SplashLayerPlace();
    InvalidateRect(g_splashLayer, nullptr, FALSE);
    return;
  }
  static bool s_reg = false;
  if (!s_reg) {
    WNDCLASSEXW sc = {};
    sc.cbSize = sizeof(sc);
    sc.lpfnWndProc = SplashLayerProc;
    sc.hInstance = g_hInst;
    sc.lpszClassName = L"GbSplashLayer";
    sc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    sc.hbrBackground = nullptr;
    if (RegisterClassExW(&sc)) s_reg = true;
  }
  POINT pt = { 0, 0 };
  ClientToScreen(g_hwnd, &pt);
  // WS_EX_LAYERED: allows alpha fade on removal (smooth splash-to-first-frame handoff, no blank screen).
  // Mouse passes through via WM_NCHITTEST -> HTTRANSPARENT to the main window (the overlay only paints).
  // Paint immediately, not on the next WM_PAINT
  g_splashLayer = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
                                  L"GbSplashLayer", L"",
                                  WS_POPUP | WS_VISIBLE,
                                  pt.x, pt.y, rc.right, rc.bottom,
                                  g_hwnd, nullptr, g_hInst, nullptr);
  if (!g_splashLayer) { LogMsg("[ui] splash layer create failed"); return; }
  g_splashAlpha = 255;
  SetLayeredWindowAttributes(g_splashLayer, 0, (BYTE)g_splashAlpha, LWA_ALPHA);
  SplashLayerPlace();
  UpdateWindow(g_splashLayer);                     // Periodically confirm during startup that it still sits just above the main window's client area (handles moves/resizes/z-order changes)
  // No blank fill on startup (user request):
  if (g_hwnd && IsWindow(g_hwnd))
    SetTimer(g_hwnd, kMainTimerSplashTop, kMainSplashTopIntervalMs, nullptr);
  LogMsg("[ui] splash layer on (top-level popup above the webview)");
}

// overlay removal is not an immediate DestroyWindow: first stop the 'stick to main window' timer, then let WM_TIMER step
// alpha down to 0 (~230 ms) and only then destroy the window.
// Fade end = main UI fully exposed. Give the compositor another 120 ms, then start settings-window prewarming
// late; removing instantly would show a brief theme-color blank after the branded splash disappears.
// Destroy the overlay only when the fade has finished (alpha=0).
static void HideSplashLayer() {
  if (g_hwnd && IsWindow(g_hwnd)) KillTimer(g_hwnd, kMainTimerSplashTop);
  if (!g_splashLayer || !IsWindow(g_splashLayer)) { g_splashLayer = nullptr; return; }
  if (g_splashAlpha >= 255) g_splashAlpha = 255;
  if (g_hwnd && IsWindow(g_hwnd))
    SetTimer(g_hwnd, kMainTimerSplashFade, kMainSplashFadeStepMs, nullptr);
  LogMsg("[ui] splash layer fading out");
}

// After the splash is removed, re-enable DWM transitions -> maximize/minimize have system animation
static void FinishSplashLayer() {
  if (g_hwnd && IsWindow(g_hwnd)) KillTimer(g_hwnd, kMainTimerSplashFade);
  if (g_splashLayer && IsWindow(g_splashLayer)) DestroyWindow(g_splashLayer);
  g_splashLayer = nullptr;
  g_splashAlpha = 255;
  LogMsg("[ui] splash layer off");
  EnableTransitionsSoon(g_hwnd);   // Fade end = main UI fully exposed. Give the compositor another 120 ms, then start settings-window prewarming
  // back to the original 304x712 before the height increase. Entering Recognition Params leaves only 'params + mini board' (button row / stat bar /
  // Like the settings window: a prewarmed window shown with ShowWindow must not replay DWM's 'grow + semi-transparent' opening animation
  if (g_hwnd && IsWindow(g_hwnd))
    SetTimer(g_hwnd, kMainTimerPrewarmAll, kMainPrewarmDelayMs, nullptr);
}

static const wchar_t* kRvCls = L"GbCalcReview";
static const wchar_t* kRvTitle = L"复盘 · Gomoku Review";

static std::wstring RvWinPosFile() {
  wchar_t tmp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, tmp);
  return Join(std::wstring(tmp), L"GomokuReview.pos");
}
static void PostToRvPage(const std::string& json) {
  if (!g_rvWebview) { g_rvPending = json; return; }
  std::wstring w = Utf8ToWide(json);
  g_rvWebview->PostWebMessageAsJson(w.c_str());
}

static void PostToOwner(HWND owner, const std::string& json) {
  if (owner && owner == g_rvHwnd) PostToRvPage(json); else PostToPage(json);
}
static void LayoutRvWebView() {
  if (!g_rvController || !g_rvHwnd) return;
  RECT r;
  GetClientRect(g_rvHwnd, &r);
  g_rvController->put_Bounds(r);
}
static void SaveRvWinPos() {
  if (!g_rvHwnd || IsIconic(g_rvHwnd)) return;
  WINDOWPLACEMENT wp = {};
  wp.length = sizeof(wp);
  if (!GetWindowPlacement(g_rvHwnd, &wp)) return;
  FILE* f = _wfopen(RvWinPosFile().c_str(), L"wb");
  if (!f) return;
  fwrite(&wp, 1, sizeof(wp), f);
  fclose(f);
}

static bool g_rvWanted = false;      
static bool g_rvShown = false;       
static bool g_rvPageReady = false;   
static const UINT_PTR kRvTimerPrewarm = 2;   

static const UINT kMsgPrewarmRv = WM_APP + 1;

static void SetRvBackground(const std::string& hex) {
  if (!g_rvController || hex.size() < 7 || hex[0] != '#') return;
  ICoreWebView2Controller2* c2 = nullptr;
  if (FAILED(g_rvController->QueryInterface(__uuidof(ICoreWebView2Controller2), (void**)&c2)) || !c2) return;
  unsigned r = 0, g = 0, b = 0;
  if (sscanf(hex.c_str(), "#%2x%2x%2x", &r, &g, &b) == 3) {
    COREWEBVIEW2_COLOR col = { 255, (BYTE)r, (BYTE)g, (BYTE)b };   
    c2->put_DefaultBackgroundColor(col);
    LogMsg("[rv] default background = " + hex);
  }
  c2->Release();
}

static void ShowReviewWindow() {
  if (!g_rvHwnd || g_rvShown) return;
  g_rvShown = true;
  ShowWindow(g_rvHwnd, SW_SHOWNORMAL);
  SetForegroundWindow(g_rvHwnd);
  EnableTransitionsSoon(g_rvHwnd);
  LogMsg("[rv] review window shown");
}

static void RevealRvPage() {
  if (g_rvController) g_rvController->put_IsVisible(TRUE);
  if (g_rvHwnd && IsWindow(g_rvHwnd)) InvalidateRect(g_rvHwnd, nullptr, TRUE);
}

static void ScheduleRvPrewarm(UINT ms) {
  if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kRvTimerPrewarm, ms, nullptr);
}

static LRESULT CALLBACK RvWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_ERASEBKGND:
      return 1;                                  
    case WM_PAINT:
      PaintSplash(h, g_rvPageReady, kBrandNameRv);  
      return 0;
    case WM_SIZE:
      LayoutRvWebView();
      return 0;
    
    case WM_GETMINMAXINFO: {
      MINMAXINFO* mm = (MINMAXINFO*)l;
      
      int mw = GbPx(h, 520), mh = GbPx(h, 620);
      GbClampToWorkArea(h, mw, mh);
      mm->ptMinTrackSize.x = mw;
      mm->ptMinTrackSize.y = mh;
      return 0;
    }
    case WM_CLOSE:
      SaveRvWinPos();
      DestroyWindow(h);
      return 0;
    case WM_DESTROY:
      SaveRvWinPos();
      if (g_rvController) { g_rvController->Release(); g_rvController = nullptr; }
      if (g_rvWebview) { g_rvWebview->Release(); g_rvWebview = nullptr; }
      g_rvHwnd = nullptr;
      g_rvCreating = false;
      g_rvPending.clear();
      g_rvWanted = false;
      g_rvShown = false;
      g_rvPageReady = false;
      LogMsg("[rv] review window destroyed");
      
      PostMessageW(g_hwnd, kMsgPrewarmRv, 0, 0);
      return 0;                          
    default:
      break;
  }
  return DefWindowProcW(h, m, w, l);
}

class RvMsgHandler : public Cb<ICoreWebView2WebMessageReceivedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                   ICoreWebView2WebMessageReceivedEventArgs* e) override {
    LPWSTR raw = nullptr;
    if (FAILED(e->get_WebMessageAsJson(&raw)) || !raw) return S_OK;
    std::string s = WideToUtf8(raw);
    CoTaskMemFree(raw);
    if (s.find("\"ready\"") != std::string::npos) {
      g_rvPageReady = true;
      ApplyDarkTitleBar(g_rvHwnd, g_uiDark);           
      RevealRvPage();                                 
      SetRvBackground(JsonStrAfter(s, "\"bg\":"));     
      if (!g_rvWanted) {
        
        LogMsg("[rv] prewarmed and hidden (page ready, waiting for the user)");
        return S_OK;
      }
      LogMsg("[rv] review page ready");
      if (!g_rvPending.empty()) {
        std::string p = g_rvPending;
        g_rvPending.clear();
        PostToRvPage(p);
      }
      ShowReviewWindow();                              
      return S_OK;
    }
    
    if (s.find("\"reviewAck\"") != std::string::npos) {
      int n = 0;
      size_t p = s.find("\"moves\":");
      if (p != std::string::npos) n = atoi(s.c_str() + p + 8);
      LogMsg("[rv] ack moves=" + std::to_string(n));
      return S_OK;
    }
    if (s.find("\"closeReview\"") != std::string::npos) {
      LogMsg("[rv] page asked to close the review window");
      if (g_rvHwnd) PostMessageW(g_rvHwnd, WM_CLOSE, 0, 0);
      return S_OK;
    }
    if (s.find("\"saveSgf\"") != std::string::npos) {
      SaveSgfFromPage(s, g_rvHwnd);
      return S_OK;
    }
    if (s.find("\"savePng\"") != std::string::npos) {
      SavePngFromPage(s, g_rvHwnd);       
      return S_OK;
    }
    
    if (s.find("\"saveTxt\"") != std::string::npos) {
      TxtSaveResult r = SaveTxtFromPage(s, g_rvHwnd);
      if (r.ok) PostToOwner(g_rvHwnd, "{\"type\":\"histExported\",\"n\":" + std::to_string(r.n) + "}");
      return S_OK;
    }
    if (s.find("\"openTxt\"") != std::string::npos) {
      std::string m = ReadTxtMessage(g_rvHwnd);
      if (!m.empty()) PostToOwner(g_rvHwnd, m);
      return S_OK;
    }
    if (s.find("\"histImported\"") != std::string::npos) {
      LogMsg("[hist] imported (review) n=" + std::to_string(JsonIntAfter(s, "\"n\":")) +
             " fp=" + JsonStrAfter(s, "\"fp\":"));
      return S_OK;
    }
    return S_OK;
  }
};

class RvCtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
    g_rvCreating = false;
    if (FAILED(hr) || !ctl || !g_rvHwnd) {
      LogMsg("[rv] review controller creation failed");
      return S_OK;
    }
    g_rvController = ctl;
    ctl->AddRef();
    ctl->get_CoreWebView2(&g_rvWebview);
    if (!g_rvWebview) return S_OK;
    g_rvWebview->AddRef();
    HardenWebviewSettings(g_rvWebview, "rv");
    
    SetupUiServing(g_rvWebview, "rv");
    EventRegistrationToken tok = {};
    g_rvWebview->add_WebMessageReceived(new RvMsgHandler(), &tok);
    g_rvWebview->Navigate(UiBaseUrl("rv").c_str());
    
    SetWebviewBg(ctl, g_uiBg);
    ctl->put_IsVisible(FALSE);
    LayoutRvWebView();
    LogMsg("[rv] navigated to calc.html?rv=1");
    return S_OK;
  }
};

static void CreateReviewWindow() {
  if (g_rvHwnd || g_rvCreating || !g_env) return;

  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = RvWndProc;
  wc.hInstance = g_hInst;
  wc.lpszClassName = kRvCls;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
  wc.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  wc.hIconSm = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  RegisterClassExW(&wc);

  int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
  int w = GbPx(nullptr, 900), h = GbPx(nullptr, 980);
  bool placed = false;
  {
    FILE* f = _wfopen(RvWinPosFile().c_str(), L"rb");
    if (f) {
      WINDOWPLACEMENT wp = {};
      if (fread(&wp, 1, sizeof(wp), f) == sizeof(wp) && wp.length == sizeof(wp)) {
        RECT r = wp.rcNormalPosition;
        x = r.left; y = r.top;
        w = r.right - r.left; h = r.bottom - r.top;
        placed = true;
      }
      fclose(f);
    }
  }
  RECT work = {0, 0, 0, 0};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  if (!placed) {
    
    RECT mw = {0, 0, 0, 0};
    if (g_hwnd) GetWindowRect(g_hwnd, &mw);
    x = mw.right + 12;
    if (x + w > work.right) x = mw.left - w - 12;
    y = mw.top;
  }
  int maxW = work.right - work.left, maxH = work.bottom - work.top;
  if (w > maxW) w = maxW;
  if (h > maxH) h = maxH;
  if (x < work.left) x = work.left;
  if (y < work.top) y = work.top;
  if (x + w > work.right) x = work.right - w;
  if (y + h > work.bottom) y = work.bottom - h;

  g_rvHwnd = CreateWindowExW(0, kRvCls, kRvTitle,
                             WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             x, y, w, h, nullptr, nullptr, g_hInst, nullptr);
  if (!g_rvHwnd) { LogMsg("[rv] CreateWindowEx failed"); return; }
  g_rvCreating = true;
  g_rvShown = false;
  g_rvPageReady = false;
  // The user closes the detached window -> the main window restores chart/log; on full review exit no message is sent
  DisableDwmTransitions(g_rvHwnd);
  LogMsg("[rv] review window created (independent top-level window)");
  LogMsg("[rv] window kept hidden until the page reports ready (no black flash)");
  g_env->CreateCoreWebView2Controller(g_rvHwnd, new RvCtlHandler());
}

static void PrewarmReviewWindow() {
  if (g_rvHwnd || g_rvCreating || !g_env) return;
  LogMsg("[rv] prewarming the review window (hidden, so the first open is instant)");
  CreateReviewWindow();
}

static void OpenReviewWindow(const std::string& recordJson) {
  std::string rec = recordJson.empty() ? std::string("{\"moves\":[]}") : recordJson;
  LogMsg("[rv] openReview record " + std::to_string(rec.size()) + " bytes");
  std::string msg = "{\"type\":\"reviewData\",\"record\":" + rec + "}";
  g_rvWanted = true;
  if (g_rvHwnd) {                                
    if (IsIconic(g_rvHwnd)) ShowWindow(g_rvHwnd, SW_RESTORE);
    if (g_rvPageReady) PostToRvPage(msg);
    else g_rvPending = msg;                      
    
    ShowReviewWindow();
    
    SetForegroundWindow(g_rvHwnd);
    return;
  }
  g_rvPending = msg;
  if (g_rvCreating || !g_env) {                  
    LogMsg(g_rvCreating ? "[rv] queued (window is being created)"
                        : "[rv] queued (webview2 env not ready)");
    
    if (g_rvHwnd) ShowReviewWindow();
    return;
  }
  CreateReviewWindow();
  if (g_rvHwnd) {
    
    ShowReviewWindow();
  }
}

static std::wstring RvcWinPosFile() {
  wchar_t tmp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, tmp);
  return Join(std::wstring(tmp), L"GomokuReviewChart.pos");
}
static void PostToChartPage(const std::string& json) {
  if (!g_rvcWebview) { g_rvcPending = json; return; }
  std::wstring w = Utf8ToWide(json);
  g_rvcWebview->PostWebMessageAsJson(w.c_str());
}
static void LayoutRvcWebView() {
  if (!g_rvcController || !g_rvcHwnd) return;
  RECT r;
  GetClientRect(g_rvcHwnd, &r);
  g_rvcController->put_Bounds(r);
}
static void SaveRvcWinPos() {
  if (!g_rvcHwnd || IsIconic(g_rvcHwnd)) return;
  WINDOWPLACEMENT wp = {};
  wp.length = sizeof(wp);
  if (!GetWindowPlacement(g_rvcHwnd, &wp)) return;
  FILE* f = _wfopen(RvcWinPosFile().c_str(), L"wb");
  if (!f) return;
  fwrite(&wp, 1, sizeof(wp), f);
  fclose(f);
}
static void ShowChartWindow() {
  if (!g_rvcHwnd) return;
  if (IsIconic(g_rvcHwnd)) ShowWindow(g_rvcHwnd, SW_RESTORE);
  if (!g_rvcShown) {
    g_rvcShown = true;
    ShowWindow(g_rvcHwnd, SW_SHOWNORMAL);
    EnableTransitionsSoon(g_rvcHwnd);
  }
  SetForegroundWindow(g_rvcHwnd);
  LogMsg("[rvc] chart window shown");
}
static void RevealRvcPage() {
  if (g_rvcController) g_rvcController->put_IsVisible(TRUE);
  if (g_rvcHwnd && IsWindow(g_rvcHwnd)) InvalidateRect(g_rvcHwnd, nullptr, TRUE);
}
static LRESULT CALLBACK RvcWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT:
      PaintSplash(h, g_rvcPageReady, GB_BRAND_NAME L" Chart");
      return 0;
    case WM_SIZE:
      LayoutRvcWebView();
      return 0;
    case WM_GETMINMAXINFO: {
      MINMAXINFO* mm = (MINMAXINFO*)l;
      int mw = GbPx(h, 680), mh = GbPx(h, 340);
      GbClampToWorkArea(h, mw, mh);
      mm->ptMinTrackSize.x = mw;
      mm->ptMinTrackSize.y = mh;
      return 0;
    }
    case WM_CLOSE:
      SaveRvcWinPos();
      DestroyWindow(h);
      return 0;
    case WM_DESTROY:
      SaveRvcWinPos();
      if (g_rvcController) { g_rvcController->Release(); g_rvcController = nullptr; }
      if (g_rvcWebview) { g_rvcWebview->Release(); g_rvcWebview = nullptr; }
      g_rvcHwnd = nullptr;
      g_rvcCreating = false;
      g_rvcPageReady = false;
      g_rvcShown = false;
      g_rvcPending.clear();
      LogMsg("[rvc] chart window destroyed");
      // Only show the window after the page is ready, and tell the main window to collapse the chart / log areas
      if (!g_rvcClosingAll && g_hwnd && IsWindow(g_hwnd))
        PostToPage("{\"type\":\"chartClosed\"}");
      g_rvcClosingAll = false;
      return 0;
    default:
      break;
  }
  return DefWindowProcW(h, m, w, l);
}
class RvcMsgHandler : public Cb<ICoreWebView2WebMessageReceivedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                   ICoreWebView2WebMessageReceivedEventArgs* e) override {
    LPWSTR raw = nullptr;
    if (FAILED(e->get_WebMessageAsJson(&raw)) || !raw) return S_OK;
    std::string s = WideToUtf8(raw);
    CoTaskMemFree(raw);
    if (s.find("\"ready\"") != std::string::npos) {
      g_rvcPageReady = true;
      ApplyDarkTitleBar(g_rvcHwnd, g_uiDark);
      SetWindowTextW(g_rvcHwnd, kRvcTitle);
      RevealRvcPage();
      SetRvBackground(JsonStrAfter(s, "\"bg\":"));
      if (!g_rvcPending.empty()) {
        std::string p = g_rvcPending;
        g_rvcPending.clear();
        PostToChartPage(p);
      }
      if (!g_chartSnap.empty()) PostToChartPage(g_chartSnap);
      // Control segment / slider change -> the main review page applies it and sends back a fresh snapshot
      ShowChartWindow();
      if (g_hwnd && IsWindow(g_hwnd)) PostToPage("{\"type\":\"chartReady\"}");
      return S_OK;
    }
    if (s.find("\"chartPin\"") != std::string::npos) {
      bool on = s.find("\"on\":true") != std::string::npos;
      if (g_rvcHwnd)
        SetWindowPos(g_rvcHwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
      return S_OK;
    }
    if (s.find("\"chartCmd\"") != std::string::npos) {
      // Show the splash first so a click gets immediate feedback
      if (g_hwnd && IsWindow(g_hwnd)) PostToPage(s);
      return S_OK;
    }
    if (s.find("\"closeChart\"") != std::string::npos) {
      if (g_rvcHwnd) PostMessageW(g_rvcHwnd, WM_CLOSE, 0, 0);
      return S_OK;
    }
    return S_OK;
  }
};
class RvcCtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
    g_rvcCreating = false;
    if (FAILED(hr) || !ctl || !g_rvcHwnd) {
      LogMsg("[rvc] controller creation failed");
      return S_OK;
    }
    g_rvcController = ctl;
    ctl->AddRef();
    ctl->get_CoreWebView2(&g_rvcWebview);
    if (!g_rvcWebview) return S_OK;
    g_rvcWebview->AddRef();
    HardenWebviewSettings(g_rvcWebview, "rvc");
    SetupUiServing(g_rvcWebview, "rvc");
    EventRegistrationToken tok = {};
    g_rvcWebview->add_WebMessageReceived(new RvcMsgHandler(), &tok);
    g_rvcWebview->Navigate(UiBaseUrl("rvc").c_str());
    SetWebviewBg(ctl, g_uiBg);
    ctl->put_IsVisible(FALSE);
    LayoutRvcWebView();
    LogMsg("[rvc] navigated to calc.html?rvc=1");
    return S_OK;
  }
};
static void CreateChartWindow() {
  if (g_rvcHwnd || g_rvcCreating || !g_env) return;
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = RvcWndProc;
  wc.hInstance = g_hInst;
  wc.lpszClassName = kRvcCls;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
  wc.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  wc.hIconSm = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  RegisterClassExW(&wc);

  int w = GbPx(nullptr, 1120), h = GbPx(nullptr, 540);
  int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
  bool placed = false;
  {
    FILE* f = _wfopen(RvcWinPosFile().c_str(), L"rb");
    if (f) {
      WINDOWPLACEMENT wp = {};
      if (fread(&wp, 1, sizeof(wp), f) == sizeof(wp) && wp.length == sizeof(wp)) {
        RECT r = wp.rcNormalPosition;
        x = r.left; y = r.top;
        w = r.right - r.left; h = r.bottom - r.top;
        placed = true;
      }
      fclose(f);
    }
  }
  RECT work = {0, 0, 0, 0};
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  if (!placed && g_hwnd) {
    RECT mw = {0, 0, 0, 0};
    GetWindowRect(g_hwnd, &mw);
    x = mw.left + GbPx(nullptr, 40);
    y = mw.top + GbPx(nullptr, 120);
  }
  if (w > work.right - work.left) w = work.right - work.left;
  if (h > work.bottom - work.top) h = work.bottom - work.top;
  if (x < work.left) x = work.left;
  if (y < work.top) y = work.top;
  if (x + w > work.right) x = work.right - w;
  if (y + h > work.bottom) y = work.bottom - h;

  g_rvcHwnd = CreateWindowExW(0, kRvcCls, kRvcTitle,
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              x, y, w, h, nullptr, nullptr, g_hInst, nullptr);
  if (!g_rvcHwnd) { LogMsg("[rvc] CreateWindowEx failed"); return; }
  g_rvcCreating = true;
  g_rvcShown = false;
  g_rvcPageReady = false;
  DisableDwmTransitions(g_rvcHwnd);
  ShowChartWindow();  // On the same thread: destroy directly so it disappears together with the main window on exit
  LogMsg("[rvc] chart window created");
  g_env->CreateCoreWebView2Controller(g_rvcHwnd, new RvcCtlHandler());
}
static void OpenChartWindow() {
  if (!g_env) { LogMsg("[rvc] open ignored: webview env not ready"); return; }
  if (g_rvcHwnd) {
    ShowChartWindow();
    if (g_rvcPageReady && !g_chartSnap.empty()) PostToChartPage(g_chartSnap);
    if (g_hwnd && IsWindow(g_hwnd)) PostToPage("{\"type\":\"chartReady\"}");
    return;
  }
  CreateChartWindow();
}
static void CloseChartWindow() {
  if (!g_rvcHwnd) return;
  g_rvcClosingAll = true;
  DestroyWindow(g_rvcHwnd);  // Fill the host-persisted Recognition Params back into the recognition page (the page's own localStorage is unreliable;
}

static const wchar_t* kVisCls = L"GbCalcVis";
static const wchar_t* kVisTitle = L"识图 · Gomoku Vision";

static const wchar_t* kBrandNameVis = L"Gomoku Vision";

static std::wstring VisWinPosFile() {
  wchar_t tmp[MAX_PATH] = { 0 };
  GetTempPathW(MAX_PATH, tmp);
  return Join(std::wstring(tmp), L"GomokuVis.pos");
}
static void PostToVisPage(const std::string& json) {
  if (!g_visWebview) { g_visPending = json; return; }
  std::wstring w = Utf8ToWide(json);
  g_visWebview->PostWebMessageAsJson(w.c_str());
}

static void PostToVisPageSoon(const std::string& json) {
  OutboxPush(g_outboxVis, json);
  if (g_hwnd && IsWindow(g_hwnd)) PostMessageW(g_hwnd, kMsgFlushOutbox, 0, 0);
}
static void LayoutVisWebView() {
  if (!g_visController || !g_visHwnd) return;
  RECT r;
  GetClientRect(g_visHwnd, &r);
  g_visController->put_Bounds(r);
}
static void SaveVisWinPos() {
  if (!g_visHwnd || IsIconic(g_visHwnd)) return;
  WINDOWPLACEMENT wp = {};
  wp.length = sizeof(wp);
  if (!GetWindowPlacement(g_visHwnd, &wp)) return;
  FILE* f = _wfopen(VisWinPosFile().c_str(), L"wb");
  if (!f) return;
  fwrite(&wp, 1, sizeof(wp), f);
  fclose(f);
}
static void ShowVisWindow() {
  if (!g_visHwnd || g_visShown) return;
  g_visShown = true;
  ShowWindow(g_visHwnd, SW_SHOWNORMAL);
  SetForegroundWindow(g_visHwnd);
  EnableTransitionsSoon(g_visHwnd);
  LogMsg("[vis] vision window shown");
}
static void RevealVisPage() {
  if (g_visController) g_visController->put_IsVisible(TRUE);
  if (g_visHwnd && IsWindow(g_visHwnd)) InvalidateRect(g_visHwnd, nullptr, TRUE);
}
static void SetVisBackground(const std::string& hex) {
  if (!g_visController || hex.size() < 7 || hex[0] != '#') return;
  ICoreWebView2Controller2* c2 = nullptr;
  if (FAILED(g_visController->QueryInterface(__uuidof(ICoreWebView2Controller2), (void**)&c2)) || !c2) return;
  unsigned r = 0, g = 0, b = 0;
  if (sscanf(hex.c_str(), "#%2x%2x%2x", &r, &g, &b) == 3) {
    COREWEBVIEW2_COLOR col = { 255, (BYTE)r, (BYTE)g, (BYTE)b };   
    c2->put_DefaultBackgroundColor(col);
    LogMsg("[vis] default background = " + hex);
  }
  c2->Release();
}

static void VselCloseWithVisWindow() {
  if (g_visSelHwnd && IsWindow(g_visSelHwnd)) {
    LogMsg("[vis] vision window gone -> closing the hollow select box");
    PostMessageW(g_visSelHwnd, WM_CLOSE, 0, 0);
  }
}

static LRESULT CALLBACK VisWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT:
      
      PaintSplash(h, g_visPageReady, kBrandNameVis);
      return 0;
    case WM_SIZE:
      LayoutVisWebView();
      return 0;
    case WM_GETMINMAXINFO: {
      MINMAXINFO* mm = (MINMAXINFO*)l;
      
      int mw = GbPx(h, kVisMinCssW), mh = GbPx(h, kVisMinCssH);
      GbClampToWorkArea(h, mw, mh);
      mm->ptMinTrackSize.x = mw;
      mm->ptMinTrackSize.y = mh;
      return 0;
    }
    case WM_CLOSE:
      SaveVisWinPos();
      VselCloseWithVisWindow();
      
      PostToPageSoon("{\"type\":\"visClosed\"}");
      DestroyWindow(h);
      return 0;
    case WM_DESTROY:
      SaveVisWinPos();
      VselCloseWithVisWindow();
      if (g_visController) { g_visController->Release(); g_visController = nullptr; }
      if (g_visWebview) { g_visWebview->Release(); g_visWebview = nullptr; }
      g_visHwnd = nullptr;
      g_visCreating = false;
      g_visPending.clear();
      g_visShown = false;
      g_visPageReady = false;
      LogMsg("[vis] vision window destroyed");
      return 0;                          
    default:
      break;
  }
  return DefWindowProcW(h, m, w, l);
}

class VisMsgHandler : public Cb<ICoreWebView2WebMessageReceivedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                   ICoreWebView2WebMessageReceivedEventArgs* e) override {
    LPWSTR raw = nullptr;
    if (FAILED(e->get_WebMessageAsJson(&raw)) || !raw) return S_OK;
    std::string s = WideToUtf8(raw);
    CoTaskMemFree(raw);
    if (s.find("\"ready\"") != std::string::npos) {
      g_visPageReady = true;
      ApplyDarkTitleBar(g_visHwnd, g_uiDark);
      RevealVisPage();
      SetVisBackground(JsonStrAfter(s, "\"bg\":"));
      LogMsg("[vis] vision page ready");
      if (!g_visPending.empty()) {
        std::string p = g_visPending;
        g_visPending.clear();
        PostToVisPage(p);
      }
      ShowVisWindow();
      // the host is the single authority - same convention as linkRecog).
      // Recognition window 'Recognition Params' sends a message whenever a value changes -
      PostToVisPage("{\"type\":\"visRecog\",\"recog\":" + VisRecogJson() + "}");
      return S_OK;
    }
    
    if (s.find("\"visShot\"") != std::string::npos) {
      PostMessageW(g_hwnd, kMsgVisShot, 0, 0);
      return S_OK;
    }
    
    // the host writes the value into the 'effective params' **and persists it** (single authority: closing and reopening does not
    // revert to defaults, same as linkRecogPreview). The next 'auto-snap board' uses the new thresholds for the vision service.
    // Note this must be checked before "visRecognize": the two message strings cannot contain each other, order is just insurance.
    // Direct settings-page post (called only on the UI thread: in the outbox timer)
    if (s.find("\"visRecogPreview\"") != std::string::npos) {
      int gr = JsonIntAfter(s, "\"gray_offset\":");    if (gr < 0) gr = g_visRcGray.load();
      int bo = JsonIntAfter(s, "\"black_offset\":");   if (bo < 0) bo = g_visRcBlackOff.load();
      int wo = JsonIntAfter(s, "\"white_offset\":");   if (wo < 0) wo = g_visRcWhiteOff.load();
      int bp = JsonIntAfter(s, "\"black_percent\":");  if (bp < 0) bp = g_visRcBlackPct.load();
      int wp = JsonIntAfter(s, "\"white_percent\":");  if (wp < 0) wp = g_visRcWhitePct.load();
      ClampVisRecog(gr, bo, wo, bp, wp);
      g_visRcGray.store(gr);
      g_visRcBlackOff.store(bo);
      g_visRcWhiteOff.store(wo);
      g_visRcBlackPct.store(bp);
      g_visRcWhitePct.store(wp);
      SaveVisRecogPrefs();
      return S_OK;
    }

    if (s.find("\"openImage\"") != std::string::npos) {
      OpenImageFromPage(s);
      return S_OK;
    }
    
    if (s.find("\"visRecognize\"") != std::string::npos) {
      std::thread(RunVisionForVis, s).detach();
      return S_OK;
    }
    
    if (s.find("\"visToTrainer\"") != std::string::npos) {
      std::string payload = JsonSubObject(s, "\"payload\"");
      if (!payload.empty()) {
        PostToPageSoon("{\"type\":\"external\",\"payload\":" + JsonQuote(payload) + "}");
        LogMsg("[vis] forwarded board to the trainer (" + std::to_string(payload.size()) + " bytes)");
      }
      return S_OK;
    }
    
    if (s.find("uiTheme") != std::string::npos) {
      std::string lg = JsonStrAfterDecoded(s, JKey("lang").c_str());
      if (!lg.empty()) g_uiLangEn = (lg.rfind("en", 0) == 0);
      std::string th = JsonStrAfterDecoded(s, JKey("theme").c_str());
      if (th != "light" && th != "dark") th = "dark";
      SaveUiPrefs(s);
      g_uiDark = (th != "light");
      ApplyDarkTitleBar(g_visHwnd, g_uiDark);
      LogMsg("[vis] ui lang -> " + std::string(g_uiLangEn ? "en" : "zh"));
      return S_OK;
    }
    if (s.find("\"closeVis\"") != std::string::npos) {
      LogMsg("[vis] page asked to close the vision window");
      if (g_visHwnd) PostMessageW(g_visHwnd, WM_CLOSE, 0, 0);
      return S_OK;
    }
    return S_OK;
  }
};

class VisCtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
    g_visCreating = false;
    if (FAILED(hr) || !ctl || !g_visHwnd) {
      LogMsg("[vis] vision controller creation failed");
      return S_OK;
    }
    g_visController = ctl;
    ctl->AddRef();
    ctl->get_CoreWebView2(&g_visWebview);
    if (!g_visWebview) return S_OK;
    g_visWebview->AddRef();
    HardenWebviewSettings(g_visWebview, "vis");
    SetupUiServing(g_visWebview, "vis");
    EventRegistrationToken tok = {};
    g_visWebview->add_WebMessageReceived(new VisMsgHandler(), &tok);
    g_visWebview->Navigate(UiBaseUrl("vis").c_str());
    
    SetWebviewBg(ctl, g_uiBg);
    ctl->put_IsVisible(FALSE);
    LayoutVisWebView();
    LogMsg("[vis] navigated to calc.html?vis=1");
    return S_OK;
  }
};

static void CreateVisWindow() {
  if (g_visHwnd || g_visCreating || !g_env) return;

  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = VisWndProc;
  wc.hInstance = g_hInst;
  wc.lpszClassName = kVisCls;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
  wc.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  wc.hIconSm = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  RegisterClassExW(&wc);

  int x = CW_USEDEFAULT, y = CW_USEDEFAULT, w = 1180, h = 820;
  bool placed = false;
  {
    FILE* f = _wfopen(VisWinPosFile().c_str(), L"rb");
    if (f) {
      WINDOWPLACEMENT wp = {};
      if (fread(&wp, 1, sizeof(wp), f) == sizeof(wp) && wp.length == sizeof(wp)) {
        RECT r = wp.rcNormalPosition;
        x = r.left; y = r.top;
        w = r.right - r.left; h = r.bottom - r.top;
        placed = true;
      }
      fclose(f);
    }
  }
  RECT work = { 0, 0, 0, 0 };
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  if (!placed) {
    
    RECT mw = { 0, 0, 0, 0 };
    if (g_hwnd) GetWindowRect(g_hwnd, &mw);
    x = mw.right + 12;
    if (x + w > work.right) x = mw.left - w - 12;
    y = mw.top;
  }
  int maxW = work.right - work.left, maxH = work.bottom - work.top;
  if (w > maxW) w = maxW;
  if (h > maxH) h = maxH;
  if (x < work.left) x = work.left;
  if (y < work.top) y = work.top;
  if (x + w > work.right) x = work.right - w;
  if (y + h > work.bottom) y = work.bottom - h;

  g_visHwnd = CreateWindowExW(0, kVisCls, kVisTitle,
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              x, y, w, h, nullptr, nullptr, g_hInst, nullptr);
  if (!g_visHwnd) { LogMsg("[vis] CreateWindowEx failed"); return; }
  g_visCreating = true;
  g_visShown = false;
  g_visPageReady = false;
  DisableDwmTransitions(g_visHwnd);
  LogMsg("[vis] vision window created (independent top-level window)");
  LogMsg("[vis] window kept hidden until the page reports ready (no black flash)");
  g_env->CreateCoreWebView2Controller(g_visHwnd, new VisCtlHandler());
}

static void OpenVisWindow() {
  LogMsg("[vis] openVis requested");
  PrewarmVisionServiceAsync();   
  if (g_visHwnd) {
    if (IsIconic(g_visHwnd)) ShowWindow(g_visHwnd, SW_RESTORE);
    ShowVisWindow();
    SetForegroundWindow(g_visHwnd);
    return;
  }
  if (g_visCreating || !g_env) {
    LogMsg(g_visCreating ? "[vis] queued (window is being created)"
                         : "[vis] queued (webview2 env not ready)");
    return;
  }
  CreateVisWindow();
  if (g_visHwnd) ShowVisWindow();
}

static const wchar_t* kLinkCls = L"GbCalcLink";
static const wchar_t* kLinkTitle = L"Link";
static const wchar_t* kBrandNameLink = L"Gomoku Link";

static ICoreWebView2Controller* g_linkController = nullptr;
static ICoreWebView2* g_linkWebview = nullptr;
static std::string g_linkPending;
static bool g_linkCreating = false, g_linkShown = false, g_linkPageReady = false;

static std::atomic<bool> g_linkAuto(false);         
static std::atomic<int>  g_linkClicks(1);           

static std::wstring LinkWinPosFile() {
  wchar_t tmp[MAX_PATH] = { 0 };
  GetTempPathW(MAX_PATH, tmp);
  return Join(std::wstring(tmp), L"GomokuLink.pos");
}
static void PostToLinkPage(const std::string& json) {
  if (!g_linkWebview) { g_linkPending = json; return; }
  std::wstring w = Utf8ToWide(json);
  g_linkWebview->PostWebMessageAsJson(w.c_str());
}
static void PostToLinkPageSoon(const std::string& json) {
  OutboxPush(g_outboxLink, json);     
  if (g_hwnd && IsWindow(g_hwnd)) PostMessageW(g_hwnd, kMsgFlushOutbox, 0, 0);
}
// Opening the link window no longer changes the main window (user request):
static void PostToSetPage(const std::string& json) {
  if (!g_setWebview) return;
  std::wstring w = Utf8ToWide(json);
  g_setWebview->PostWebMessageAsJson(w.c_str());
}
static void LayoutLinkWebView() {
  if (!g_linkController || !g_linkHwnd) return;
  RECT r;
  GetClientRect(g_linkHwnd, &r);
  g_linkController->put_Bounds(r);
}
static void SaveLinkWinPos() {
  if (!g_linkHwnd || IsIconic(g_linkHwnd)) return;
  WINDOWPLACEMENT wp = {};
  wp.length = sizeof(wp);
  if (!GetWindowPlacement(g_linkHwnd, &wp)) return;
  FILE* f = _wfopen(LinkWinPosFile().c_str(), L"wb");
  if (!f) return;
  fwrite(&wp, 1, sizeof(wp), f);
  fclose(f);
}
static void ShowLinkWindow() {
  if (!g_linkHwnd || g_linkShown) return;
  g_linkShown = true;
  ShowWindow(g_linkHwnd, SW_SHOWNORMAL);
  SetForegroundWindow(g_linkHwnd);
  EnableTransitionsSoon(g_linkHwnd);
  MarkerRaiseTopmost(g_linkHwnd);      
  LogMsg("[link] link window shown");
}
static void RevealLinkPage() {
  if (g_linkController) g_linkController->put_IsVisible(TRUE);
  if (g_linkHwnd && IsWindow(g_linkHwnd)) InvalidateRect(g_linkHwnd, nullptr, TRUE);
}
static void SetLinkBackground(const std::string& hex) {
  if (!g_linkController || hex.size() < 7 || hex[0] != '#') return;
  ICoreWebView2Controller2* c2 = nullptr;
  if (FAILED(g_linkController->QueryInterface(__uuidof(ICoreWebView2Controller2), (void**)&c2)) || !c2) return;
  unsigned r = 0, g = 0, b = 0;
  if (sscanf(hex.c_str(), "#%2x%2x%2x", &r, &g, &b) == 3) {
    COREWEBVIEW2_COLOR col = { 255, (BYTE)r, (BYTE)g, (BYTE)b };
    c2->put_DefaultBackgroundColor(col);
  }
  c2->Release();
}

// Opening the link window no longer changes the main window (user request):
// the link window opens at its own position/size only.
// Rollback (user: 'board-finding algorithm should follow the version from around 23:00 yesterday'):

static HWND g_fsWnd = nullptr;                 
static RECT g_fsRect = {0, 0, 0, 0};           
static bool g_fsDragging = false;
static POINT g_fsAnchor = {0, 0};
static HWND g_lselWnd = nullptr;               
static RECT g_scanRegion = {0, 0, 0, 0};       
static bool g_lselPinned = false;              
static bool g_lselOk = false;                  

static std::atomic<int> g_linkMissStreak(0);
static bool g_lselGrown = false;               

static std::atomic<bool> g_linkScanRun(false);

static HANDLE g_linkWatchEvt = nullptr;      
static std::atomic<bool> g_linkWatchRun(false);

static std::atomic<bool> g_linkRescanSoon{false};

static DWORD WINAPI LinkFrameWatchProc(LPVOID) {
  const int WH = 96;                        
  unsigned char prev[WH * WH];
  bool havePrev = false;
  RECT cached = {0, 0, 0, 0};               
  HDC screen = nullptr, mem = nullptr;
  HBITMAP bmp = nullptr;
  HGDIOBJ oldBmp = nullptr;
  void* bits = nullptr;

  auto releaseGdi = [&]() {
    if (mem && oldBmp) { SelectObject(mem, oldBmp); oldBmp = nullptr; }
    if (bmp) { DeleteObject(bmp); bmp = nullptr; }
    if (mem) { DeleteDC(mem); mem = nullptr; }
    if (screen) { ReleaseDC(NULL, screen); screen = nullptr; }
    bits = nullptr;
    havePrev = false;
  };
  auto ensureGdi = [&]() -> bool {
    if (mem) return true;
    screen = GetDC(NULL);
    if (!screen) return false;
    mem = CreateCompatibleDC(screen);
    if (!mem) { ReleaseDC(NULL, screen); screen = nullptr; return false; }
    BITMAPINFO bi;
    ZeroMemory(&bi, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = WH;
    bi.bmiHeader.biHeight = -WH;            
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) { releaseGdi(); return false; }
    oldBmp = SelectObject(mem, bmp);
    SetStretchBltMode(mem, COLORONCOLOR);   
    return true;
  };

  LogMsg("[link] frame watcher started (30fps pixel-diff on scan rect; full scan only on change)");

  while (g_running.load()) {
    Sleep(33);                              
    if (!g_linkSession.load() || !g_lselGrown) { havePrev = false; continue; }
    
    RECT b = g_scanRegion;
    if (b.right <= b.left || b.bottom <= b.top) { havePrev = false; continue; }
    int mx = (b.right - b.left) / 20 + 8, my = (b.bottom - b.top) / 20 + 8;
    RECT watch = {b.left - mx, b.top - my, b.right + mx, b.bottom + my};
    if (!havePrev && !EqualRect(&watch, &cached)) { cached = watch; havePrev = false; }

    if (!ensureGdi()) { releaseGdi(); continue; }
    if (!StretchBlt(mem, 0, 0, WH, WH, screen,
                    watch.left, watch.top,
                    watch.right - watch.left, watch.bottom - watch.top,
                    SRCCOPY | CAPTUREBLT)) {
      releaseGdi();                         
      continue;
    }
    
    const unsigned char* p = (const unsigned char*)bits;
    int changed = 0;
    for (int i = 0; i < WH * WH; ++i) {
      const unsigned char* q = p + i * 4;   
      int g = (q[0] * 77 + q[1] * 151 + q[2] * 28) >> 8;
      if (havePrev) {
        int d = g - prev[i];
        if (d < 0) d = -d;
        if (d > 24) ++changed;
      }
      prev[i] = (unsigned char)g;
    }
    havePrev = true;
    
    if (changed >= 12 && g_linkWatchEvt) SetEvent(g_linkWatchEvt);
  }
  releaseGdi();
  return 0;
}

static void StartLinkFrameWatch() {
  if (g_linkWatchRun.exchange(true)) return;
  if (!g_linkWatchEvt) g_linkWatchEvt = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  std::thread(LinkFrameWatchProc, nullptr).detach();
  LogMsg("[link] frame watch thread started");
}
static bool g_linkDropOnce = false;          

static std::vector<std::pair<int,int>> g_lkBalB, g_lkBalW;

static std::vector<int> g_lkBalBSeq, g_lkBalWSeq;
static int  g_linkBoard[15][15] = {{0}};       
static std::atomic<bool> g_lselMarkOnly(false);  
static std::atomic<int>  g_linkFastLeft(0);      
static std::vector<double> g_geoX, g_geoY;     
static double g_geoSpacing = 0;

#define GB_LINK_NO_BOARD_KEY "\x01"
static std::string g_lastBoardKey = GB_LINK_NO_BOARD_KEY;   
static std::mutex g_linkGeoMtx;                

static std::atomic<int> g_linkBestX(-1), g_linkBestY(-1);

static RECT g_tightPendRect = {0, 0, 0, 0};
static int  g_tightPendStreak = 0;

static void LinkParseBest(const std::string& s) {
  int bxx = -1, byy = -1;
  size_t bqp = s.find("\"best\":\"");
  if (bqp != std::string::npos) {
    size_t qq = bqp + 8;
    if (qq < s.size() && s[qq] >= 'a' && s[qq] <= 'o') {
      bxx = s[qq] - 'a';
      int num = 0;
      for (size_t k = qq + 1; k < s.size() && s[k] >= '0' && s[k] <= '9' && num < 100; ++k)
        num = num * 10 + (s[k] - '0');
      if (num >= 1 && num <= 15) byy = 15 - num; else bxx = -1;
    }
  }
  g_linkBestX.store(bxx); g_linkBestY.store(byy);
  if (bxx >= 0) {
    LogMsg("[link] engine best received: " + std::string(1, (char)('a' + bxx)) +
           std::to_string(15 - byy) + " -> recommended dot on immune layer");
    if (g_lselWnd && IsWindow(g_lselWnd))
      PostMessageW(g_lselWnd, kMsgLinkFramePaint, 0, 0);
  }
}

static void ParseBalPairs(const std::string& s, const char* key, std::vector<std::pair<int,int>>& out) {
  out.clear();
  size_t p = s.find(key);
  if (p == std::string::npos) return;
  p = s.find('[', p);
  if (p == std::string::npos) return;
  while (p < s.size()) {
    while (p < s.size() && s[p] != '[') ++p;
    if (p >= s.size()) break;
    size_t e = s.find(']', p);
    if (e == std::string::npos) break;
    int v[2] = {0, 0}; int got = 0; size_t q = p + 1;
    while (q < e && got < 2) {
      while (q < e && (s[q] < '0' || s[q] > '9') && s[q] != '-') ++q;
      if (q >= e) break;
      int sign = 1; if (s[q] == '-') { sign = -1; ++q; }
      int val = 0;
      while (q < e && s[q] >= '0' && s[q] <= '9') { val = val * 10 + (s[q] - '0'); ++q; }
      v[got++] = val * sign;
    }
    if (got == 2 && v[0] >= 0 && v[0] <= 14 && v[1] >= 0 && v[1] <= 14)
      out.push_back({ v[0], v[1] });
    p = e + 1;
  }
}

static bool LinkScreenToGrid(double sx, double sy, int& gx, int& gy) {
  std::vector<double> lx, ly;
  {
    std::lock_guard<std::mutex> lk(g_linkGeoMtx);
    lx = g_geoX; ly = g_geoY;
  }
  if ((int)lx.size() < 15 || (int)ly.size() < 15) return false;
  const double sp = lx[1] - lx[0];
  if (sp < 8) return false;
  int bx = -1, by = -1;
  double bdx = sp * 0.5, bdy = sp * 0.5;
  for (int i = 0; i < 15; ++i) {
    double dx = sx - lx[i]; if (dx < 0) dx = -dx;
    if (dx < bdx) { bdx = dx; bx = i; }
    double dy = sy - ly[i]; if (dy < 0) dy = -dy;
    if (dy < bdy) { bdy = dy; by = i; }
  }
  if (bx < 0 || by < 0) return false;
  gx = bx; gy = by;
  return true;
}

#define LSEL_TITLE_H 44
#define LSEL_BTN_W   78
#define LSEL_BTN2_W  78
#define LSEL_BTN_GAP 8
#define LSEL_EDGE    8

#define LSEL_PUR_R 95     
#define LSEL_PUR_G 138
#define LSEL_PUR_B 244
#define LSEL_TEAL_R 70
#define LSEL_TEAL_G 190
#define LSEL_TEAL_B 175   

static const wchar_t* LselT(const wchar_t* zh, const wchar_t* en) { return g_uiLangEn ? en : zh; }

static void LselOpenAt(int x, int y, int w, int h);   
static void StartLinkFrame();                            
static void StartLinkScanLoop();                      

static HBITMAP g_lselBmp = nullptr;
static int g_lselBmpW = 0, g_lselBmpH = 0;
static BYTE* g_lselBits = nullptr;

static void LselClose() {
  
  if (g_scanRegion.right > g_scanRegion.left || g_scanRegion.bottom > g_scanRegion.top) {
    g_scanRegion = {0, 0, 0, 0};
    LogMsg("[link] frame closed -> region cleared");
  }
  g_linkScanRun.store(false);
  
  if (g_lselWnd && IsWindow(g_lselWnd)) PostMessageW(g_lselWnd, WM_CLOSE, 0, 0);
  g_lselWnd = nullptr;
  g_lselOk = false; g_lselPinned = false; g_lselGrown = false;
  g_geoX.clear(); g_geoY.clear(); g_geoSpacing = 0;
  g_lastBoardKey = GB_LINK_NO_BOARD_KEY;
  g_linkBestX.store(-1); g_linkBestY.store(-1);            
  g_tightPendStreak = 0; g_tightPendRect = {0, 0, 0, 0};
}

static void RestoreLinkScan() {
  if (!g_linkSession.load()) return;
  
  if (g_scanRegion.right <= g_scanRegion.left || g_scanRegion.bottom <= g_scanRegion.top) {
    LogMsg("[link] scan idle (no framed region - waiting for user frame)");
    return;
  }
  g_lselGrown = false;
  g_lastBoardKey = GB_LINK_NO_BOARD_KEY;
  StartLinkScanLoop();
  LogMsg("[link] scan restored (framed region, stone-only)");
}

static void FsPaintLayer(HWND h) {
  int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
  int W = GetSystemMetrics(SM_CXVIRTUALSCREEN), H = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  BITMAPINFO bi = {};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = W; bi.bmiHeader.biHeight = -H;
  bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
  BYTE* bits = nullptr;
  HDC sdc = GetDC(nullptr);
  HBITMAP bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, (void**)&bits, nullptr, 0);
  if (bmp && bits) {
    Gdiplus::Bitmap gb(W, H, W * 4, PixelFormat32bppPARGB, bits);
    Gdiplus::Graphics g(&gb);
    g.Clear(Gdiplus::Color(28, LSEL_PUR_R, LSEL_PUR_G, LSEL_PUR_B));   
    if (g_fsRect.right > g_fsRect.left && g_fsRect.bottom > g_fsRect.top) {
      
      g.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
      Gdiplus::SolidBrush hollow(Gdiplus::Color(0, 0, 0, 0));
      g.FillRectangle(&hollow, (Gdiplus::REAL)(g_fsRect.left - vx), (Gdiplus::REAL)(g_fsRect.top - vy),
                      (Gdiplus::REAL)(g_fsRect.right - g_fsRect.left),
                      (Gdiplus::REAL)(g_fsRect.bottom - g_fsRect.top));
      g.SetCompositingMode(Gdiplus::CompositingModeSourceOver);
      float X0 = (float)(g_fsRect.left - vx), Y0 = (float)(g_fsRect.top - vy);
      float X1 = (float)(g_fsRect.right - vx), Y1 = (float)(g_fsRect.bottom - vy);
      float a = 22.0f;
      if (a > (X1 - X0) / 2.4f) a = (X1 - X0) / 2.4f;
      if (a > (Y1 - Y0) / 2.4f) a = (Y1 - Y0) / 2.4f;
      {   
        Gdiplus::Pen lpen(Gdiplus::Color(225, 47, 216, 255), 2.5f);
        g.DrawLine(&lpen, X0 + a, Y0, X1 - a, Y0);
        g.DrawLine(&lpen, X0 + a, Y1, X1 - a, Y1);
        g.DrawLine(&lpen, X0, Y0 + a, X0, Y1 - a);
        g.DrawLine(&lpen, X1, Y0 + a, X1, Y1 - a);
      }
      {   
        float p[8][4] = {
            {X0, Y0 + a, X0, Y0}, {X0, Y0, X0 + a, Y0},
            {X1 - a, Y0, X1, Y0}, {X1, Y0, X1, Y0 + a},
            {X1, Y1 - a, X1, Y1}, {X1, Y1, X1 - a, Y1},
            {X0 + a, Y1, X0, Y1}, {X0, Y1, X0, Y1 - a},
        };
        for (int pass = 0; pass < 2; ++pass) {
          Gdiplus::Color lc = (pass == 0) ? Gdiplus::Color(92, LSEL_PUR_R, LSEL_PUR_G, LSEL_PUR_B)
                                          : Gdiplus::Color(255, LSEL_PUR_R, LSEL_PUR_G, LSEL_PUR_B);
          float lt = (pass == 0) ? 2.5f * 2.6f : 2.5f;
          Gdiplus::Pen pen(lc, lt);
          pen.SetLineJoin(Gdiplus::LineJoinMiter);
          for (int i = 0; i < 8; ++i) g.DrawLine(&pen, p[i][0], p[i][1], p[i][2], p[i][3]);
        }
      }
    }
    HDC mem = CreateCompatibleDC(sdc);
    HGDIOBJ old = SelectObject(mem, bmp);
    POINT src = {0, 0};
    SIZE sz = {W, H};
    BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(h, sdc, nullptr, &sz, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, old);
    DeleteDC(mem);
  }
  ReleaseDC(nullptr, sdc);
  if (bmp) DeleteObject(bmp);
}

static LRESULT CALLBACK FsProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    
    case WM_WINDOWPOSCHANGING:
      return MarkerOnWndPosChanging(l);
    case WM_PAINT: {
      PAINTSTRUCT ps;
      BeginPaint(h, &ps);
      EndPaint(h, &ps);
      return 0;
    }
    case WM_MOUSEMOVE:
      if (g_fsDragging) {
        POINT pt; GetCursorPos(&pt);
        g_fsRect.left   = (g_fsAnchor.x < pt.x) ? g_fsAnchor.x : pt.x;
        g_fsRect.right  = (g_fsAnchor.x < pt.x) ? pt.x : g_fsAnchor.x;
        g_fsRect.top    = (g_fsAnchor.y < pt.y) ? g_fsAnchor.y : pt.y;
        g_fsRect.bottom = (g_fsAnchor.y < pt.y) ? pt.y : g_fsAnchor.y;
        FsPaintLayer(h);                      
      }
      return 0;
    case WM_LBUTTONDOWN:
      g_fsDragging = true;
      GetCursorPos(&g_fsAnchor);
      g_fsRect = {g_fsAnchor.x, g_fsAnchor.y, g_fsAnchor.x, g_fsAnchor.y};
      SetCapture(h);
      return 0;
    case WM_LBUTTONUP: {
      g_fsDragging = false;
      ReleaseCapture();
      RECT r = g_fsRect;
      HWND me = h;
      DestroyWindow(me);                       
      g_fsWnd = nullptr;
      if (r.right - r.left >= 120 && r.bottom - r.top >= 120) {
        
        LselOpenAt(r.left, r.top - LSEL_TITLE_H, r.right - r.left,
                   (r.bottom - r.top) + LSEL_TITLE_H);
      } else {
        RestoreLinkScan();            
      }
      return 0;
    }
    case WM_KEYDOWN:
      if (w == VK_ESCAPE) { DestroyWindow(h); g_fsWnd = nullptr; RestoreLinkScan(); }
      return 0;
    case WM_DESTROY:
      if (g_fsWnd == h) g_fsWnd = nullptr;
      return 0;
  }
  return DefWindowProcW(h, m, w, l);
}

static void StartFrameSelectFlow() {
  
  LselClose();
  if (g_fsWnd && IsWindow(g_fsWnd)) return;
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = FsProc;
  wc.hInstance = g_hInst;
  wc.lpszClassName = L"GbLinkFsSelect";
  wc.hCursor = LoadCursor(nullptr, IDC_CROSS);
  RegisterClassExW(&wc);
  int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
  int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  g_fsWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW,
                            L"GbLinkFsSelect", nullptr, WS_POPUP,
                            vx, vy, vw, vh, nullptr, nullptr, g_hInst, nullptr);
  if (!g_fsWnd) { LogMsg("[link] fullscreen select window failed"); return; }
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif
  MarkerExcludeFromCapture(g_fsWnd, "link", false);   
  g_fsRect = {0, 0, 0, 0};
  FsPaintLayer(g_fsWnd);                        
  ShowWindow(g_fsWnd, SW_SHOWNORMAL);
  LogMsg("[link] fullscreen rubber-band select started (drag a rect over the board)");
}

enum { LSEL_NONE = 0, LSEL_MOVE = 1, LSEL_L, LSEL_R, LSEL_T, LSEL_B, LSEL_TL, LSEL_TR, LSEL_BL, LSEL_BR,
       LSEL_BTN_REC = 100, LSEL_BTN_AUTO = 101, LSEL_BTN_CLOSE = 102 };
static int  g_lselDragMode = LSEL_NONE;
static POINT g_lselDragPt = {0, 0};
static RECT  g_lselDragRect = {0, 0, 0, 0};
static int   g_lselHoverBtn = 0, g_lselPressBtn = 0;
static RECT  g_lselBtnRec = {0}, g_lselBtnAuto = {0}, g_lselBtnClose = {0};
static bool  g_lselAuto = false;         

static void LselRoundRect(Gdiplus::GraphicsPath& p, float x, float y, float w, float h, float r) {
  if (r > w / 2.0f) r = w / 2.0f;
  if (r > h / 2.0f) r = h / 2.0f;
  p.AddArc(x, y, r * 2, r * 2, 180, 90);
  p.AddArc(x + w - r * 2, y, r * 2, r * 2, 270, 90);
  p.AddArc(x + w - r * 2, y + h - r * 2, r * 2, r * 2, 0, 90);
  p.AddArc(x, y + h - r * 2, r * 2, r * 2, 90, 90);
  p.CloseFigure();
}

static int LselHit(HWND h, int mx, int my) {
  if (g_lselMarkOnly.load()) return LSEL_NONE;   
  RECT rc;
  GetClientRect(h, &rc);
  int W = rc.right - rc.left, H = rc.bottom - rc.top;
  if (my < LSEL_TITLE_H) {
    if (mx >= g_lselBtnRec.left && mx < g_lselBtnRec.right &&
        my >= g_lselBtnRec.top && my < g_lselBtnRec.bottom) return LSEL_BTN_REC;
    if (mx >= g_lselBtnAuto.left && mx < g_lselBtnAuto.right &&
        my >= g_lselBtnAuto.top && my < g_lselBtnAuto.bottom) return LSEL_BTN_AUTO;
    if (mx >= g_lselBtnClose.left && mx < g_lselBtnClose.right &&
        my >= g_lselBtnClose.top && my < g_lselBtnClose.bottom) return LSEL_BTN_CLOSE;
    return LSEL_MOVE;
  }
  const int G = 10;                     
  bool l = mx < G, r = mx >= W - G, t = my < LSEL_TITLE_H + G, b = my >= H - G;
  if (l && t) return LSEL_TL;  if (r && t) return LSEL_TR;
  if (l && b) return LSEL_BL;  if (r && b) return LSEL_BR;
  if (l) return LSEL_L;  if (r) return LSEL_R;
  if (t) return LSEL_T;  if (b) return LSEL_B;
  return LSEL_NONE;
}
static void LselCursor(int hit) {
  static LPWSTR cur = IDC_ARROW;
  LPWSTR want = IDC_ARROW;
  if (hit == LSEL_L || hit == LSEL_R) want = IDC_SIZEWE;
  else if (hit == LSEL_T || hit == LSEL_B) want = IDC_SIZENS;
  else if (hit == LSEL_TL || hit == LSEL_BR) want = IDC_SIZENWSE;
  else if (hit == LSEL_TR || hit == LSEL_BL) want = IDC_SIZENESW;
  else if (hit == LSEL_MOVE) want = IDC_SIZEALL;
  if (cur != want) { SetCursor(LoadCursor(nullptr, want)); cur = want; }
}

static void LselPaint(HWND h) {
  RECT rc;
  GetClientRect(h, &rc);
  int W = rc.right - rc.left, H = rc.bottom - rc.top;
  if (W <= 0 || H <= 0) return;
  if (!g_lselBmp || g_lselBmpW != W || g_lselBmpH != H) {
    if (g_lselBmp) DeleteObject(g_lselBmp);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W; bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    g_lselBmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, (void**)&g_lselBits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    g_lselBmpW = W; g_lselBmpH = H;
  }
  if (!g_lselBmp || !g_lselBits) return;
  Gdiplus::Bitmap gb(W, H, W * 4, PixelFormat32bppPARGB, g_lselBits);
  Gdiplus::Graphics g(&gb);
  g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
  g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
  g.Clear(Gdiplus::Color(0, 0, 0, 0));                     
  
  const Gdiplus::Color main_((BYTE)LSEL_PUR_R, (BYTE)LSEL_PUR_G, (BYTE)LSEL_PUR_B);
  if (!g_lselMarkOnly.load()) {   
  {   
    Gdiplus::SolidBrush tb(Gdiplus::Color(236, main_.GetRed(), main_.GetGreen(), main_.GetBlue()));
    g.FillRectangle(&tb, 0.0f, 0.0f, (Gdiplus::REAL)W, (Gdiplus::REAL)LSEL_TITLE_H);
    Gdiplus::Pen ul(Gdiplus::Color(120, 255, 255, 255), 1.0f);
    g.DrawLine(&ul, 0.0f, (Gdiplus::REAL)LSEL_TITLE_H - 0.5f, (Gdiplus::REAL)W, (Gdiplus::REAL)LSEL_TITLE_H - 0.5f);
  }
  {   
    Gdiplus::FontFamily ff(L"Segoe UI");
    Gdiplus::Font f(&ff, 15.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush b(Gdiplus::Color(255, 255, 255, 255));
    std::wstring t = LselT(L"框选棋盘", L"Frame Board");
    if (g_lselOk) t += LselT(L" · 已锁定（识别成功）", L" · Locked");
    else if (g_scanRegion.right > g_scanRegion.left) t += LselT(L" · 待识别", L" · Pending");
    Gdiplus::StringFormat sf(Gdiplus::StringFormatFlagsNoWrap);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    g.DrawString(t.c_str(), -1, &f, Gdiplus::PointF(12.0f, (Gdiplus::REAL)(LSEL_TITLE_H / 2)), &sf, &b);
  }
  }   
  if (!g_lselMarkOnly.load()) {   
  {   
    
    int bh = LSEL_TITLE_H - 8, by = 4;
    
    int bx3 = W - LSEL_EDGE - LSEL_BTN2_W;
    int bx2 = bx3 - LSEL_BTN_GAP - LSEL_BTN2_W;
    int bx1 = bx2 - LSEL_BTN_GAP - LSEL_BTN2_W;
    g_lselBtnRec   = {bx1, by, bx1 + LSEL_BTN2_W, by + bh};
    g_lselBtnAuto  = {bx2, by, bx2 + LSEL_BTN2_W, by + bh};
    g_lselBtnClose = {bx3, by, bx3 + LSEL_BTN2_W, by + bh};
    std::wstring autoTxt = g_lselAuto ? LselT(L"自动 开", L"Auto") : LselT(L"自动 关", L"Off");
    struct BtnDef { RECT r; int id; int rr, gg, bb; std::wstring t; };
    BtnDef defs[3] = {
      { g_lselBtnRec,   LSEL_BTN_REC,   30, 150, 255, LselT(L"识别", L"Scan") },
      { g_lselBtnAuto,  LSEL_BTN_AUTO,  g_lselAuto ? 72 : 96, g_lselAuto ? 201 : 118,
        g_lselAuto ? 186 : 136, autoTxt },
      { g_lselBtnClose, LSEL_BTN_CLOSE, 214,  96,  96, LselT(L"关闭", L"Close") },
    };
    Gdiplus::FontFamily ff(L"Segoe UI");
    Gdiplus::Font f(&ff, 14.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);   
    Gdiplus::StringFormat sf(Gdiplus::StringFormatFlagsNoWrap);
    sf.SetAlignment(Gdiplus::StringAlignmentCenter);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    for (int i = 0; i < 3; ++i) {
      const BtnDef& d = defs[i];
      bool hov = (g_lselHoverBtn == d.id), prs = (g_lselPressBtn == d.id);
      int r = d.rr, gg = d.gg, bb = d.bb;
      if (d.id == LSEL_BTN_REC) {
        
      } else if (d.id == LSEL_BTN_CLOSE) {
        r = 214; gg = 96; bb = 96;
      }
      if (hov && !prs) { r += 24; gg += 24; bb += 12; }
      if (prs)         { r -= 26; gg -= 26; bb -= 20; }
      if (r < 0) r = 0; if (gg < 0) gg = 0; if (bb < 0) bb = 0;
      if (r > 255) r = 255; if (gg > 255) gg = 255; if (bb > 255) bb = 255;
      
      Gdiplus::GraphicsPath pth;
      LselRoundRect(pth, (float)d.r.left, (float)d.r.top,
                    (float)(d.r.right - d.r.left), (float)(d.r.bottom - d.r.top), 4.0f);
      Gdiplus::SolidBrush fb(Gdiplus::Color(255, (BYTE)r, (BYTE)gg, (BYTE)bb));
      Gdiplus::SolidBrush tb(Gdiplus::Color(255, 255, 255, 255));
      g.FillPath(&fb, &pth);
      g.DrawString(d.t.c_str(), -1, &f,
                   Gdiplus::RectF((Gdiplus::REAL)d.r.left, (Gdiplus::REAL)d.r.top,
                                  (Gdiplus::REAL)(d.r.right - d.r.left),
                                  (Gdiplus::REAL)(d.r.bottom - d.r.top)), &sf, &tb);
    }
  }
  }   
  {   
    
    float top = g_lselMarkOnly.load() ? 2.0f : (float)LSEL_TITLE_H + 2.0f, bot = (float)H - 2.0f;
    float x0 = 3.0f, x1 = (float)W - 3.0f;
    float a = 26.0f;                              
    {
      Gdiplus::Pen lpen(Gdiplus::Color(225, 47, 216, 255), 3.0f);   
      g.DrawLine(&lpen, x0 + a, top, x1 - a, top);
      g.DrawLine(&lpen, x0 + a, bot, x1 - a, bot);
      g.DrawLine(&lpen, x0, top + a, x0, bot - a);
      g.DrawLine(&lpen, x1, top + a, x1, bot - a);
    }
    {
      
      float cr = (float)LSEL_PUR_R;
      float cg = (float)LSEL_PUR_G;
      float cb = (float)LSEL_PUR_B;
      float p[8][4] = {
          {x0, top + a, x0, top}, {x0, top, x0 + a, top},
          {x1 - a, top, x1, top}, {x1, top, x1, top + a},
          {x1, bot - a, x1, bot}, {x1, bot, x1 - a, bot},
          {x0 + a, bot, x0, bot}, {x0, bot, x0, bot - a},
      };
      for (int pass = 0; pass < 2; ++pass) {
        Gdiplus::Color c = (pass == 0) ? Gdiplus::Color(92, (BYTE)cr, (BYTE)cg, (BYTE)cb)
                                       : Gdiplus::Color(255, (BYTE)cr, (BYTE)cg, (BYTE)cb);
        float t = (pass == 0) ? 3.0f * 2.6f : 3.0f;      
        Gdiplus::Pen pen(c, t);
        pen.SetLineJoin(Gdiplus::LineJoinMiter);
        for (int i = 0; i < 8; ++i) g.DrawLine(&pen, p[i][0], p[i][1], p[i][2], p[i][3]);
      }
    }
  }
  {   
    
    if (g_lselOk) {
      RECT wr2;
      GetWindowRect(h, &wr2);
      std::vector<double> lx2, ly2;
      {
        std::lock_guard<std::mutex> lk(g_linkGeoMtx);
        lx2 = g_geoX; ly2 = g_geoY;
      }
      if ((int)lx2.size() == 15 && (int)ly2.size() == 15 && lx2.size() >= 2) {
        const double sp2 = lx2[1] - lx2[0];
        if (sp2 > 8) {
          auto inFrame = [](float x, float y) {
            
            return x >= 2 && y >= (g_lselMarkOnly.load() ? 2.0f : (float)LSEL_TITLE_H + 2);
          };
          
          const int idxs[5][2] = {{3,3},{11,3},{3,11},{11,11},{7,7}};
          const float rr = (float)(sp2 * 0.22);
          for (int i = 0; i < 5; ++i) {
            float x = (float)(lx2[idxs[i][0]] - wr2.left), y = (float)(ly2[idxs[i][1]] - wr2.top);
            if (!inFrame(x, y)) continue;
            Gdiplus::Pen cross(Gdiplus::Color(235, 70, 190, 175), 2.6f);
            g.DrawLine(&cross, x - rr, y, x + rr, y);
            g.DrawLine(&cross, x, y - rr, x, y + rr);
          }
          
          int bx = g_linkBestX.load(), by = g_linkBestY.load();
          if (bx >= 0 && bx < 15 && by >= 0 && by < 15) {
            float x = (float)(lx2[bx] - wr2.left), y = (float)(ly2[by] - wr2.top);
            if (inFrame(x, y)) {
              float br = (float)(sp2 * 0.46);
              Gdiplus::Pen bp(Gdiplus::Color(240, 47, 216, 255), 3.4f);   
              g.DrawEllipse(&bp, x - br, y - br, br * 2, br * 2);
              Gdiplus::Pen bp2(Gdiplus::Color(120, 255, 255, 255), 1.2f); 
              g.DrawEllipse(&bp2, x - br * 0.8f, y - br * 0.8f, br * 1.6f, br * 1.6f);
            }
          }
          
          auto drawBalMk = [&](const std::vector<std::pair<int,int>>& v,
                               const std::vector<int>& seqv,
                               int ringR, int ringG, int ringB, int dotR, int dotG, int dotB) {
            for (size_t mi = 0; mi < v.size(); ++mi) {
              const auto& mk = v[mi];
              if (mk.first < 0 || mk.first > 14 || mk.second < 0 || mk.second > 14) continue;
              float x = (float)(lx2[mk.first] - wr2.left), y = (float)(ly2[mk.second] - wr2.top);
              if (!inFrame(x, y)) continue;
              float br = (float)(sp2 * 0.4);
              Gdiplus::Pen bp(Gdiplus::Color(235, (BYTE)ringR, (BYTE)ringG, (BYTE)ringB), 3.0f);
              g.DrawEllipse(&bp, x - br, y - br, br * 2, br * 2);
              int seq = (mi < seqv.size()) ? seqv[mi] : 0;
              if (seq > 0 && br >= 9.0f) {
                float fsz = sp2 * 0.42f; if (fsz < 10.0f) fsz = 10.0f; if (fsz > 20.0f) fsz = 20.0f;
                Gdiplus::FontFamily ff3(L"Segoe UI");
                Gdiplus::Font f3(&ff3, fsz, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
                if (f3.GetLastStatus() == Gdiplus::Ok) {
                  wchar_t num[8]; swprintf(num, 8, L"%d", seq);
                  Gdiplus::StringFormat sf3(Gdiplus::StringFormatFlagsNoWrap);
                  sf3.SetAlignment(Gdiplus::StringAlignmentCenter);
                  sf3.SetLineAlignment(Gdiplus::StringAlignmentCenter);
                  Gdiplus::SolidBrush halo3(Gdiplus::Color(215, 0, 0, 0));
                  Gdiplus::SolidBrush fg3(Gdiplus::Color(255, 255, 255, 255));
                  Gdiplus::RectF rc3(x - br, y - br, br * 2, br * 2);
                  g.DrawString(num, -1, &f3, Gdiplus::RectF(rc3.X - 1, rc3.Y, rc3.Width, rc3.Height), &sf3, &halo3);
                  g.DrawString(num, -1, &f3, rc3, &sf3, &fg3);
                }
              }
            }
          };
          drawBalMk(g_lkBalB, g_lkBalBSeq, 148, 108, 238, 70, 30, 90);   
          drawBalMk(g_lkBalW, g_lkBalWSeq, 70, 190, 175, 20, 60, 130);   
        }
      }
    }
  }
  if (!g_lselMarkOnly.load()) {   
  {   
    Gdiplus::SolidBrush hb(main_);
    const int hs = 8;
    float pts[4][2] = {
      {1.0f, (float)LSEL_TITLE_H + 1.0f},
      {(float)(W - 1 - hs), (float)LSEL_TITLE_H + 1.0f},
      {1.0f, (float)(H - 1 - hs)},
      {(float)(W - 1 - hs), (float)(H - 1 - hs)},
    };
    for (int i = 0; i < 4; ++i) g.FillRectangle(&hb, pts[i][0], pts[i][1], (float)hs, (float)hs);
  }
  }   
  HDC sdc = GetDC(nullptr);
  HDC mem = CreateCompatibleDC(sdc);
  HGDIOBJ old = SelectObject(mem, g_lselBmp);
  POINT src = {0, 0};
  SIZE sz = {W, H};
  BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
  UpdateLayeredWindow(h, sdc, nullptr, &sz, mem, &src, 0, &bf, ULW_ALPHA);
  SelectObject(mem, old);
  DeleteDC(mem);
  ReleaseDC(nullptr, sdc);
}

static void LselFollowRect(const RECT& tight) {
  if (!(g_lselWnd && IsWindow(g_lselWnd))) return;
  const bool mark = g_lselMarkOnly.load();
  const int wx = tight.left;
  const int wy = mark ? tight.top : (tight.top - LSEL_TITLE_H);
  const int ww = tight.right - tight.left;
  const int wh = (tight.bottom - tight.top) + (mark ? 0 : LSEL_TITLE_H);
  RECT cur;
  if (!GetWindowRect(g_lselWnd, &cur)) return;
  if (labs(cur.left - wx) <= 1 && labs(cur.top - wy) <= 1 &&
      labs((cur.right - cur.left) - ww) <= 1 && labs((cur.bottom - cur.top) - wh) <= 1)
    return;                                       
  SetWindowPos(g_lselWnd, nullptr, wx, wy, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
  PostMessageW(g_lselWnd, kMsgLinkFramePaint, 0, 0);   
}

static void LselSetAutoScanRegion() {
  
  g_scanRegion.left = 0; g_scanRegion.top = 0;
  g_scanRegion.right = 0; g_scanRegion.bottom = 0;
  g_lselGrown = false;
  g_lselOk = false;
  g_lastBoardKey = GB_LINK_NO_BOARD_KEY;
  g_tightPendStreak = 0; g_tightPendRect = {0, 0, 0, 0};   
  {
    std::lock_guard<std::mutex> lk(g_linkGeoMtx);
    g_geoX.clear(); g_geoY.clear(); g_geoSpacing = 0;
  }
}

static void LselApplyRegion(HWND h) {
  RECT wr;
  GetWindowRect(h, &wr);
  int top = wr.top + LSEL_TITLE_H;
  if (wr.right - wr.left < 120 || wr.bottom - top < 120) return;
  // a small frame (< 1/3 screen) almost certainly does not cover the whole board - switch to 'auto find board' so the scan area expands
  // to the full screen and then tightens to +/-0.6 grid (auto stays on; later manual frames use the same path). This was added at 10-12
  // 22:09, part of the 23:00 behavior; this round's change removed it - a regression - now restored as-is.
  // Rollback: when re-framing with 'auto' on, first run a full-screen board find so the frame tightens onto the board,
  {
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if ((wr.right - wr.left) < sw / 3 || (wr.bottom - top) < sh / 3) {
      g_lselAuto = true;
      LselSetAutoScanRegion();
      StartLinkScanLoop();
      PostToLinkPageSoon("{\"type\":\"linkState\",\"frame\":\"pending\"}");
      LogMsg("[link] small frame -> auto board-search (grow to full board)");
      LselPaint(h);
      return;
    }
  }
  g_scanRegion.left = wr.left + 2; g_scanRegion.top = top + 2;      
  g_scanRegion.right = wr.right - 2; g_scanRegion.bottom = wr.bottom - 2;
  g_lselOk = false; g_lselGrown = false;
  g_linkScanRun.store(false);
  
  {
    std::lock_guard<std::mutex> lk(g_linkGeoMtx);
    g_geoX.clear(); g_geoY.clear(); g_geoSpacing = 0;
  }
  g_lastBoardKey = GB_LINK_NO_BOARD_KEY;
  g_tightPendStreak = 0; g_tightPendRect = {0, 0, 0, 0};   
  StartLinkScanLoop();                       
  LogMsg("[link] region set: screen (" + std::to_string(g_scanRegion.left) + "," +
         std::to_string(g_scanRegion.top) + ") " +
         std::to_string(g_scanRegion.right - g_scanRegion.left) + "x" +
         std::to_string(g_scanRegion.bottom - g_scanRegion.top));
  PostToLinkPageSoon("{\"type\":\"linkState\",\"frame\":\"pending\"}");
  LselPaint(h);
}

static LRESULT CALLBACK LselProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
    
    case WM_WINDOWPOSCHANGING:
      return MarkerOnWndPosChanging(lp);
    
    case WM_TIMER:
      MarkerRaiseTopmost(h);
      return 0;
    case WM_NCHITTEST: {
      
      POINT pt; pt.x = GET_X_LPARAM(lp); pt.y = GET_Y_LPARAM(lp);
      POINT cl = pt; ScreenToClient(h, &cl);
      if (LselHit(h, cl.x, cl.y) == LSEL_NONE) return HTTRANSPARENT;
      return HTCLIENT;
    }
    case WM_SETCURSOR:
      if (LOWORD(lp) == HTCLIENT) {
        POINT pt; GetCursorPos(&pt); ScreenToClient(h, &pt);
        LselCursor(LselHit(h, pt.x, pt.y));
        return TRUE;
      }
      break;
    case WM_MOUSEMOVE: {
      int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
      if (g_lselDragMode != LSEL_NONE && g_lselDragMode < LSEL_BTN_REC) {
        POINT pt; GetCursorPos(&pt);
        int dx = pt.x - g_lselDragPt.x, dy = pt.y - g_lselDragPt.y;
        RECT r = g_lselDragRect;
        switch (g_lselDragMode) {
          case LSEL_MOVE: r.left += dx; r.right += dx; r.top += dy; r.bottom += dy; break;
          case LSEL_L: r.left  += dx; break;
          case LSEL_R: r.right += dx; break;
          case LSEL_T: r.top   += dy; break;
          case LSEL_B: r.bottom += dy; break;
          case LSEL_TL: r.left += dx; r.top += dy; break;
          case LSEL_TR: r.right += dx; r.top += dy; break;
          case LSEL_BL: r.left += dx; r.bottom += dy; break;
          case LSEL_BR: r.right += dx; r.bottom += dy; break;
          default: break;
        }
        int minW = 140, minH = LSEL_TITLE_H + 100;
        if (r.right - r.left < minW) {
          if (g_lselDragMode == LSEL_L || g_lselDragMode == LSEL_TL || g_lselDragMode == LSEL_BL)
            r.left = r.right - minW;
          else r.right = r.left + minW;
        }
        if (r.bottom - r.top < minH) {
          if (g_lselDragMode == LSEL_T || g_lselDragMode == LSEL_TL || g_lselDragMode == LSEL_TR)
            r.top = r.bottom - minH;
          else r.bottom = r.top + minH;
        }
        SetWindowPos(h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        
        g_lselOk = false;
        LselPaint(h);
        return 0;
      }
      int hit = LselHit(h, mx, my);
      int hov = (hit >= LSEL_BTN_REC) ? hit : 0;
      if (hov != g_lselHoverBtn) { g_lselHoverBtn = hov; LselPaint(h); }
      LselCursor(hit);
      return 0;
    }
    case WM_LBUTTONDOWN: {
      int hit = LselHit(h, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
      if (hit >= LSEL_BTN_REC) {
        g_lselPressBtn = hit; LselPaint(h);
        SetCapture(h);
        return 0;
      }
      if (g_lselPinned) return 0;              
      if (hit == LSEL_NONE) return 0;
      g_lselDragMode = hit;
      GetCursorPos(&g_lselDragPt);
      GetWindowRect(h, &g_lselDragRect);
      SetCapture(h);
      return 0;
    }
    case WM_LBUTTONUP: {
      if (!GetCapture()) { ReleaseCapture(); return 0; }
      ReleaseCapture();
      if (g_lselPressBtn != LSEL_NONE) {
        int hit = LselHit(h, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        int pressed = g_lselPressBtn;
        g_lselPressBtn = LSEL_NONE;
        if (hit == pressed) {
          if (pressed == LSEL_BTN_REC) LselApplyRegion(h);
          else if (pressed == LSEL_BTN_AUTO) {
            g_lselAuto = !g_lselAuto;      
            LselPaint(h);
            if (g_lselAuto) {
              LselSetAutoScanRegion();
              StartLinkScanLoop();
              LogMsg("[link] auto board-search on (fullscreen)");
            } else {
              
              if (g_scanRegion.right <= g_scanRegion.left ||
                  g_scanRegion.bottom <= g_scanRegion.top) {
                g_linkScanRun.store(false);
                LogMsg("[link] auto board-search off (no region - scan idle)");
              } else {
                StartLinkScanLoop();     
                                         
                LogMsg("[link] auto board-search off (region locked - keep manual scan)");
              }
            }
          }
          else {
            
            LselClose();
            LogMsg("[link] frame closed (fully stopped recognition)");
          }
          return 0;
        }
        LselPaint(h);
        return 0;
      }
      g_lselDragMode = LSEL_NONE;
      
      return 0;
    }
    case WM_KEYDOWN:
      if (wp == VK_ESCAPE) {
        
        LselClose();
        LogMsg("[link] ESC closed frame (fully stopped recognition)");
      }
      return 0;
    case WM_SIZE:
      LselPaint(h);
      return 0;
    case kMsgLinkFramePaint:                
      LselPaint(h);
      return 0;
    case WM_DESTROY:
      KillTimer(h, 9);                          
      if (g_lselWnd == h) g_lselWnd = nullptr;
      if (g_lselBmp) { DeleteObject(g_lselBmp); g_lselBmp = nullptr; }
      g_lselBits = nullptr; g_lselBmpW = 0; g_lselBmpH = 0;
      PostQuitMessage(0);               
      return 0;
  }
  return DefWindowProcW(h, msg, wp, lp);
}

static int g_lselX = 0, g_lselY = 0, g_lselW = 470, g_lselH = 544;

static DWORD WINAPI LselThreadMain(LPVOID) {
  if (g_lselWnd && IsWindow(g_lselWnd)) { LogMsg("[link] frame thread: already open"); return 0; }
  LogMsg("[link] frame thread: registering class...");
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = LselProc;
  wc.hInstance = g_hInst;
  wc.lpszClassName = L"GbLinkSelHost";
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  RegisterClassExW(&wc);
  LogMsg("[link] frame thread: creating window...");
  
  HWND hw = CreateWindowExW(WS_EX_TOPMOST | WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                            L"STATIC", nullptr, WS_POPUP,
                            g_lselX, g_lselY, g_lselW, g_lselH, nullptr, nullptr, g_hInst, nullptr);
  if (!hw) { LogMsg("[link] frame thread: FAILED to create frame window"); return 1; }
  SetWindowLongPtrW(hw, GWLP_WNDPROC, (LONG_PTR)LselProc);   
  g_lselWnd = hw;
  LogMsg("[link] frame thread: window created");
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif
  char sca[4] = {0};
  bool allowSelf = (GetEnvironmentVariableA("GB_ALLOW_SELF_CAPTURE", sca, sizeof(sca)) > 0 && sca[0] == '1');
  MarkerExcludeFromCapture(hw, "link", allowSelf);
  LogMsg("[link] frame thread: affinity set");
  ShowWindow(hw, SW_SHOWNORMAL);
  LogMsg("[link] frame thread: shown");
  GdiplusEnsure();              
  LselPaint(hw);
  
  SetTimer(hw, 9, 1500, nullptr);
  LogMsg("[link] frame thread: painted");
  LogMsg("[link] hollow frame window opened (drag title to move, edges to fine-tune)");
  
  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  if (g_lselWnd == hw) g_lselWnd = nullptr;
  LogMsg("[link] frame thread exited");
  return 0;
}

static void LselOpenAt(int x, int y, int w, int h) {
  g_lselX = x; g_lselY = y; g_lselW = w; g_lselH = h;
  HANDLE t = CreateThread(nullptr, 0, LselThreadMain, nullptr, 0, nullptr);
  if (t) CloseHandle(t);
}

static void StartLinkFrame() {
  if (g_lselWnd && IsWindow(g_lselWnd)) {
    
    if (g_lselMarkOnly.exchange(false)) {
      RECT mr; GetWindowRect(g_lselWnd, &mr);
      SetWindowPos(g_lselWnd, nullptr, mr.left, mr.top - LSEL_TITLE_H,
                   mr.right - mr.left, (mr.bottom - mr.top) + LSEL_TITLE_H,
                   SWP_NOZORDER | SWP_NOACTIVATE);
      PostMessageW(g_lselWnd, kMsgLinkFramePaint, 0, 0);
      LogMsg("[link] frame restored from mark-only");
    } else {
      LogMsg("[link] frame already open, keep");
    }
    return;
  }
  LogMsg("[link] StartLinkFrame: opening hollow frame window...");
  
  int w = 420, h = 420 + LSEL_TITLE_H;           
  int x = 0, y = 0;
  if (g_scanRegion.right > g_scanRegion.left && g_scanRegion.bottom > g_scanRegion.top) {
    x = g_scanRegion.left;
    y = g_scanRegion.top - LSEL_TITLE_H;
    w = g_scanRegion.right - g_scanRegion.left;
    h = (g_scanRegion.bottom - g_scanRegion.top) + LSEL_TITLE_H;
    g_lselOk = true;
  } else {
    MONITORINFO mi = {}; mi.cbSize = sizeof(mi);
    HMONITOR mon = MonitorFromWindow(g_hwnd ? g_hwnd : GetDesktopWindow(),
                                     MONITOR_DEFAULTTOPRIMARY);
    RECT wa = { 0, 0, 1920, 1080 };
    if (GetMonitorInfoW(mon, &mi)) wa = mi.rcWork;
    x = wa.left + (wa.right - wa.left - w) / 2;
    y = wa.top + (wa.bottom - wa.top - h) / 2;
  }
  LselOpenAt(x, y, w, h);
  // instead of scanning the previous stale region. Also part of the 23:00 behavior (added 10-12 22:09).
  // Final convention (user: 'use yesterday's board-finding logic, today's stone-reading logic,
  if (g_lselAuto) {
    LselSetAutoScanRegion();
    StartLinkScanLoop();
    LogMsg("[link] frame reopened with auto on -> fullscreen board-search");
  }
  LogMsg("[link] StartLinkFrame done");
}

static bool LnkNum(const std::string& s, size_t from, size_t limit, double& out) {
  while (from < limit && (s[from] == ' ' || s[from] == ':')) ++from;
  const char* b = s.c_str() + from;
  char* e = nullptr;
  double v = strtod(b, &e);
  if (e == b) return false;
  out = v;
  return true;
}

static std::vector<double> LnkNumArr(const std::string& s, const char* key) {
  std::vector<double> out;
  size_t p = s.find(key);
  if (p == std::string::npos) return out;
  p = s.find('[', p);
  if (p == std::string::npos) return out;
  size_t e = s.find(']', p);
  if (e == std::string::npos) return out;
  size_t i = p + 1;
  while (i < e) {
    double v = 0;
    size_t save = i;
    if (LnkNum(s, i, e, v)) out.push_back(v);
    while (i < e && s[i] != ',') ++i;
    if (i == save) break;
    ++i;
  }
  return out;
}

static int LnkParseStones(const std::string& s, const char* key, int board[15][15], int color) {
  int n = 0;
  size_t p = s.find(key);
  if (p == std::string::npos) return 0;
  p = s.find('[', p);
  if (p == std::string::npos) return 0;
  size_t e = s.find(']', p);
  if (e == std::string::npos) return 0;
  size_t i = p + 1;
  while (i < e) {
    size_t bo = s.find('{', i);
    if (bo == std::string::npos || bo >= e) break;
    size_t bc = s.find('}', bo);
    if (bc == std::string::npos || bc > e) break;
    double x = -1, y = -1;
    size_t xe = s.find("\"x\"", bo);
    size_t ye = s.find("\"y\"", bo);
    if (xe != std::string::npos && xe < bc && LnkNum(s, xe + 3, bc, x) &&
        ye != std::string::npos && ye < bc && LnkNum(s, ye + 3, bc, y)) {
      int ix = (int)llround(x), iy = (int)llround(y);
      if (ix >= 0 && ix < 15 && iy >= 0 && iy < 15) { board[iy][ix] = color; ++n; }
    }
    i = bc + 1;
  }
  return n;
}

static void SaveLinkSnap() {
  static DWORD lastSnapSave = 0;
  DWORD nowMs = GetTickCount();
  if (nowMs - lastSnapSave < 15000) return;
  lastSnapSave = nowMs;
  int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
  int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  RECT rc = { vx, vy, vx + vw, vy + vh };
  std::vector<unsigned char> png = CaptureRectPng(rc);
  if (png.empty()) return;
  wchar_t tmp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, tmp);
  std::wstring fp = Join(tmp, L"gomoku_link_miss_latest.png");
  FILE* f = _wfopen(fp.c_str(), L"wb");
  if (f) { fwrite(png.data(), 1, png.size(), f); fclose(f);
           LogMsg("[link] miss snapshot saved: link_miss_latest.png"); }
}

static void LinkScanTick() {
  
  if (!g_lselAuto && (g_scanRegion.right <= g_scanRegion.left ||
                      g_scanRegion.bottom <= g_scanRegion.top))
    return;
  
  bool fullscreen = (g_scanRegion.right <= g_scanRegion.left ||
                     g_scanRegion.bottom <= g_scanRegion.top);
  
  std::string excl;

  char rb[256];
  std::string body = "{\"size\":15";
  if (!fullscreen) {
    snprintf(rb, sizeof(rb), ",\"region\":[%ld,%ld,%ld,%ld]",
             (long)g_scanRegion.left, (long)g_scanRegion.top,
             (long)(g_scanRegion.right - g_scanRegion.left),
             (long)(g_scanRegion.bottom - g_scanRegion.top));
    body += rb;
    
    std::vector<double> gx, gy; double gsp = 0;
    {
      std::lock_guard<std::mutex> lk(g_linkGeoMtx);
      gx = g_geoX; gy = g_geoY; gsp = g_geoSpacing;
    }
    if (g_lselGrown && (int)gx.size() == 15 && (int)gy.size() == 15 && gsp > 8) {
      std::string gs = ",\"geometry\":{\"x_lines\":[";
      char nb[32];
      for (size_t i = 0; i < gx.size(); ++i) {
        snprintf(nb, sizeof(nb), "%.2f", gx[i]); gs += nb;
        if (i + 1 < gx.size()) gs += ",";
      }
      gs += "],\"y_lines\":[";
      for (size_t i = 0; i < gy.size(); ++i) {
        snprintf(nb, sizeof(nb), "%.2f", gy[i]); gs += nb;
        if (i + 1 < gy.size()) gs += ",";
      }
      snprintf(nb, sizeof(nb), "%.3f", gsp);
      gs += "],\"spacing\":" + std::string(nb) + "}";
      body += gs;
    }
  }
  if (!excl.empty()) body += ",\"exclude\":[" + excl + "]";
  // restore the six recognition parameters'):
  // **location = custom** (findBoardRects + refineGrid; vision sync does not take over Hough board finding, see gbscreen.cpp
  // comment 'location only via custom'); **stone reading = sync algorithm** (readStonesSync / syncCellInfo, from an expert).
  // So here we must send algo=sync + six parameters (the five thresholds plus interval),
  // and vision's ScanDirect() sees useSync != nullptr => uses only sync's black/white stone decision.
  // `reader=` tells us which stone-reading algorithm is actually running -
  {
    char sb[256];
    snprintf(sb, sizeof(sb),
             ",\"algo\":\"sync\",\"recog\":{\"gray_offset\":%d,\"black_offset\":%d,"
             "\"white_offset\":%d,\"black_percent\":%d,\"white_percent\":%d}",
             g_syncGray.load(), g_syncBlackOff.load(), g_syncWhiteOff.load(),
             g_syncBlackPct.load(), g_syncWhitePct.load());
    body += sb;
  }
  body += "}";

  int code = 0;
  std::string resp;
  
  if (VisScanCall(body, resp)) code = 200;
  
  if (code == 200 && resp.size() > 2 && resp[0] == '{')
    PostToLinkPageSoon("{\"type\":\"scan\",\"data\":" + resp + "}");
  else {
    
    static DWORD lastOfflinePost = 0;
    DWORD nowOff = GetTickCount();
    if (nowOff - lastOfflinePost >= 5000) {
      lastOfflinePost = nowOff;
      PostToLinkPageSoon("{\"type\":\"offline\"}");
    }
  }
  
  static DWORD lastScanLog = 0;
  DWORD nowS = GetTickCount();
  if (nowS - lastScanLog >= 2000) {
    lastScanLog = nowS;
    bool foundG = (resp.find("\"found\": true") != std::string::npos) ||
                  (resp.find("\"found\":true") != std::string::npos);
    std::string blkS, whtS;
    size_t pB = resp.find("\"black\"");
    if (pB != std::string::npos) blkS = resp.substr(pB, 80);
    size_t pW = resp.find("\"white\"");
    if (pW != std::string::npos) whtS = resp.substr(pW, 80);
    // the vision sync branch writes diag.sync=true (gbsync.cpp); custom stone reading does not write this key.
    // `read/cells/hit` are measured metrics of change detection (frame fingerprint + per-cell signature cache):
    // hit=1 -> whole frame unchanged, no cell recomputed; cells=cells read/reused; read=stone-reading time in ms.
    // Non-locked scan period is driven by the Recognition Params' Sync Interval (locked branch stays 50 ms)
    const char* reader = (resp.find("\"sync\": true") != std::string::npos ||
                          resp.find("\"sync\":true") != std::string::npos) ? "sync" : "adaptive";
    int rMs = JsonIntAfter(resp, "sync_read_ms");
    int cRead = JsonIntAfter(resp, "sync_cells_read");
    int cReuse = JsonIntAfter(resp, "sync_cells_reused");
    const char* hit = (resp.find("\"sync_frame_hit\": true") != std::string::npos ||
                       resp.find("\"sync_frame_hit\":true") != std::string::npos) ? "1" : "0";
    LogMsg(std::string("[link-scan] code=") + std::to_string(code) + " found=" +
           (foundG ? "true" : "false") + " reader=" + reader +
           " hit=" + hit + " read=" + std::to_string(rMs) + "ms" +
           " cells=" + std::to_string(cRead) + "/" + std::to_string(cRead + (cReuse > 0 ? cReuse : 0)) +
           " resp=" + resp.substr(0, 60) +
           " |B:" + blkS + " |W:" + whtS);
  }
  bool ok = (code == 200 && resp.size() > 2 && resp[0] == '{' &&
             resp.find("\"black\"") != std::string::npos);
  if (!ok) {
    
    EnsureVisionServer();
    static DWORD lastMissLog = 0;
    DWORD nowMs = GetTickCount();
    if (nowMs - lastMissLog > 3000) {       
      lastMissLog = nowMs;
      std::string bodyPrev = resp.substr(0, 160);
      for (auto& ch : bodyPrev) if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
      LogMsg("[link] scan miss: code=" + std::to_string(code) +
             " resp=" + std::to_string((int)resp.size()) +
             " region=" + std::to_string(g_scanRegion.right - g_scanRegion.left) + "x" +
             std::to_string(g_scanRegion.bottom - g_scanRegion.top) +
             " body=" + bodyPrev);
      
      static DWORD lastSnapSave = 0;
      if (nowMs - lastSnapSave > 15000) {
        lastSnapSave = nowMs;
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        RECT rc = { vx, vy, vx + vw, vy + vh };
        std::vector<unsigned char> png = CaptureRectPng(rc);
        if (!png.empty()) {
          wchar_t tmp[MAX_PATH] = {0};
          GetTempPathW(MAX_PATH, tmp);
          std::wstring fp = Join(tmp, L"gomoku_link_miss_latest.png");
          FILE* f = _wfopen(fp.c_str(), L"wb");
          if (f) { fwrite(png.data(), 1, png.size(), f); fclose(f);
                   LogMsg("[link] miss snapshot saved: link_miss_latest.png"); }
        }
      }
    }
  }
  int board[15][15] = {{0}};
  int nb = 0, nw = 0;
  if (ok) {
    nb = LnkParseStones(resp, "\"black\"", board, 1);
    nw = LnkParseStones(resp, "\"white\"", board, 2);
  }
  
  if (ok && nb + nw > 0) {
    int ring = 0, inner = 0;
    for (int yy = 0; yy < 15; ++yy)
      for (int xx = 0; xx < 15; ++xx) {
        if (!board[yy][xx]) continue;
        if (xx == 0 || yy == 0 || xx == 14 || yy == 14) ++ring; else ++inner;
      }
    if (ring >= 12 && inner == 0) {
      static DWORD lastRingLog = 0;
      DWORD nowR = GetTickCount();
      if (nowR - lastRingLog > 8000) {
        lastRingLog = nowR;
        LogMsg("[link] frame discarded (ring ghosts: " + std::to_string(ring) +
               " edge stones, empty inside)");
      }
      ok = false; nb = 0; nw = 0;
      memset(board, 0, sizeof(board));
    }
  }
  
  static int lkSwampStreak = 0;          
  static DWORD lastSwampLog = 0, lastBurstLog = 0;
  if (ok) {
    bool swamp = false;
    size_t swp = resp.find("not_swamped");
    if (swp != std::string::npos) {
      
      size_t tv = resp.find("true", swp);
      size_t fv = resp.find("false", swp);
      swamp = (fv != std::string::npos && (tv == std::string::npos || fv < tv));
    }
    if (swamp) {
      
      bool hasGrid = (LnkNumArr(resp, "\"x_lines\"").size() == 15 &&
                      LnkNumArr(resp, "\"y_lines\"").size() == 15);
      if (hasGrid) {
        
        static int lkSwampCntr = 0;
        static DWORD lastCntrLog = 0;
        if (nb + nw < 9 && lkSwampCntr < 2) {
          ++lkSwampCntr;
          DWORD nowC = GetTickCount();
          if (nowC - lastCntrLog > 5000) {
            lastCntrLog = nowC;
            LogMsg("[link] swamp/parse contradiction (" + std::to_string(nb) + "B " +
                   std::to_string(nw) + "W but not_swamped) -> drop frame, clear geo, full re-read");
          }
          { std::lock_guard<std::mutex> lk(g_linkGeoMtx);
            g_geoX.clear(); g_geoY.clear(); g_geoSpacing = 0; }
          g_linkRescanSoon.store(true);      
          ok = false; nb = 0; nw = 0;
          memset(board, 0, sizeof(board));
        } else {
          if (nb + nw < 9)
            LogMsg("[link] dense board adopted after contradiction streak (grid present, " +
                   std::to_string(nb) + "B " + std::to_string(nw) + "W)");
          lkSwampCntr = 0;
          lkSwampStreak = 0;
          LogMsg("[link] dense board kept (grid present, " + std::to_string(nb) +
                 "B " + std::to_string(nw) + "W)");
        }
      } else {
        DWORD nowS = GetTickCount();
        if (nowS - lastSwampLog > 8000) {
          lastSwampLog = nowS;
          LogMsg("[link] frame discarded (not_swamped no-grid: " + std::to_string(nb) +
                 "B " + std::to_string(nw) + "W)");
        }
        ok = false; nb = 0; nw = 0;
        memset(board, 0, sizeof(board));
        SaveLinkSnap();
      }
    } else if (std::max(nb, nw) > 16 && std::max(nb, nw) > 2 * std::min(nb, nw) + 6) {
      
      if (++lkSwampStreak >= 3) {
        lkSwampStreak = 0;
        if (g_lselAuto && g_lselGrown) {
          LselSetAutoScanRegion();
          PostToLinkPageSoon("{\"type\":\"linkState\",\"frame\":\"pending\"}");
          LogMsg("[link] one-side burst x3 -> unlock & re-search fullscreen (frame manually if persists)");
        }
      }
      DWORD nowB = GetTickCount();
      if (nowB - lastBurstLog > 8000) {
        lastBurstLog = nowB;
        LogMsg("[link] frame discarded (one-side burst B" + std::to_string(nb) +
               " W" + std::to_string(nw) + " - mis-framed region)");
      }
      ok = false; nb = 0; nw = 0;
      memset(board, 0, sizeof(board));
    } else {
      lkSwampStreak = 0;
    }
  }
  
  bool found = ok && ((nb + nw) > 0 ||
                      (LnkNumArr(resp, "\"x_lines\"").size() == 15 &&
                       LnkNumArr(resp, "\"y_lines\"").size() == 15));
  
  if (found) {
    std::vector<double> xs = LnkNumArr(resp, "\"x_lines\"");
    if (xs.empty()) xs = LnkNumArr(resp, "\"xs\"");
    std::vector<double> ys = LnkNumArr(resp, "\"y_lines\"");
    if (ys.empty()) ys = LnkNumArr(resp, "\"ys\"");
    double spacing = 0;
    {
      std::lock_guard<std::mutex> lk(g_linkGeoMtx);
      if ((int)xs.size() == 15 && (int)ys.size() == 15) {
        g_geoX = xs; g_geoY = ys;
        if (xs.size() >= 2) spacing = xs[1] - xs[0];
        g_geoSpacing = spacing;
      }
    }
    if (spacing > 8 && (int)xs.size() == 15 && (int)ys.size() == 15) {
      RECT cand = { (LONG)xs.front(), (LONG)ys.front(),
                    (LONG)xs.back(), (LONG)ys.back() };
      
      const int e = (int)llround(spacing * 0.8);
      RECT tight = { cand.left - e, cand.top - e, cand.right + e, cand.bottom + e };
      if (!g_lselGrown) {
        
        const LONG TOL = 4;
        bool same = (labs(cand.left - g_tightPendRect.left) <= TOL &&
                     labs(cand.top - g_tightPendRect.top) <= TOL &&
                     labs(cand.right - g_tightPendRect.right) <= TOL &&
                     labs(cand.bottom - g_tightPendRect.bottom) <= TOL);
        if (same) ++g_tightPendStreak;
        else { g_tightPendRect = cand; g_tightPendStreak = 1; }
        if (g_tightPendStreak >= 2) {
          
          g_scanRegion = tight;
          g_lselGrown = true;
          LselFollowRect(tight);
          LogMsg("[link] region tightened to grid +/-0.6 cell and locked (" +
                 std::to_string(tight.right - tight.left) + "x" +
                 std::to_string(tight.bottom - tight.top) + ")");
        }
        
      } else if (g_lselAuto) {
        
        bool same = (labs(cand.left   - g_tightPendRect.left)   <= 4 &&
                     labs(cand.top    - g_tightPendRect.top)    <= 4 &&
                     labs(cand.right  - g_tightPendRect.right)  <= 4 &&
                     labs(cand.bottom - g_tightPendRect.bottom) <= 4);
        if (same) ++g_tightPendStreak;
        else { g_tightPendRect = cand; g_tightPendStreak = 1; }
        g_scanRegion = tight;                 
        if (g_tightPendStreak >= 2) LselFollowRect(tight);   
      }
    }
  }
  
  bool vis = found || (g_lselGrown && g_lselOk);
  
  if (found) g_linkMissStreak.store(0); else g_linkMissStreak.fetch_add(1);
  if (g_lselWnd && IsWindow(g_lselWnd) && g_lselOk != vis) {
    g_lselOk = vis;
    PostMessageW(g_lselWnd, kMsgLinkFramePaint, 0, 0);
  } else {
    g_lselOk = vis;
  }
  if (!found) {
    if (g_lselAuto) {                 
      
      static int autoMiss = 0;
      if (++autoMiss >= 4) {
        autoMiss = 0;
        if (g_lselGrown) {
          LselSetAutoScanRegion();
          LogMsg("[link] auto: no board, re-search fullscreen");
        }
      }
    }
    
    return;
  }
  if (g_lselAuto) { static int autoMiss = 0; autoMiss = 0; (void)autoMiss; }
  
  char key[225 + 2 * 225 + 1];        
  int w = 0;
  for (int y = 0; y < 15; ++y)
    for (int x = 0; x < 15; ++x)
      if (board[y][x] && w < 225) key[w++] = (char)('0' + board[y][x] * 3 + x % 3);
  key[w] = 0;
  for (int y = 0; y < 15; ++y)
    for (int x = 0; x < 15; ++x)
      if (board[y][x] && w < 675) { key[w++] = (char)('a' + y); key[w++] = (char)('A' + x); }
  key[w] = 0;
  if (key == g_lastBoardKey) return;
  
  if (!g_lselGrown) { g_linkRescanSoon.store(true); return; }
  
  g_linkFastLeft.store(3);          
  g_lastBoardKey = key;
  memcpy(g_linkBoard, board, sizeof(board));
  
  {
    std::string bl, wh;
    for (int y = 0; y < 15; ++y)
      for (int x = 0; x < 15; ++x) {
        if (g_linkBoard[y][x] == 1) { char b[32]; snprintf(b, 32, "[%d,%d],", x, y); bl += b; }
        else if (g_linkBoard[y][x] == 2) { char b[32]; snprintf(b, 32, "[%d,%d],", x, y); wh += b; }
      }
    if (!bl.empty()) bl.pop_back();
    if (!wh.empty()) wh.pop_back();
    PostToLinkPageSoon("{\"type\":\"linkBoard\",\"black\":[" + bl + "],\"white\":[" + wh +
                       "],\"b\":" + std::to_string(nb) + ",\"w\":" + std::to_string(nw) + "}");
  }
  
  {
    std::string bl, wh;
    for (int y = 0; y < 15; ++y)
      for (int x = 0; x < 15; ++x) {
        if (g_linkBoard[y][x] == 1) { char b[32]; snprintf(b, 32, "{\"x\":%d,\"y\":%d},", x, y); bl += b; }
        else if (g_linkBoard[y][x] == 2) { char b[32]; snprintf(b, 32, "{\"x\":%d,\"y\":%d},", x, y); wh += b; }
      }
    if (!bl.empty()) bl.pop_back();
    if (!wh.empty()) wh.pop_back();
    std::string payload = "{\"black\":[" + bl + "],\"white\":[" + wh + "]}";
    
    PostToPageSoon("{\"type\":\"linkPos\",\"payload\":" + JsonQuote(payload) + "}");
    LogMsg("[link] projected to trainer: B" + std::to_string(nb) + " W" + std::to_string(nw));
  }
}

static void StartLinkScanLoop() {
  if (g_linkScanRun.exchange(true)) return;         
  StartLinkFrameWatch();                            
  std::thread([] {
    LogMsg("[link] scan loop started (locked 50ms rhythm + adaptive 100/150/200/1000ms)");
    while (g_linkScanRun.load() && g_linkSession.load()) {
      ULONGLONG t0 = GetTickCount64();
      LinkScanTick();
      ULONGLONG el = GetTickCount64() - t0;
      
      if (g_lselGrown && g_lselOk) {
        
        int fl = g_linkFastLeft.load();
        if (g_linkRescanSoon.exchange(false) || fl > 0) {
          if (fl > 0) g_linkFastLeft.store(fl - 1);
          
          Sleep(100);
        } else {
          // Fixed 50ms locked rhythm instead of the frame watch event: a
          // steady poll keeps per-tick latency uniform and engine load flat
          // (stone-change capture target ~50ms; the 10-04 vision DLL still
          // needs its ~65ms full recognition per tick, which is the floor).
          int remain = 50 - (int)el;
          if (remain < 10) remain = 10;
          Sleep(remain);
        }
      } else {
        int period = 1000;
        int fl = g_linkFastLeft.load();
        if (fl > 0) { period = 100; g_linkFastLeft.store(fl - 1); }
        
        else if (!g_lselAuto &&
                 (g_scanRegion.right > g_scanRegion.left &&
                  g_scanRegion.bottom > g_scanRegion.top))
          period = g_syncInterval.load();   // WebView2's TryGetWebMessageAsString only succeeds for messages sent as **strings** (the page must postMessage(JSON.stringify(o))).
        
        else if (g_linkMissStreak.load() >= 3) period = 1000;
        
        else if (g_lselAuto) period = 150;
        else period = 1000;
        int slp = period - (int)el;
        if (slp < 40) slp = 40;
        Sleep(slp);
      }
    }
    g_linkScanRun.store(false);      
                                     
    LogMsg("[link] scan loop stopped");
  }).detach();
}

static std::atomic<bool> g_adBusyLink(false);

static std::atomic<int> g_adPipePref(0);

static std::string LnkWinDesc(HWND h) {
  if (!h) return "none";
  wchar_t cls[96] = {0};
  GetClassNameW(h, cls, 96);
  DWORD pid = 0;
  GetWindowThreadProcessId(h, &pid);
  char buf[192];
  snprintf(buf, sizeof(buf), "class=%s pid=%lu", WideToUtf8(cls).c_str(),
           (unsigned long)pid);
  return std::string(buf);
}

static HWND LnkTargetWindowAt(POINT pt) {
  const DWORD me = GetCurrentProcessId();
  for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
    if (!IsWindowVisible(h) || IsIconic(h)) continue;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TRANSPARENT) continue;              
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == me) continue;                           
    RECT wr;
    if (!GetWindowRect(h, &wr)) continue;
    if (pt.x < wr.left || pt.x >= wr.right || pt.y < wr.top || pt.y >= wr.bottom) continue;
    return h;
  }
  return nullptr;
}

static void LnkSetOverlaysClickThrough(bool on) {
  HWND wins[3] = { g_lselWnd, g_fsWnd, g_visSelHwnd };
  for (int i = 0; i < 3; ++i) {
    HWND h = wins[i];
    if (!h || !IsWindow(h)) continue;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    LONG nx = on ? (ex | WS_EX_TRANSPARENT) : (ex & ~WS_EX_TRANSPARENT);
    if (nx != ex) {
      SetWindowLongW(h, GWL_EXSTYLE, nx);
      if (!on) PostMessageW(h, kMsgLinkFramePaint, 0, 0);   
    }
  }
}

struct LnkMouseShield {
  bool armed;
  explicit LnkMouseShield(bool enable) : armed(enable) {
    
    if (armed) { LnkSetOverlaysClickThrough(true); Sleep(20); }   
  }
  ~LnkMouseShield() { if (armed) LnkSetOverlaysClickThrough(false); }
};

static void MarkerRaiseAll() {
  MarkerRaiseTopmost(g_lselWnd);
  MarkerRaiseTopmost(g_fsWnd);
  MarkerRaiseTopmost(g_visSelHwnd);
  MarkerRaiseTopmost(g_linkHwnd);      
}

static void LnkActivateTarget(HWND target) {
  if (!target || !IsWindow(target)) return;
  HWND fg = GetForegroundWindow();
  if (fg == target) return;
  if (IsIconic(target)) ShowWindow(target, SW_RESTORE);   
  
  DWORD curTid = GetCurrentThreadId();
  DWORD fgTid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
  bool attached = false;
  if (fgTid && fgTid != curTid) {
    attached = (AttachThreadInput(curTid, fgTid, TRUE) != FALSE);
  }
  SetForegroundWindow(target);
  if (attached) AttachThreadInput(curTid, fgTid, FALSE);
  
  Sleep(45);                                              
  
  MarkerRaiseAll();
  LogMsg("[link] activate target " + LnkWinDesc(target) +
         " fg_now=" + LnkWinDesc(GetForegroundWindow()));
}

static int LnkGlideSteps(int dist) {
  int s = dist / 12;
  if (s < 8) s = 8;        
  if (s > 40) s = 40;      
  return s;
}

static void LnkGlideCursor(int x, int y) {
  POINT cur = { 0, 0 };
  if (!GetCursorPos(&cur)) { SetCursorPos(x, y); return; }
  int dx = x - cur.x, dy = y - cur.y;
  int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
  if (adx <= 1 && ady <= 1) { SetCursorPos(x, y); return; }
  int steps = LnkGlideSteps(adx + ady);
  
  timeBeginPeriod(1);
  for (int i = 1; i <= steps; ++i) {
    double t = (double)i / (double)steps;
    double e = t * t * (3.0 - 2.0 * t);                 
    SetCursorPos(cur.x + (int)llround(dx * e), cur.y + (int)llround(dy * e));
    Sleep(4);                                           
  }
  timeEndPeriod(1);
  SetCursorPos(x, y);                                   
}

static void LnkDropPost(HWND target, int sx, int sy, int count) {
  POINT cp = { sx, sy };
  if (!ScreenToClient(target, &cp)) { cp.x = sx; cp.y = sy; }
  LPARAM lp = MAKELPARAM((SHORT)cp.x, (SHORT)cp.y);
  PostMessageW(target, WM_MOUSEMOVE, 0, lp);
  for (int i = 0; i < count; ++i) {
    PostMessageW(target, WM_LBUTTONDOWN, MK_LBUTTON, lp);
    PostMessageW(target, WM_LBUTTONUP, 0, lp);
    if (i < count - 1) Sleep(120);
  }
}
static void LnkDropSendInput(int x, int y, int count) {
  POINT old = { 0, 0 };
  GetCursorPos(&old);
  
  int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
  int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  int w1 = (vw > 1) ? vw - 1 : 1, h1 = (vh > 1) ? vh - 1 : 1;
  auto nx = [vx, w1](int v) -> DWORD { return (DWORD)llround((double)(v - vx) * 65535.0 / (double)w1); };
  auto ny = [vy, h1](int v) -> DWORD { return (DWORD)llround((double)(v - vy) * 65535.0 / (double)h1); };
  
  for (int i = 0; i < count; ++i) {
    INPUT mv = {}; mv.type = INPUT_MOUSE;
    mv.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
    mv.mi.dx = nx(x); mv.mi.dy = ny(y);
    SendInput(1, &mv, sizeof(mv));
    Sleep(12);                          
    INPUT dn = {}; dn.type = INPUT_MOUSE; dn.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    SendInput(1, &dn, sizeof(dn));
    Sleep(16);                          
    INPUT up = {}; up.type = INPUT_MOUSE; up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(1, &up, sizeof(up));
    if (i < count - 1) Sleep(120);
  }
  INPUT back = {}; back.type = INPUT_MOUSE;
  back.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE;
  back.mi.dx = nx(old.x); back.mi.dy = ny(old.y);
  SendInput(1, &back, sizeof(back));
}
static void LnkDropReal(int x, int y, int count) {
  
  LnkGlideCursor(x, y);
  for (int i = 0; i < count; ++i) {
    SetCursorPos(x, y);                 
    Sleep(20);                          
    mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
    Sleep(26);                          
    mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);
    if (i < count - 1) Sleep(140);
  }
}

static void LnkRunDropPipelines(int x, int y, int count, bool force, bool real,
                                const char* tag) {
  POINT pt = { x, y };
  HWND target = LnkTargetWindowAt(pt);          
  HWND hit0 = WindowFromPoint(pt);              
  const int pref = g_adPipePref.load();
  
  const bool useReal = real;
  const int  prefEff = (pref == 3) ? 2 : pref;
  const bool useSi   = !useReal && (force || prefEff == 2);
  const bool usePost = !useReal && !useSi && target != nullptr;
  const char* pipe = useReal ? "real" : (useSi ? "sendinput" : (usePost ? "post" : "sendinput"));
  std::string tgt = "-";
  
  const bool coveredByUs = (target != nullptr && hit0 != nullptr && hit0 != target);
  const bool needShield = !usePost && coveredByUs;
  LnkMouseShield shield(needShield);
  HWND hit1 = needShield ? WindowFromPoint(pt) : hit0;   
  
  if (!usePost && GetForegroundWindow() != target) LnkActivateTarget(target);
  LogMsg(std::string("[") + tag + "] drop probe (" + std::to_string(x) + "," +
         std::to_string(y) + ") target=" + LnkWinDesc(target) +
         " hit_plain=" + LnkWinDesc(hit0) + " hit_shielded=" + LnkWinDesc(hit1));
  if (useReal) {
    LnkDropReal(x, y, count);
  } else if (useSi) {
    LnkDropSendInput(x, y, count);
  } else if (usePost) {
    
    LnkDropPost(target, x, y, count);
    tgt = LnkWinDesc(target);
  } else {
    LnkDropSendInput(x, y, count);              
  }
  LogMsg(std::string("[") + tag + "] autodrop done pipeline=" + pipe + " (" +
         std::to_string(x) + "," + std::to_string(y) + ") x" + std::to_string(count) +
         " target=" + tgt);
  PostToLinkPageSoon("{\"type\":\"autodropDone\",\"pipeline\":\"" + std::string(pipe) +
                     "\",\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(y) +
                     ",\"count\":" + std::to_string(count) + "}");
}

static void LinkAutoDropAtXY(int x, int y, int count, bool force, bool real) {
  if (g_adBusyLink.exchange(true)) return;      
  std::thread([x, y, count, force, real] {
    
    LnkRunDropPipelines(x, y, count, force, real, "link-bridge");
    g_adBusyLink = false;
  }).detach();
}

static void LinkAutoDropAt(int cx, int cy, bool force, bool real) {
  if (!g_linkAuto.load() && !force) { LogMsg("[link] auto-drop off -> dropped"); return; }
  
  if (g_linkDropOnce) { g_linkDropOnce = false; g_linkAuto.store(false); }
  double sx = -1, sy = -1;
  {
    std::lock_guard<std::mutex> lk(g_linkGeoMtx);
    if ((int)g_geoX.size() == 15 && (int)g_geoY.size() == 15 &&
        cx >= 0 && cx < 15 && cy >= 0 && cy < 15) {
      sx = g_geoX[cx]; sy = g_geoY[cy];
    }
  }
  if (sx < 0) { LogMsg("[link] no locked geometry -> drop lost"); return; }
  int x = (int)llround(sx), y = (int)llround(sy), count = g_linkClicks.load();
  if (count < 1) count = 1;
  if (g_adBusyLink.exchange(true)) return;
  std::thread([x, y, count, force, real] {
    
    LnkRunDropPipelines(x, y, count, force, real, "link");
    g_adBusyLink = false;
  }).detach();
}

static LRESULT CALLBACK LinkWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT:
      PaintSplash(h, g_linkPageReady, kBrandNameLink);
      return 0;
    
    case WM_WINDOWPOSCHANGING:
      return MarkerOnWndPosChanging(l);
    case WM_SIZE:
      LayoutLinkWebView();
      return 0;
    
    case WM_CLOSE:
      SaveLinkWinPos();
      DestroyWindow(h);
      return 0;
    case WM_DESTROY:
      SaveLinkWinPos();
      LselClose();                              
      if (g_linkSession.exchange(false)) {
        PostToPageSoon("{\"type\":\"linkOn\",\"on\":false}");
        
        PostToPageSoon("{\"type\":\"linkClosed\"}");
      }
      
      if (g_linkController) { g_linkController->Release(); g_linkController = nullptr; }
      if (g_linkWebview) { g_linkWebview->Release(); g_linkWebview = nullptr; }
      g_linkHwnd = nullptr;
      g_linkCreating = false;
      g_linkPending.clear();
      g_linkShown = false;
      g_linkPageReady = false;
      LogMsg("[link] link window destroyed");
      return 0;
    default:
      break;
  }
  return DefWindowProcW(h, m, w, l);
}

class LinkMsgHandler : public Cb<ICoreWebView2WebMessageReceivedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                   ICoreWebView2WebMessageReceivedEventArgs* e) override {
    LPWSTR raw = nullptr;
    if (FAILED(e->get_WebMessageAsJson(&raw)) || !raw) return S_OK;
    std::string s = WideToUtf8(raw);
    CoTaskMemFree(raw);

    // (4.47) the link page posts settingsPatch as well: relay it to EVERY window like the
    // settings window's own patches (main / link echo / review / vision / settings)
    if (s.find("\"settingsPatch\"") != std::string::npos) {
      std::string patch = JsonStrAfterDecoded(s, "\"patch\":");
      if (!patch.empty()) {
        std::string msg = "{\"type\":\"setSync\",\"patch\":" + patch + "}";
        PostToPageSoon(msg);
        PostToLinkPageSoon(msg);
        PostToRvPageSoon(msg);
        PostToVisPageSoon(msg);
        if (g_setWebview) g_setWebview->PostWebMessageAsJson(Utf8ToWide(msg).c_str());
      }
      return S_OK;
    }

    {
      LPWSTR raw2 = nullptr;
      if (SUCCEEDED(e->TryGetWebMessageAsString(&raw2)) && raw2) {
        std::string t = WideToUtf8(raw2);
        CoTaskMemFree(raw2);
        // If the page posts an object (postMessage({...})), this gets an empty string => the whole { } branch below is skipped
        // => the message is **silently dropped**. Measured incident: bridge.js's bridgeDiag was dropped this way,
        // so none of the 15 diagnostic points such as LINK_EVAL_FAIL reached the log.
        // Fallback: when t is empty use the AsJson form (s) - in that case it is exactly clean JSON object text.
        //   LINK_ACK_TIMEOUT / LINK_ENG_STATUS / LINK_BOOT_GUARD / LINK_TT_RESET /
        // Engine channel: ask/stop/caps/config are forwarded verbatim to the host engine layer (acks/ticks are pushed back to the link page)
        // Fill the host-persisted Recognition Params back into the link page overlay (page localStorage unreliable)
        if (t.empty() && !s.empty() && s[0] == '{') t = s;
        if (!t.empty() && t[0] == '{') {
          
          if (t.find("\"type\":\"autodrop\"") != std::string::npos) {
            if (t.find("\"on\":true") != std::string::npos) {
              int ax = JsonIntAfter(t, "\"x\":"), ay = JsonIntAfter(t, "\"y\":");
              int ac = JsonIntAfter(t, "\"count\":"); if (ac < 1) ac = 1;
              bool af = t.find("\"force\":true") != std::string::npos;
              
              bool ar = t.find("\"real\":true") != std::string::npos;
              LogMsg("[link-bridge] autodrop req (" + std::to_string(ax) + "," +
                     std::to_string(ay) + ") x" + std::to_string(ac) +
                     (ar ? " [real]" : (af ? " [force]" : "")));
              
              LinkAutoDropAtXY(ax, ay, ac, af, ar);
            }
            return S_OK;
          }
          
          // The 'Load' drawer the user asked for: fill the whole host-persisted save-list package back.
          if (t.find("\"engine\"") != std::string::npos && t.find("\"op\":") != std::string::npos) {
            std::string op = JsonStrAfter(t, "\"op\":");
            int id = JsonIntAfter(t, "\"id\":");
            eng::HandleOp(op, id, t, true);
            return S_OK;
          }

          if (t.find("\"type\":\"adPipeOk\"") != std::string::npos) {
            int id = 0;
            if (t.find("\"pipe\":\"sendinput\"") != std::string::npos) id = 2;
            else if (t.find("\"pipe\":\"real\"") != std::string::npos) id = 3;
            else if (t.find("\"pipe\":\"post\"") != std::string::npos) id = 1;
            if (id) {
              int was = g_adPipePref.exchange(id);
              if (was != id)
                LogMsg("[link-bridge] autodrop pipeline pinned -> " +
                       std::string(id == 1 ? "post" : (id == 2 ? "sendinput" : "real")));
            }
            return S_OK;
          }
          
          if (t.find("\"type\":\"ensureDeps\"") != std::string::npos) {
            LogMsg("[link-bridge] ensureDeps ping (engine self-heals via /engine/ensure)");
            return S_OK;
          }
          
          if (t.find("\"type\":\"log\"") != std::string::npos) {
            LogMsg("[bridge] " + JsonStrAfter(t, "\"text\":"));
            return S_OK;
          }
          
          if (t.find("\"type\":\"status\"") != std::string::npos) {
            LogMsg("[bridge-ui] " + JsonStrAfter(t, "\"text\":"));
            return S_OK;
          }
          
          if (t.find("\"type\":\"guide\"") != std::string::npos) {
            int bx = -1, by = -1;
            if (t.find("\"on\":true") != std::string::npos) {
              double sx = JsonIntAfter(t, "\"x\":"), sy = JsonIntAfter(t, "\"y\":");
              if (sx > 0 && sy > 0) LinkScreenToGrid(sx, sy, bx, by);
            }
            if (bx >= 0) {
              static int guideN = 0;
              if (++guideN <= 6)
                LogMsg("[link-bridge] guide circle -> grid (" + std::to_string(bx) + "," +
                       std::to_string(by) + ") on immune layer");
            }
            g_linkBestX.store(bx); g_linkBestY.store(by);
            if (g_lselWnd && IsWindow(g_lselWnd)) PostMessageW(g_lselWnd, kMsgLinkFramePaint, 0, 0);
            return S_OK;
          }
          
          if (t.find("\"type\":\"balance\"") != std::string::npos) {
            std::vector<std::pair<int,int>> nb, nw;
            std::vector<int> nsb, nsw;
            if (t.find("\"on\":true") != std::string::npos) {
              size_t cp = t.find("\"cells\":\"");
              if (cp != std::string::npos) {
                size_t i = cp + 9;
                while (i < t.size() && t[i] != '"') {
                  int v[3] = {0, 0, 0}; int got = 0;
                  while (got < 3 && i < t.size() && t[i] != ';' && t[i] != '"') {
                    while (i < t.size() && (t[i] < '0' || t[i] > '9') && t[i] != '-') ++i;
                    if (i >= t.size() || t[i] == ';' || t[i] == '"') break;
                    int sign = 1; if (t[i] == '-') { sign = -1; ++i; }
                    int val = 0;
                    while (i < t.size() && t[i] >= '0' && t[i] <= '9') { val = val * 10 + (t[i] - '0'); ++i; }
                    v[got++] = val * sign;
                    if (i < t.size() && t[i] == ',') ++i;
                  }
                  char color = 0;
                  while (i < t.size() && t[i] != ';' && t[i] != '"') {
                    if (t[i] == 'b' || t[i] == 'w') color = t[i];
                    ++i;
                  }
                  if (got == 3 && v[2] >= 0 && color) {
                    int gx = -1, gy = -1;
                    if (LinkScreenToGrid(v[0], v[1], gx, gy)) {
                      if (color == 'b') { nb.push_back({ gx, gy }); nsb.push_back(v[2]); }
                      else              { nw.push_back({ gx, gy }); nsw.push_back(v[2]); }
                    }
                  }
                  if (i < t.size() && t[i] == ';') ++i;
                  else break;
                }
              }
            }
            g_lkBalB = nb; g_lkBalW = nw;
            g_lkBalBSeq = nsb; g_lkBalWSeq = nsw;
            LogMsg("[link-bridge] balance marks: B" + std::to_string((int)nb.size()) +
                   " W" + std::to_string((int)nw.size()) + " (immune layer, seq labels)");
            if (g_lselWnd && IsWindow(g_lselWnd)) PostMessageW(g_lselWnd, kMsgLinkFramePaint, 0, 0);
            return S_OK;
          }
          
          return S_OK;
        }
      }
    }
    if (s.find("\"ready\"") != std::string::npos) {
      g_linkPageReady = true;
      ApplyDarkTitleBar(g_linkHwnd, g_uiDark);
      RevealLinkPage();
      SetLinkBackground(JsonStrAfter(s, "\"bg\":"));
      LogMsg("[link] link page ready");
      if (!g_linkPending.empty()) {
        std::string p = g_linkPending;
        g_linkPending.clear();
        PostToLinkPage(p);
      }
      // Window title bar etc. come from the host; here we only move JSON, the page parses it with JSON.parse.
      PostToLinkPage("{\"type\":\"linkRecog\",\"recog\":" + LinkRecogJson() + "}");
      // Revision (user: 'clicking Recognition Params swaps the buttons above the board for the parameters' and
      // 'adjustments must update recognition in real time'): Recognition Params changed from a small floating window to
      PostToLinkPage("{\"type\":\"linkRecogSlots\",\"json\":" + JsonQuote(ReadLinkRecogSlots()) + "}");
      LogMsg("[link] recog slots backfilled: " + std::to_string(ReadLinkRecogSlots().size()) + " bytes");
      ShowLinkWindow();
      return S_OK;
    }
    
    if (s.find("\"linkSelect\"") != std::string::npos) {
      PostMessageW(g_hwnd, kMsgLinkSelect, 0, 0);
      return S_OK;
    }
    
    // **in-place editing + live linkage**.
    // linkRecogPreview: any slider/number-box change sends one message - the host writes the value into effective params
    // **and persists it**, then wakes the scan loop. The next scan reads stones with the new thresholds -> the mini board under the link
    // window reflects the live recognition effect.
    // Fix (user: 'parameter persistence in link mode was broken; after closing and reopening the app the params reverted
    // to defaults'): previews used **not** to persist, so dragging a slider and closing the app meant the next launch read the last
    // 'applied' set (or factory defaults) - it looked like 'the adjustment was wasted'. Now previews persist too: the copy on disk is always
    // the one in effect on screen, so exit/power loss cannot revert. (File is ~17 bytes; the page also debounces 120 ms.)
    // linkRecogCancel: the page sends 'the values as they were when opened' again - the host writes them back to effective params and
    // persists them too (cancel = return to the last applied set, which should already be the copy on disk).
    // linkRecogCfg (Apply): write to disk (single authority) + fill back into the page (old logic).
    auto lkApplyRecog = [](const std::string& js, bool persist) {
      int iv = JsonIntAfter(js, "\"interval\":");        if (iv < 0) iv = g_syncInterval.load();
      int gr = JsonIntAfter(js, "\"gray_offset\":");     if (gr < 0) gr = g_syncGray.load();
      int bo = JsonIntAfter(js, "\"black_offset\":");    if (bo < 0) bo = g_syncBlackOff.load();
      int wo = JsonIntAfter(js, "\"white_offset\":");    if (wo < 0) wo = g_syncWhiteOff.load();
      int bp = JsonIntAfter(js, "\"black_percent\":");   if (bp < 0) bp = g_syncBlackPct.load();
      int wp = JsonIntAfter(js, "\"white_percent\":");   if (wp < 0) wp = g_syncWhitePct.load();
      ClampLinkRecog(iv, gr, bo, wo, bp, wp);
      g_syncInterval.store(iv);
      g_syncGray.store(gr);
      g_syncBlackOff.store(bo);
      g_syncWhiteOff.store(wo);
      g_syncBlackPct.store(bp);
      g_syncWhitePct.store(wp);
      if (persist) SaveLinkRecogPrefs();
      g_linkRescanSoon.store(true);      // Immediately rescan once with the new thresholds (locked-state 50 ms cadence)
      g_linkFastLeft.store(3);           // The next few beats also use the fast cadence so the real-time effect is observable
    };

    // The 'Save / Load' the user asked for: the page sends the whole save-list JSON package -> written to disk verbatim.
    // Payload has the form {"type":"linkRecogSlots","json":"[{\"name\":...},...]"}; JsonStrAfter's
    // unescaping rules are the inverse of JSON.stringify's escaping, so the package round-trips verbatim
    // (including quotes/backslashes in names). The host does not parse the content, only checks 'is an array + reasonable size'.
    // This branch must come before the linkRecog* branches below: if a save happens to be named 'linkRecogCfg',
    // that substring appears in the JSON package and a later branch would treat the save-list as an Apply-Params message.
    // Conversely, the other three message kinds here (Preview / Cancel / Cfg) never contain "linkRecogSlots", so no side effects.
    if (s.find("\"linkRecogSlots\"") != std::string::npos) {
      std::string blob = JsonStrAfter(s, "\"json\":");
      size_t bp = blob.find_first_not_of(" \r\n\t");
      if (bp != std::string::npos && blob[bp] == '[' && blob.size() <= 64 * 1024) {
        WriteLinkRecogSlots(blob);
        LogMsg("[link] recog slots saved: " + std::to_string(blob.size()) + " bytes");
      } else if (!blob.empty()) {
        LogMsg("[link] recog slots rejected (payload size " + std::to_string(blob.size()) + ")");
      }
      return S_OK;
    }

    if (s.find("\"linkRecogPreview\"") != std::string::npos) {
      lkApplyRecog(s, true);            // Persist previews too (see comment above)
      LogMsg("[link] recog live: " + LinkRecogJson());
      return S_OK;
    }

    if (s.find("\"linkRecogCancel\"") != std::string::npos) {
      lkApplyRecog(s, true);            // Persist the restored copy too
      LogMsg("[link] recog reverted to: " + LinkRecogJson());
      return S_OK;
    }

    // Link Recognition Params 'Apply' -> host writes to disk (single authority) + fills back into the page
    if (s.find("\"linkRecogCfg\"") != std::string::npos) {
      lkApplyRecog(s, true);
      PostToLinkPage("{\"type\":\"linkRecog\",\"recog\":" + LinkRecogJson() + "}");
      LogMsg("[link] recog cfg applied: " + LinkRecogJson());
      return S_OK;
    }
    
    if (s.find("\"linkCfg\"") != std::string::npos) {
      g_linkAuto.store(JsonStrAfter(s, "\"auto\":").find("true") != std::string::npos);
      int clicks = JsonIntAfter(s, "\"clicks\":");
      if (clicks >= 1 && clicks <= 9) g_linkClicks.store(clicks);
      int rule = JsonIntAfter(s, "\"rule\":");
      if (rule < 0 || rule > 2) rule = 0;
      PostToPageSoon("{\"type\":\"linkCfg\",\"auto\":" +
                     std::string(g_linkAuto.load() ? "true" : "false") +
                     ",\"aiB\":" + std::string(JsonStrAfter(s, "\"aiB\":").find("true") != std::string::npos ? "true" : "false") +
                     ",\"aiW\":" + std::string(JsonStrAfter(s, "\"aiW\":").find("true") != std::string::npos ? "true" : "false") +
                     ",\"turnMs\":" + std::to_string(JsonIntAfter(s, "\"turnMs\":")) +
                     ",\"rule\":" + std::to_string(rule) + "}");
      LogMsg("[link] cfg: auto=" + std::string(g_linkAuto.load() ? "on" : "off") +
             " clicks=" + std::to_string(g_linkClicks.load()) + " rule=" + std::to_string(rule));
      return S_OK;
    }
    
    if (s.find("\"linkEval\"") != std::string::npos) {
      std::string payload = s;
      size_t p = payload.find('{');
      if (p != std::string::npos) payload = payload.substr(p);
      PostToLinkPageSoon(payload);
      return S_OK;
    }
    
    if (s.find("\"linkCfgSync\"") != std::string::npos) {
      std::string payload = s;
      size_t p = payload.find('{');
      if (p != std::string::npos) payload = payload.substr(p);
      PostToLinkPageSoon(payload);
      return S_OK;
    }
    
    if (s.find("\"linkBalMarks\"") != std::string::npos) {
      ParseBalPairs(s, "\"black\"", g_lkBalB);
      ParseBalPairs(s, "\"white\"", g_lkBalW);
      g_lkBalBSeq.assign(g_lkBalB.size(), 0);   
      g_lkBalWSeq.assign(g_lkBalW.size(), 0);
      LogMsg("[link] balance marks: B" + std::to_string((int)g_lkBalB.size()) +
             " W" + std::to_string((int)g_lkBalW.size()) + " (immune layer)");
      if (g_lselWnd && IsWindow(g_lselWnd)) {
        PostMessageW(g_lselWnd, kMsgLinkFramePaint, 0, 0);
      } else {
        
        PostToLinkPageSoon("{\"type\":\"linkTip\",\"txt\":\"请先框选棋盘并识别，再点交换平衡点 / Select board first\"}");
      }
      return S_OK;
    }
    
    if (s.find("\"linkBest\"") != std::string::npos) {
      LinkParseBest(s);
      return S_OK;
    }
    if (s.find("\"linkClose\"") != std::string::npos) {
      if (g_linkHwnd) PostMessageW(g_linkHwnd, WM_CLOSE, 0, 0);
      return S_OK;
    }
    if (s.find("uiTheme") != std::string::npos) {
      std::string lg = JsonStrAfterDecoded(s, JKey("lang").c_str());
      if (!lg.empty()) g_uiLangEn = (lg.rfind("en", 0) == 0);
      std::string th = JsonStrAfterDecoded(s, JKey("theme").c_str());
      if (th != "light" && th != "dark") th = "dark";
      SaveUiPrefs(s);
      g_uiDark = (th != "light");
      ApplyDarkTitleBar(g_linkHwnd, g_uiDark);
      return S_OK;
    }
    return S_OK;
  }
};

class LinkCtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
    g_linkCreating = false;
    if (FAILED(hr) || !ctl || !g_linkHwnd) {
      LogMsg("[link] link controller creation failed");
      return S_OK;
    }
    g_linkController = ctl;
    ctl->AddRef();
    ctl->get_CoreWebView2(&g_linkWebview);
    if (!g_linkWebview) return S_OK;
    g_linkWebview->AddRef();
    HardenWebviewSettings(g_linkWebview, "link");
    SetupUiServing(g_linkWebview, "link");
    EventRegistrationToken tok = {};
    g_linkWebview->add_WebMessageReceived(new LinkMsgHandler(), &tok);
    g_linkWebview->Navigate(UiBaseUrl("link").c_str());
    SetWebviewBg(ctl, g_uiBg);
    ctl->put_IsVisible(FALSE);
    LayoutLinkWebView();
    LogMsg("[link] navigated to calc.html?link=1");
    return S_OK;
  }
};

static void CreateLinkWindow() {
  if (g_linkHwnd || g_linkCreating || !g_env) return;
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = LinkWndProc;
  wc.hInstance = g_hInst;
  wc.lpszClassName = kLinkCls;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
  wc.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  wc.hIconSm = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  RegisterClassExW(&wc);
  
  int x = CW_USEDEFAULT, y = CW_USEDEFAULT, w = 0, h = 0;
  {
    FILE* f = _wfopen(LinkWinPosFile().c_str(), L"rb");
    if (f) {
      WINDOWPLACEMENT wp = {};
      if (fread(&wp, 1, sizeof(wp), f) == sizeof(wp) && wp.length == sizeof(wp)) {
        RECT r = wp.rcNormalPosition;
        x = r.left; y = r.top;
        w = r.right - r.left; h = r.bottom - r.top;
      }
      fclose(f);
    }
  }
  int cw = 0, ch = 0;
  RECT work = { 0, 0, 0, 0 };
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
  
  // Second revision (user: 'restore the link window to its previous size'): back to the original 304x712 before the height increase.
  // Review UI copy (zh / en). All static labels + dynamic hints go through here; the zh / EN key in Settings or the dock switches at any time.
  // status line collapsed), so the original height is enough.
  const int kLinkCssW = 304, kLinkCssH = 712;
  if (g_hwnd) {
    
    cw = GbPx(g_hwnd, kLinkCssW); ch = GbPx(g_hwnd, kLinkCssH);   
  } else {
    HDC dc = GetDC(nullptr);
    int dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(nullptr, dc);
    cw = MulDiv(kLinkCssW, dpi, 96); ch = MulDiv(kLinkCssH, dpi, 96);
  }
  
  GbClampToWorkArea(g_hwnd, cw, ch);
  w = cw; h = ch;                                     
  if (x == CW_USEDEFAULT) {
    RECT mw = { 0, 0, 0, 0 };
    if (g_hwnd) GetWindowRect(g_hwnd, &mw);
    x = mw.right + 12;
    if (x + w > work.right) x = mw.left - w - 12;
    y = mw.top;
  }
  if (x < work.left) x = work.left;
  if (y < work.top) y = work.top;
  if (x + w > work.right) x = work.right - w;
  if (y + h > work.bottom) y = work.bottom - h;
  
  g_linkHwnd = CreateWindowExW(WS_EX_TOPMOST, kLinkCls, kLinkTitle,
                               (WS_OVERLAPPEDWINDOW & ~(WS_MAXIMIZEBOX | WS_THICKFRAME)) | WS_CLIPCHILDREN,
                               x, y, w, h, nullptr, nullptr, g_hInst, nullptr);
  if (!g_linkHwnd) { LogMsg("[link] CreateWindowEx failed"); return; }
  
  {
    int dpiNow = GbDpiFor(g_linkHwnd), dpiRef = GbDpiFor(g_hwnd);
    if (dpiRef > 0 && dpiNow != dpiRef) {
      int nw = MulDiv(kLinkCssW, dpiNow, 96), nh = MulDiv(kLinkCssH, dpiNow, 96);
      GbClampToWorkArea(g_linkHwnd, nw, nh);
      SetWindowPos(g_linkHwnd, nullptr, 0, 0, nw, nh,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      LogMsg("[link] dpi remap " + std::to_string(dpiRef) + " -> " + std::to_string(dpiNow) +
             " (css " + std::to_string(kLinkCssW) + "x" + std::to_string(kLinkCssH) + ")");
    }
  }
  g_linkCreating = true;
  g_linkShown = false;
  DisableDwmTransitions(g_linkHwnd);
  g_linkPageReady = false;
  LogMsg("[link] link window created (no maximize, bounded resize)");
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif
  MarkerExcludeFromCapture(g_linkHwnd, "link", false);   
  g_env->CreateCoreWebView2Controller(g_linkHwnd, new LinkCtlHandler());
}

static void OpenLinkWindow() {
  LogMsg("[link] openLink requested");
  PrewarmVisionServiceAsync();                 
  eng::Init();
  bool firstOpen = !g_linkSession.exchange(true);
  if (firstOpen) {
    PostToPageSoon("{\"type\":\"linkOn\",\"on\":true}");
  }
  
  
  g_scanRegion.left = g_scanRegion.top = g_scanRegion.right = g_scanRegion.bottom = 0;
  g_lselGrown = false;
  g_lastBoardKey = GB_LINK_NO_BOARD_KEY;
  if (g_linkHwnd) {
    if (IsIconic(g_linkHwnd)) ShowWindow(g_linkHwnd, SW_RESTORE);
    ShowLinkWindow();
    SetForegroundWindow(g_linkHwnd);
    return;
  }
  if (g_linkCreating || !g_env) {
    LogMsg(g_linkCreating ? "[link] queued (window is being created)"
                          : "[link] queued (webview2 env not ready)");
    return;
  }
  CreateLinkWindow();
  if (g_linkHwnd) ShowLinkWindow();
  
}

#ifdef GB_REVIEW_APP
static const wchar_t* kCls = L"GbCalcReviewApp";
static const wchar_t* kTitle = GB_BRAND_REVIEW_TITLE;
#else
static const wchar_t* kCls = L"GbCalcHost";
static const wchar_t* kTitle = GB_BRAND_NAME;
#endif

static std::wstring WinPosFile() {
  wchar_t tmp[MAX_PATH] = {0};
  GetTempPathW(MAX_PATH, tmp);
#ifdef GB_REVIEW_APP
  return Join(std::wstring(tmp), L"GomokuReviewApp.pos");
#else
  return Join(std::wstring(tmp), L"GomokuTrainer.pos");
#endif
}
static void SaveWinPos() {
  if (!g_hwnd || IsIconic(g_hwnd)) return;
  WINDOWPLACEMENT wp = {};
  wp.length = sizeof(wp);
  if (!GetWindowPlacement(g_hwnd, &wp)) return;
  FILE* f = _wfopen(WinPosFile().c_str(), L"wb");
  if (!f) return;
  fwrite(&wp, 1, sizeof(wp), f);
  fclose(f);
}

// ---- settings window ------------------------------------------------------------------------
// A second top-level WebView2 window next to the main one: always 40% of the main window width
// and exactly its height, fixed ratio (no resize, no maximise). It hosts calc.html?set=1, which
// is the preferences panel (language / colours / which cards are shown). All state travels
// through localStorage, so the host only has to create, follow and destroy the window.
static const wchar_t* kSetCls = L"GbSetWin";
static const wchar_t* kSetTitle = L"Settings";
static const wchar_t* kBrandNameSet = L"Gomoku Settings";

static void LayoutSetWebView() {
  if (!g_setController || !g_setHwnd) return;
  RECT r;
  GetClientRect(g_setHwnd, &r);
  // never hand a zero rect to the webview: early startup paths can read an empty client
  if (!r.right || !r.bottom) {
    static DWORD last00 = 0;
    DWORD now00 = GetTickCount();
    if (now00 - last00 > 500) {
      last00 = now00;
      RECT w = { 0, 0, 0, 0 };
      GetWindowRect(g_setHwnd, &w);
      char b[160];
      snprintf(b, sizeof(b), "[set] empty client (win %ldx%ld vis=%d iconic=%d)",
               (long)(w.right - w.left), (long)(w.bottom - w.top),
               (int)IsWindowVisible(g_setHwnd), (int)IsIconic(g_setHwnd));
      LogMsg(b);
    }
    return;
  }
  g_setController->put_Bounds(r);
  static long lastW = -1, lastH = -1;
  if (r.right != lastW || r.bottom != lastH) {
    lastW = r.right; lastH = r.bottom;
    char b[96];
    snprintf(b, sizeof(b), "[set] bounds %ldx%ld", (long)r.right, (long)r.bottom);
    LogMsg(b);
  }
}
static void RevealSetPage() {
  if (g_setController) g_setController->put_IsVisible(TRUE);
  if (g_setHwnd && IsWindow(g_setHwnd)) InvalidateRect(g_setHwnd, nullptr, TRUE);
}
// Fixed-size settings window: 410 x 656 CSS px (= 0.8 x the previous 0.4-of-main-window width
// x main-window height). Screen adaptation uses the SAME algorithm as the main window
// (GbPx DIP->physical + GbClampToWorkArea), so it fits any resolution / DPI exactly like the
// main UI does. Created once, never resized, never follows the main window.
static void SetWinDesiredRect(RECT* out) {
  RECT mr = { 0, 0, 0, 0 };
  if (g_hwnd) GetWindowRect(g_hwnd, &mr);

  // Wide rectangle (like Windows Settings): width = original 410 x 1.3, height = original 663 x 0.6
  int cw = GbPx(g_hwnd, 533), ch = GbPx(g_hwnd, 398);   // per-monitor DPI of the main window
  GbClampToWorkArea(g_hwnd, cw, ch);

  RECT work = { 0, 0, 0, 0 };
  SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

  int x = mr.right + 10, y = mr.top;
  if (x + cw > work.right) x = mr.left - cw - 10;
  if (x < work.left) x = work.left;
  if (x + cw > work.right) x = work.right - cw;
  y = mr.top;
  if (y + ch > work.bottom) y = work.bottom - ch;
  if (y < work.top) y = work.top;

  out->left = x; out->top = y;
  out->right = x + cw; out->bottom = y + ch;
}
static LRESULT CALLBACK SetWndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    // NOTE: no WM_GETMINMAXINFO here - it fires during WM_NCCREATE, when GetWindowRect still
    // returns the 24x24 default, and clamps the window to that forever. The window has no
    // WS_THICKFRAME, so it cannot be resized by the user anyway.
    case WM_ERASEBKGND:
      return 1;
    case WM_PAINT:
      PaintSplash(h, g_setPageReady, kBrandNameSet);
      return 0;
    case WM_SIZE:
      if (w == SIZE_RESTORED || w == SIZE_MAXIMIZED) {
        // back from the taskbar: claim the privileged (topmost) level again
        if (!(GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
          SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
          LogMsg("[set] restored -> topmost again");
        }
      }
      LayoutSetWebView();
      return 0;
    case WM_SYSCOMMAND:
      if ((static_cast<UINT>(w) & 0xFFF0) == SC_MINIMIZE) {
        // a TOPMOST window minimizes into a floating caption ABOVE the taskbar; drop the
        // privileged level first so it lands in the taskbar like any normal window
        SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        LogMsg("[set] minimize -> taskbar (topmost dropped)");
      }
      break;                     // DefWindowProc performs the actual minimize
    case WM_CLOSE:
      // Settings window must reopen instantly (user request):
      // Close = hide, not destroy: the prewarmed WebView / page state stays, so clicking Settings again
      // with ShowWindow appears immediately; real destruction happens only at process exit.
      ShowWindow(h, SW_HIDE);
      LogMsg("[set] hidden (prewarmed resources kept for instant reopen)");
      return 0;
    case WM_DESTROY:
      if (g_setController) { g_setController->Release(); g_setController = nullptr; }
      if (g_setWebview) { g_setWebview->Release(); g_setWebview = nullptr; }
      g_setHwnd = nullptr;
      g_setCreating = false;
      g_setPageReady = false;
      LogMsg("[set] settings window destroyed");
      return 0;
    default:
      break;
  }
  return DefWindowProcW(h, m, w, l);
}

class SetMsgHandler : public Cb<ICoreWebView2WebMessageReceivedEventHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*,
                                   ICoreWebView2WebMessageReceivedEventArgs* e) override {
    LPWSTR raw = nullptr;
    if (FAILED(e->get_WebMessageAsJson(&raw)) || !raw) return S_OK;
    std::string s = WideToUtf8(raw);
    CoTaskMemFree(raw);
    if (s.find("\"ready\"") != std::string::npos) {
      g_setPageReady = true;
      RevealSetPage();
      // Settings page is ready - only now is the review window prewarmed (serially, do not let two hidden WebViews
      // compete for render-process startup). Leave another 400 ms for the settings page to composite its first frame.
      ScheduleRvPrewarm(kBootRvPrewarmDelayMs);
      LogMsg("[set] page ready - review prewarm queued");
      // engine handshake for the settings page too: the threads/hash selects need the
      // real option lists (threadsMax / RAM-aware hash cap)
      if (g_setWebview) {
        g_setWebview->PostWebMessageAsJson(Utf8ToWide(HostHandshakeJson()).c_str());
        g_setWebview->PostWebMessageAsJson(Utf8ToWide(SysInfoJson()).c_str());
        if (!g_mainPatch.empty()) {
          g_setWebview->PostWebMessageAsJson(
              Utf8ToWide("{\"type\":\"mainSync\",\"patch\":" + g_mainPatch + "}").c_str());
        }
      }
      return S_OK;
    }
    if (s.find("\"settingsClose\"") != std::string::npos) {
      if (g_setHwnd) PostMessageW(g_setHwnd, WM_CLOSE, 0, 0);
      return S_OK;
    }
    if (s.find("\"settingsPatch\"") != std::string::npos) {
      // the settings page pushes its patch; relay it to EVERY window (settings are master:
      // main, link, review and vision all follow immediately - and the settings window
      // itself follows link-side changes back)
      std::string patch = JsonStrAfterDecoded(s, "\"patch\":");
      if (!patch.empty()) {
        std::string msg = "{\"type\":\"setSync\",\"patch\":" + patch + "}";
        PostToPageSoon(msg);
        PostToLinkPageSoon(msg);
        PostToRvPageSoon(msg);
        PostToVisPageSoon(msg);
        if (g_setWebview) g_setWebview->PostWebMessageAsJson(Utf8ToWide(msg).c_str());
      }
      return S_OK;
    }
    if (s.find("\"setTitle\"") != std::string::npos) {
      std::string tx = JsonStrAfterDecoded(s, "\"txt\":");
      if (!tx.empty() && g_setHwnd) SetWindowTextW(g_setHwnd, Utf8ToWide(tx).c_str());
      return S_OK;
    }
    if (s.find("uiTheme") != std::string::npos) {
      std::string th = JsonStrAfterDecoded(s, JKey("theme").c_str());
      if (!th.empty() && g_setHwnd) ApplyDarkTitleBar(g_setHwnd, th != "light");
      return S_OK;
    }
    return S_OK;
  }
};

class SetCtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
    g_setCreating = false;
    if (FAILED(hr) || !ctl || !g_setHwnd) {
      LogMsg("[set] settings controller creation failed");
      return S_OK;
    }
    g_setController = ctl;
    ctl->AddRef();
    ctl->get_CoreWebView2(&g_setWebview);
    if (!g_setWebview) return S_OK;
    g_setWebview->AddRef();
#ifdef GB_REVIEW_APP
    /* 'Other Settings' of Review and analyze: the same Settings window, but the page knows to collapse the Game / Card-Display sections */
    HardenWebviewSettings(g_setWebview, "setrva");
    SetupUiServing(g_setWebview, "setrva");
#else
    HardenWebviewSettings(g_setWebview, "set");
    SetupUiServing(g_setWebview, "set");
#endif
    EventRegistrationToken tok = {};
    g_setWebview->add_WebMessageReceived(new SetMsgHandler(), &tok);
#ifdef GB_REVIEW_APP
    g_setWebview->Navigate(UiBaseUrl("setrva").c_str());
#else
    g_setWebview->Navigate(UiBaseUrl("set").c_str());
#endif
    SetWebviewBg(ctl, g_uiBg);
    // Same as the main window: the Settings page is prewarmed in a hidden window and the WebView is not shown until the page is ready,
    // so even if the user opens Settings very early they see only the host's branded splash.
    ctl->put_IsVisible(FALSE);
    LayoutSetWebView();
    // the client rect can still be empty this early: force one deferred layout pass
    PostMessageW(g_setHwnd, WM_SIZE, 0, 0);
    LogMsg("[set] navigated to calc.html?set=1");
    return S_OK;
  }
};

static void CreateSetWindow() {
  if (g_setHwnd || g_setCreating || !g_env) return;
  static HBRUSH setBgBrush = nullptr;                 // theme-coloured splash/backdrop (no white flash)
  if (!setBgBrush) setBgBrush = CreateSolidBrush(g_uiBg);
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = SetWndProc;
  wc.hInstance = g_hInst;
  wc.lpszClassName = kSetCls;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = setBgBrush;
  wc.hIcon = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  wc.hIconSm = LoadIconW(g_hInst, MAKEINTRESOURCEW(1));
  RegisterClassExW(&wc);

  RECT d;
  SetWinDesiredRect(&d);
  DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
  // TOPMOST: the settings window is the master panel - it stays above every other window.
  // NO owner (same as the link / vision windows): an owned window would merge into the main
  // window's taskbar entry, but the settings panel is a second interface of its own and needs
  // its own taskbar button (minimize/restore via the taskbar works per window).
  g_setHwnd = CreateWindowExW(WS_EX_TOPMOST, kSetCls, kSetTitle, style,
                              d.left, d.top, d.right - d.left, d.bottom - d.top,
                              nullptr, nullptr, g_hInst, nullptr);
  if (!g_setHwnd) { LogMsg("[set] CreateWindowEx failed"); return; }
  g_setCreating = true;
  g_setPageReady = false;
  ApplyDarkTitleBar(g_setHwnd, g_uiDark);
  // Settings window also flashes (user request):
  // Windows' window-opening animation scales the Settings window from ~0.85x to 100%, and during the animation the window is **semi-transparent**
  // - the first-frame screenshot showed the desktop / main window through it, looking like a badly drawn flash (then it becomes
  // the complete Settings page). Like the main window / splash overlay, disable the DWM transition: the first ShowWindow frame is the final UI.
  DisableDwmTransitions(g_setHwnd);
  LogMsg("[set] window created " + std::to_string(d.right - d.left) + "x" +
         std::to_string(d.bottom - d.top));
  g_env->CreateCoreWebView2Controller(g_setHwnd, new SetCtlHandler());
}

static void OpenSetWindow() {
  if (g_setHwnd && !IsWindow(g_setHwnd)) {   // stale handle: prewarmed window died, rebuild
    g_setHwnd = nullptr; g_setController = nullptr; g_setWebview = nullptr; g_setCreating = false;
  }
  if (g_setHwnd) {
    if (IsIconic(g_setHwnd)) ShowWindow(g_setHwnd, SW_RESTORE);
    // A prewarmed page shown directly with ShowWindow is the final UI (close only hides; the WebView is never destroyed)
    if (g_setPageReady) RevealSetPage();
    ShowWindow(g_setHwnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_setHwnd);
    EnableTransitionsSoon(g_setHwnd);
    LayoutSetWebView();
    InvalidateRect(g_setHwnd, nullptr, FALSE);
    return;
  }
  if (g_setCreating || !g_env) {
    LogMsg("[set] open queued (window or webview2 env not ready)");
    return;
  }
  CreateSetWindow();
  if (g_setHwnd) {
    ShowWindow(g_setHwnd, SW_SHOWNORMAL);
    SetForegroundWindow(g_setHwnd);
    EnableTransitionsSoon(g_setHwnd);
  }
}

// Preload Settings resources at startup without slowing the splash handoff (user request):
// prewarming begins only after the main UI's first frame is visible (fade end + 120 ms): the Settings window first navigates in a hidden window.
// The review window is **queued** after the Settings window (created at settings-ready + 400 ms): building two hidden WebViews at once
// makes two render processes compete for startup, and the Settings page takes 2.5 s to be ready - clicking Settings then shows
// the Settings window's own splash. Queueing lets Settings take resources first, so clicking Settings is still just a ShowWindow.
static void StartBootPrewarm() {
  if (g_bootPrewarmStarted) return;
  g_bootPrewarmStarted = true;
#ifdef GB_REVIEW_APP
  /* The standalone Review Analysis edition has no Settings / review / recognition windows - no hidden WebView prewarming at all */
  return;
#endif
  // Low-end machines no longer silently create two hidden WebViews (each with a render process): that made the first few seconds after
  // the first screen CPU/memory heavy and clicking the board felt laggy. Settings / review windows are created on demand instead.
  {
    MEMORYSTATUSEX ms = {}; ms.dwLength = sizeof(ms);
    SYSTEM_INFO si = {};
    GetSystemInfo(&si);
    if (GlobalMemoryStatusEx(&ms) &&
        (ms.ullTotalPhys < (8ull << 30) || si.dwNumberOfProcessors < 4)) {
      LogMsg("[ui] low-resource machine: skip hidden prewarm (settings/review open on demand)");
      return;
    }
  }
  CreateSetWindow();
  if (!g_setHwnd && g_hwnd && IsWindow(g_hwnd))
    SetTimer(g_hwnd, kMainTimerPrewarmSet, 1500, nullptr);    // Retry on fallback when the environment is not ready
  // If the Settings page never becomes ready (page error), do not hold the review window forever; 6 s is enough for Settings to settle,
  // unlike 2.6 s which could steal the render process half a second before Settings was ready.
  ScheduleRvPrewarm(6000);
  LogMsg("[ui] boot prewarm started (settings page first, review after it)");
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case kMsgPrewarmRv:                        
      PrewarmReviewWindow();
      return 0;
    case kMsgVisShot:                          
      StartVisShotFlow();
      return 0;
    case kMsgLinkSelect:                       
      
      PostMessageW(h, kMsgLinkFrameOpen, 0, 0);
      return 0;
    case kMsgLinkFrameOpen:                       
      StartLinkFrame();
      return 0;
    case WM_ERASEBKGND:
      
      return 1;
    case WM_PAINT:
      
      PaintSplash(h, g_mainPageShown, kBrandName);
      return 0;
    case WM_SIZE:
      LayoutWebView();
      // The overlay (top-level popup) follows the client area and stays just above the main window
      SplashLayerPlace();
      return 0;
    case WM_ACTIVATE:
      // Re-stick on activate/restore (a top-level owner popup cannot be covered by WebView2's child windows)
      if (LOWORD(w) != WA_INACTIVE) SplashLayerPlace();
      break;
    case WM_MOVE:
      // When the main window moves, the splash overlay moves with its client area
      SplashLayerPlace();
      return 0;
    case kMsgFlushOutbox:
      
      {
        std::vector<std::string> pg, rv, vs, lk;
        OutboxDrain(g_outboxPage, pg);
        OutboxDrain(g_outboxRv, rv);
        OutboxDrain(g_outboxVis, vs);
        OutboxDrain(g_outboxLink, lk);
        for (size_t i = 0; i < pg.size(); ++i) PostToPage(pg[i]);
        for (size_t i = 0; i < rv.size(); ++i) PostToRvPage(rv[i]);
        for (size_t i = 0; i < vs.size(); ++i) PostToVisPage(vs[i]);
        for (size_t i = 0; i < lk.size(); ++i) PostToLinkPage(lk[i]);
      }
      return 0;
    case WM_TIMER:
      
      if (w == kMainTimerClipWatch) {
        if (!g_clipWatchOn) { KillTimer(h, kMainTimerClipWatch); return 0; }
        DWORD seq = GetClipboardSequenceNumber();
        if (seq == g_clipWatchSeq) return 0;
        g_clipWatchSeq = seq;
        std::wstring txt = ReadClipboardText();
        if (!txt.empty() && txt != g_clipWatchLast) {
          g_clipWatchLast = txt;
          PostToPage("{\"type\":\"batchClip\",\"text\":" + JsonQuote(WideToUtf8(txt)) + ",\"auto\":true}");
        }
        return 0;
      }
      if (w == kMainTimerSplashTop) {
        // Periodically confirm during startup that the splash overlay still sits just above the main window's client area
        if (!g_mainPageShown && g_splashLayer && IsWindow(g_splashLayer))
          SplashLayerPlace();
        else
          KillTimer(h, kMainTimerSplashTop);
        return 0;
      }
      if (w == kMainTimerRevealFallback) {
        KillTimer(h, kMainTimerRevealFallback);
        if (!g_mainPageShown) {
          LogMsg("[ui] painted signal missing -> reveal on fallback");
          RevealMainPage();
        }
        return 0;
      }
      if (w == kMainTimerSplashFade) {
        // Splash -> UI alpha fade: drop one step every 16 ms, destroy the overlay only at 0.
        if (!g_splashLayer || !IsWindow(g_splashLayer)) {
          KillTimer(h, kMainTimerSplashFade);
          g_splashLayer = nullptr;
          return 0;
        }
        g_splashAlpha -= kMainSplashFadeStep;
        if (g_splashAlpha <= 0) { FinishSplashLayer(); return 0; }
        SetLayeredWindowAttributes(g_splashLayer, 0, (BYTE)g_splashAlpha, LWA_ALPHA);
        return 0;
      }
      if (w == kMainTimerRevealSettle) {
        // After painted, the page was given time to finish the heavy tail of boot: removing the overlay now reveals the complete UI directly.
        KillTimer(h, kMainTimerRevealSettle);
        if (!g_mainPageShown) RevealMainPage();
        return 0;
      }
      if (w == kMainTimerPrewarmAll) {
        // Splash fade has finished and the main UI is visible - only now start Settings-window prewarming (the review window is
        // queued after the Settings page is ready, see StartBootPrewarm / kBootRvPrewarmDelayMs).
        KillTimer(h, kMainTimerPrewarmAll);
        StartBootPrewarm();
        return 0;
      }
      if (w == kMainTimerRetryCtl) {
        KillTimer(h, kMainTimerRetryCtl);
        if (!g_webview && g_env && IsWindow(h))
          g_env->CreateCoreWebView2Controller(h, new CtlHandler());
        return 0;
      }
      if (w == kMainTimerRecoverWv) {
        KillTimer(h, kMainTimerRecoverWv);
        RecoverMainWebView();
        return 0;
      }
      if (w == kMainTimerReload) {
        KillTimer(h, kMainTimerReload);
        if (g_mainPageShown) return 0;
        // Gather evidence before self-healing - every time we see silence, log one line about 'is the render process alive at all'.
        // This is the key step that turned 'about half of random silences' into a locatable problem (before there was only 'still silent').
        if (g_webview) g_webview->ExecuteScript(Utf8ToWide(kSilentProbeJs).c_str(), new MainProbeHandler());
        if (g_mainReloads < 2 && g_webview) {
          g_mainReloads++;
          LogMsg("[ui] main page still silent - re-navigating (self heal #" +
                 std::to_string(g_mainReloads) + "/2)");
#ifdef GB_REVIEW_APP
          g_webview->Navigate(MainNavUrl(UiBaseUrl("rva").c_str()).c_str());
#else
          g_webview->Navigate(MainNavUrl(UiBaseUrl(nullptr).c_str()).c_str());
#endif
          SetTimer(h, kMainTimerReload, 8000, nullptr);
          return 0;
        }
        // Two re-navigations with no reply => switch render processes (rebuild the WebView2 controller).
        // Measured: when the page is silent the render process can be completely dead (probe gets no reply), so re-navigation
        // cannot recover it; only rebuilding the controller gets a fresh render process. The old code called
        // RevealMainPage() here => the user saw a permanent white screen (the product-level risk that went into the backlog).
        if (g_mainCtrlRebuilds < 2 && g_env && g_hwnd) {
          g_mainCtrlRebuilds++;
          LogMsg("[ui] 页面始终无 ready ⇒ 重建 WebView2 控制器（换渲染进程）#" +
                 std::to_string(g_mainCtrlRebuilds) + "/2");
          if (g_webview) { g_webview->Release(); g_webview = nullptr; }
          if (g_controller) { g_controller->Release(); g_controller = nullptr; }
          g_mainReloads = 0;
          g_env->CreateCoreWebView2Controller(g_hwnd, new CtlHandler());
          SetTimer(h, kMainTimerReload, 10000, nullptr);
          return 0;
        }
        LogMsg("[ui] main page never reported ready - revealing the webview anyway");
        RevealMainPage();
        return 0;
      }
      
      if (w == kMainTimerOutbox) {
        KillTimer(h, kMainTimerOutbox);
        std::vector<std::string> pg, rv, lk;
        OutboxDrain(g_outboxPage, pg);
        OutboxDrain(g_outboxRv, rv);
        OutboxDrain(g_outboxLink, lk);
        for (size_t i = 0; i < pg.size(); ++i) PostToPage(pg[i]);
        for (size_t i = 0; i < rv.size(); ++i) PostToRvPage(rv[i]);
        for (size_t i = 0; i < lk.size(); ++i) PostToLinkPage(lk[i]);
        return 0;
      }
      
      if (w == kMainTimerHook) {
        KillTimer(h, kMainTimerHook);
        FireTestHooks();
        return 0;
      }

      if (w == kMainTimerTestSetMin) {
        KillTimer(h, kMainTimerTestSetMin);
        if (g_setHwnd && IsWindow(g_setHwnd)) {
          PostMessageW(g_setHwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
          LogMsg("[set] test hook: SC_MINIMIZE posted");
        } else {
          LogMsg("[set] test hook: settings window is not there yet");
        }
        return 0;
      }
      
      if (w == kMainTimerEval) {
        KillTimer(h, kMainTimerEval);
        if (g_webview) {
          g_webview->ExecuteScript(Utf8ToWide(
            "(function(){"
            "var b=document.getElementById('boot');"
            "try{return JSON.stringify({"
            "url:location.href,"
            "rs:document.readyState,"
            "title:document.title.slice(0,20),"
            "bootInfo:(typeof window.__bootInfo!=='undefined')?JSON.stringify(window.__bootInfo):null,"
            "gbTop:!!window.__gbTop,"
            "bootElGone:!b,"
            "hasLocalAI:typeof LocalAI,"
            "moves:(typeof G!=='undefined'&&G.moves)?G.moves.length:-1,"
            "readySent:!!window.__gbReadySent"
            "});}catch(err){return 'EVALERR:'+err.message;}"
            "})()").c_str(), new EvalHandler());
        }
        return 0;
      }
      
      if (w == kRvTimerPrewarm) {
        KillTimer(h, kRvTimerPrewarm);
        PrewarmReviewWindow();
        return 0;
      }

      if (w == kMainTimerPrewarmSet) {
        KillTimer(h, kMainTimerPrewarmSet);
        // pre-create the settings window (hidden) so the first open is instant
        if (!g_setHwnd && !g_setCreating) { CreateSetWindow(); LogMsg("[set] prewarmed at boot"); }
        return 0;
      }
      
      if (w == kRvTimerTestOpen) {
        KillTimer(h, kRvTimerTestOpen);
        PostToPage("{\"type\":\"testOpenReview\"}");
        LogMsg("[rv] test hook (delayed): asked the page to open a review window");
        return 0;
      }
      
      if (w == kMainTimerSysMem) {
        PostToPage(SysMemJson());
        return 0;
      }

      // Two timers for the link-chain E2E test hook.
      if (w == kMainTimerTestLink) {
        KillTimer(h, kMainTimerTestLink);
        LogMsg("[test] GB_TEST_OPEN_LINK: opening link window");
        OpenLinkWindow();
        SetTimer(h, kMainTimerTestLinkScan, 4000, nullptr);
        return 0;
      }
      if (w == kMainTimerTestLinkScan) {
        KillTimer(h, kMainTimerTestLinkScan);
        if (!g_linkPageReady) {
          SetTimer(h, kMainTimerTestLinkScan, 2000, nullptr);
          return 0;
        }
        // I am Black + a synthetic 4B4W scan frame (Black first, no five) -> trigger the real analyze chain.
        // setSide is a toggle: if a previous session persisted side=0, sending once would actually cancel it - send twice to guarantee Black.
        PostToLinkPageSoon("{\"type\":\"setSide\",\"v\":0}");
        PostToLinkPageSoon("{\"type\":\"setSide\",\"v\":0}");
        std::string fake =
          "{\"type\":\"scan\",\"data\":{\"ok\":true,\"found\":true,\"size\":15,"
          "\"geometry\":{\"x_lines\":[100,140,180,220,260,300,340,380,420,460,500,540,580,620,660],"
          "\"y_lines\":[120,160,200,240,280,320,360,400,440,480,520,560,600,640,680],\"spacing\":40,\"size\":15},"
          "\"black\":[{\"x\":7,\"y\":7},{\"x\":8,\"y\":8},{\"x\":9,\"y\":9},{\"x\":7,\"y\":9}],"
          "\"white\":[{\"x\":7,\"y\":8},{\"x\":8,\"y\":9},{\"x\":9,\"y\":7},{\"x\":10,\"y\":10}]}}";
        PostToLinkPageSoon(fake);
        LogMsg("[test] link fake scan posted (4B4W, side=black)");
        // Link-window persistence regression hook - the link window's card pinning / layout can only be verified here.
        {
          char lev[2048] = {0};
          if (GetEnvironmentVariableA("GB_TEST_EVAL_LINK", lev, sizeof(lev)) && lev[0] && g_linkWebview) {
            g_linkWebview->ExecuteScript(Utf8ToWide(lev).c_str(), nullptr);
            LogMsg("[test] GB_TEST_EVAL_LINK injected (" + std::to_string(strlen(lev)) + " chars)");
          }
        }
        // Regression probe (GB_TEST_LINK_PROBE=1):
        // (1) at 6 s inject an empty-board frame (several frames to pass STABLE_FRAMES/emptyStreak)
        // -> expect log LINK_TT_RESET reason=empty-board
        // (2) at 16 s inject linkCfgSync into the **main page** (simulate a rule change in the main UI)
        // -> expect host forwarding + link page LINK_TT_RESET reason=rule-change ...
        // These two are exactly the user reports 'empty board must clear the TT' and 'changing rules cannot switch and evaluate smoothly'.
        char pv2[8] = {0};
        if (GetEnvironmentVariableA("GB_TEST_LINK_PROBE", pv2, sizeof(pv2)) && pv2[0] == '1') {
          // Order fix: **first** switch the rule while the board is still non-empty (4B4W) (-> must immediately recompute under the new rule,
          // which is what the user meant by 'changing rules cannot switch and evaluate'), **then** inject the empty-board frame
          // (-> clear the TT). The old order put the empty board first, so at rule-switch time the board was already empty,
          // kickAnalyze did nothing on an empty board => it could never prove 'changing rules recomputes'.
          SetTimer(h, kMainTimerTestLinkProbe2, 6000, nullptr);
          SetTimer(h, kMainTimerTestLinkProbe, 16000, nullptr);
          LogMsg("[test] link probe armed (rule-sync @6s on non-empty board, empty-board @16s)");
        }
        SetTimer(h, kMainTimerTestLinkCheck, 4000, nullptr);
        return 0;
      }
      if (w == kMainTimerTestLinkProbe) {
        // Inject the empty-board frame five times (400 ms each): handleScan's busy guard drops frames,
        // and emptyStreak must be >=2 before the empty-board branch is taken.
        static int s_emptyPost = 0;
        std::string empt =
          "{\"type\":\"scan\",\"data\":{\"ok\":true,\"found\":true,\"size\":15,"
          "\"geometry\":{\"x_lines\":[100,140,180,220,260,300,340,380,420,460,500,540,580,620,660],"
          "\"y_lines\":[120,160,200,240,280,320,360,400,440,480,520,560,600,640,680],\"spacing\":40,\"size\":15},"
          "\"black\":[],\"white\":[]}}";
        PostToLinkPageSoon(empt);
        if (++s_emptyPost < 5) {
          SetTimer(h, kMainTimerTestLinkProbe, 400, nullptr);
        } else {
          KillTimer(h, kMainTimerTestLinkProbe);
          s_emptyPost = 0;
          LogMsg("[test] link empty-board frames done (probe 1)");
        }
        return 0;
      }
      if (w == kMainTimerTestLinkProbe2) {
        KillTimer(h, kMainTimerTestLinkProbe2);
        // Fix: the **real** path for a main-UI rule change is 'the page proactively sends the host'
        // {type:'linkCfgSync',rule:N} (calc.js sel_rule.onchange -> tellHost),
        // and the host MsgHandler forwards it to the link page. The old code used PostToPageSoon to inject the message into the
        // **main page**, but the main page never registered onLinkHostMsg (that is in bootLink) => a no-op,
        // the host's forwarding branch was never reached, and the regression probe was meaningless.
        // Now inject a **script** into the main page, reproducing the page's real send action (real drop-down + direct message).
        if (g_webview) {
          // **Invert** the current rule before switching - the previous probe persisted the rule into the global key
          // (gbcalc.rule.v1), so the next link-window launch already started with the new rule => hard-coding rule=1 became
          // a no-op and the probe silently failed (caught in practice).
          const char* inj =
            "(function(){try{"
            "var e=document.getElementById('sel_rule');"
            "var cur=e?parseInt(e.value,10):0;if(!(cur===0||cur===1||cur===2))cur=0;"
            "var nxt=(cur===1)?0:1;"
            "var msg='probe2 rule '+cur+'->'+nxt;"
            "if(e){e.value=String(nxt);e.dispatchEvent(new Event('change'));}"
            "window.chrome.webview.postMessage({type:'linkCfgSync',rule:nxt});"
            "try{window.chrome.webview.postMessage({type:'log',text:msg})}catch(e3){msg=msg+' (log post failed)'}"
            "}catch(err){try{window.chrome.webview.postMessage({type:'log',text:'probe2 inject err '+err.message})}catch(e2){}}"
            "})()";
          g_webview->ExecuteScript(Utf8ToWide(inj).c_str(), nullptr);
          LogMsg("[test] linkCfgSync (rule toggle) sent FROM main page (probe 2)");
        } else {
          LogMsg("[test] probe 2 skipped: g_webview null");
        }
        return 0;
      }
      if (w == kMainTimerTestLinkCheck) {
        // Periodic probes (4 s x6) - cover fast candidate delivery (~1-2 s) and each fallback path.
        static int s_linkCheckCount = 0;
        if (g_linkWebview) {
          g_linkWebview->ExecuteScript(Utf8ToWide(
            "(function(){"
            "function t(id){var e=document.getElementById(id);return e?e.textContent:'';}"
            "var out={status:t('lkStatus').slice(0,120),"
            "eval:t('lk_s_eval').slice(0,40),"
            "depth:t('lk_s_depth').slice(0,20),"
            "speed:t('lk_s_speed').slice(0,40),"
            "line:t('lk_s_nodes').slice(0,60)};"
            "return JSON.stringify(out);"
            "})()").c_str(), new EvalHandler());
          LogMsg("[test] link state check #" + std::to_string(s_linkCheckCount + 1) + " requested");
        }
        if (++s_linkCheckCount >= 6) { KillTimer(h, kMainTimerTestLinkCheck); s_linkCheckCount = 0; }
        return 0;
      }
      break;
    case WM_GETMINMAXINFO: {
      MINMAXINFO* mm = (MINMAXINFO*)l;
      
      int mw = GbPx(h, kMainMinCssW), mh = GbPx(h, kMainMinCssH);
      GbClampToWorkArea(h, mw, mh);
      mm->ptMinTrackSize.x = mw;
      mm->ptMinTrackSize.y = mh;
      return 0;
    }
    case WM_COPYDATA: {
      
      COPYDATASTRUCT* cd = (COPYDATASTRUCT*)l;
      if (cd && cd->lpData && cd->cbData > 0) {
        std::string body((const char*)cd->lpData, (size_t)cd->cbData);
        if (body.rfind("FILE:", 0) == 0) {
          std::string fm = OpenFileMsgFromPath(Utf8ToWide(body.substr(5)));
          if (!fm.empty()) PostToPage(fm);
          LogMsg("[ipc] WM_COPYDATA file -> page");
        } else {
          std::string msg = "{\"type\":\"external\",\"payload\":" + JsonQuote(body) + "}";
          PostToPage(msg);
          LogMsg("[ipc] WM_COPYDATA " + std::to_string(body.size()) + " bytes -> page");
        }
      }
      SetForegroundWindow(h);
      return TRUE;
    }
    case WM_CLOSE:
      SaveWinPos();
      DestroyWindow(h);
      return 0;
    
    case WM_QUERYENDSESSION:
      return TRUE;
    case WM_ENDSESSION:
      if (w) { SaveWinPos(); DestroyWindow(h); }
      return 0;
    case WM_DESTROY:
      SaveWinPos();
      CloseChartWindow();  // Review app exit: the detached chart window goes away with it
      g_running.store(false);
      PostQuitMessage(0);
      return 0;
    default:
      break;
  }
  return DefWindowProcW(h, m, w, l);
}

static std::wstring WebView2UserDataDir() {
  wchar_t exePath[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exePath, MAX_PATH);
  std::wstring oldDir = std::wstring(exePath) + L".WebView2";   
#ifdef GB_REVIEW_APP
  // 2026-12-05 (stability fix: the trainer went white after the review program closed):
  // The review program must use its own WebView2 user data folder. Sharing one folder makes both processes
  // share a single msedgewebview2.exe browser process; closing review ends that process and the trainer's
  // WebView loses its browser process -> the window stays but the page is white for good (reproduced).
  // The trainer's folder is deliberately not migrated, so its history and caches are left alone.
  std::wstring nu = Join(ExeDir(), L"GomokuReview resources");
#else
  std::wstring nu = Join(ExeDir(), L"GomokuTrainer resources");
#endif
  DWORD attr = GetFileAttributesW(oldDir.c_str());
  if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
    if (GetFileAttributesW(nu.c_str()) == INVALID_FILE_ATTRIBUTES) {
      if (MoveFileW(oldDir.c_str(), nu.c_str()))
        LogMsg("[boot] migrated WebView2 user data dir -> " + WideToUtf8(nu));
      else
        LogMsg("[boot] old WebView2 dir in use, migration skipped (will retry next start)");
    }
  }
  return nu;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
  g_bootT0 = GetTickCount();                 
  g_hInst = hInst;
  
  GbSetDpiAwareness();
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  
  LogCpuSplitOnce();
  EnsureJob();   // Job (KILL_ON_JOB_CLOSE): the host reclaims engine children on exit
  // eng::Init() moved after window display + the WebView2 environment request: on first install / invalid variant cache, Probe does a
  // smoke start, and placing it before window creation made the splash appear late.
                            
  std::string argPayload;
  std::wstring argCodeFile;
  {
    int nArgs = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &nArgs);
    if (argv) {
      for (int i = 1; i < nArgs; ++i) {
        std::wstring a(argv[i]);
        if (a.rfind(L"--board=", 0) == 0) argPayload = WideToUtf8(a.substr(8));
        else if (a.size() > 1 && a[0] != L'-' && IsCodeFilePath(a)) argCodeFile = a;
      }
      LocalFree(argv);
    }
  }
#ifdef GB_REVIEW_APP
  HANDLE mx = CreateMutexW(nullptr, FALSE, L"Global\\GomokuReviewApp_v1");
#else
  HANDLE mx = CreateMutexW(nullptr, FALSE, L"Global\\GomokuTrainer_v1");
#endif
  bool already = (mx && GetLastError() == ERROR_ALREADY_EXISTS);
  if (already) {
    HWND prev = FindWindowW(kCls, nullptr);
    if (prev) {
      if (!argPayload.empty()) {
        COPYDATASTRUCT cd = {};
        cd.cbData = (DWORD)argPayload.size();
        cd.lpData = (void*)argPayload.data();
        SendMessageW(prev, WM_COPYDATA, (WPARAM)0, (LPARAM)&cd);
      } else if (!argCodeFile.empty()) {
        std::string fwd = "FILE:" + WideToUtf8(argCodeFile);
        COPYDATASTRUCT cd = {};
        cd.cbData = (DWORD)fwd.size();
        cd.lpData = (void*)fwd.data();
        SendMessageW(prev, WM_COPYDATA, (WPARAM)0, (LPARAM)&cd);
      }
      if (IsIconic(prev)) ShowWindow(prev, SW_RESTORE);
      SetForegroundWindow(prev);
    }
    if (mx) CloseHandle(mx);
    return 0;
  }

  // Drop the white / black background fill at startup (user request):
  // read the UI theme background color first and use it as the window class background brush - between window creation and the
  // first splash frame there is no flash of the system white background (COLOR_WINDOW).
  LoadUiPrefs();
  static HBRUSH mainBgBrush = CreateSolidBrush(g_uiBg);
  WNDCLASSEXW wc = {};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = hInst;
  wc.lpszClassName = kCls;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = mainBgBrush;
  wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(1));         
  wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(1));
  RegisterClassExW(&wc);

  int x = CW_USEDEFAULT, y = CW_USEDEFAULT;
  int w = GbPx(nullptr, kMainDefCssW), h = GbPx(nullptr, kMainDefCssH);
  GbClampToWorkArea(nullptr, w, h);
  bool maximized = false;
  {
    FILE* f = _wfopen(WinPosFile().c_str(), L"rb");
    if (f) {
      WINDOWPLACEMENT wp = {};
      if (fread(&wp, 1, sizeof(wp), f) == sizeof(wp) && wp.length == sizeof(wp)) {
        RECT r = wp.rcNormalPosition;
        x = r.left; y = r.top;
        w = r.right - r.left; h = r.bottom - r.top;
        maximized = (wp.showCmd == SW_SHOWMAXIMIZED);
      }
      fclose(f);
    }
  }
  
  {
    int mw = GbPx(nullptr, kMainMinCssW), mh = GbPx(nullptr, kMainMinCssH);
    GbClampToWorkArea(nullptr, mw, mh);
    if (w < mw) w = mw;
    if (h < mh) h = mh;
  }
  
  // Load persisted link Recognition Params before the link page can be opened, so the overlay and the
  // scan loop start from the user's real choice.
  LoadLinkRecogPrefs();
  LoadVisRecogPrefs();      // Recognition Params: host-persisted copy read back at startup (single authority)
  g_hwnd = CreateWindowExW(0, kCls, kTitle,
                           WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           x, y, w, h, nullptr, nullptr, hInst, nullptr);
  if (!g_hwnd) { LogMsg("[boot] CreateWindowEx failed"); return 1; }
  ApplyDarkTitleBar(g_hwnd, g_uiDark);
  // Disable the window-opening animation: otherwise the first ~250 ms is '0.85x main window + another half-drawn splash overlay',
  // and the user sees two misaligned logos plus a blank background (captured on-machine).
  DisableDwmTransitions(g_hwnd);
  ShowWindow(g_hwnd, maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
  
#ifndef GB_REVIEW_APP
  PrewarmVisionServiceAsync();
#endif
  UpdateWindow(g_hwnd);
  // The splash overlay is created before WebView2 - the WebView2 host child is covered as soon as it appears
  // (no first frame of the WebView's DefaultBackgroundColor blank background).
  if (!GbPageSplashMode()) ShowSplashLayer();
#ifndef WDA_EXCLUDEFROMCAPTURE
#define WDA_EXCLUDEFROMCAPTURE 0x11
#endif
  
  LogBoot("window shown");
  
  SetTimer(g_hwnd, kMainTimerReload, 10000, nullptr);  
  {
    char dv[8] = {0};
    if (GetEnvironmentVariableA("GB_TEST_DIAG", dv, sizeof(dv)) && dv[0] == '1')
      SetTimer(g_hwnd, kMainTimerEval, 25000, nullptr);  
  }

  LogMsg("[boot] GomokuTrainer starting (exe dir " + WideToUtf8(ExeDir()) + ")");
  
  std::wstring wv2udf = WebView2UserDataDir();
  
  ClearWebViewCache(wv2udf, "启动");
  // No longer pass nullptr (= Chromium desktop defaults, the most throttled set).
  // Pass the 'no throttling + GPU raster' browser args directly; if those args make environment creation fail
  // (driver / enterprise policy), automatically fall back to defaults so the UI always comes up.
  HRESULT hr = E_FAIL;
  {
    EnvOptions* opt = new EnvOptions(GbWv2BrowserArgs());
    LogMsg("[wv2] env create with args: " + WideToUtf8(opt->args()));
    hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, wv2udf.c_str(), opt, new EnvHandler(true));
    if (FAILED(hr)) {
      char b[24] = {0};
      sprintf_s(b, "0x%08X", (unsigned)hr);
      LogMsg(std::string("[wv2] env create with args FAILED hr=") + b + " -> retry with defaults");
      hr = CreateCoreWebView2EnvironmentWithOptions(nullptr, wv2udf.c_str(), nullptr, new EnvHandler(false));
    }
  }
  LogBoot("wv2 env requested");
  // Engine probing runs in parallel with Chromium cold start: the UI appears first and a slow probe does not block the first screen.
  eng::Init();   // Probe the variant + read back user thread/hash preferences (no spawn; the first ask starts the engine lazily)

  std::thread([] {
    int delays[] = { 2500, 7000, 15000 };
    for (int i = 0; i < 3; i++) {
      Sleep(delays[i]);
      if (!g_running.load()) return;
      BoostWebViewPriority();
    }
  }).detach();
#ifndef GB_REVIEW_APP
  std::thread(HttpHistoryServer).detach();   // Dropping straight into history belongs to the trainer only
#endif
  std::thread(InboxFileWatcher).detach();
#ifdef GB_SUITE_ENGINE
  
  std::thread(EngineWatchdog).detach();
#endif
  if (!argCodeFile.empty()) {
    std::string fm = OpenFileMsgFromPath(argCodeFile);
    if (!fm.empty()) g_pending = fm;
  } else if (!argPayload.empty()) {
    std::string msg = "{\"type\":\"external\",\"payload\":" + JsonQuote(argPayload) + "}";
    g_pending = msg;
  }

  MSG msg;
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  g_running.store(false);
  eng::Shutdown();
  CloseJobHandle();
  
  KillOurChildProcesses("正常关闭");
  // 2026-12-05 (stability fix): the WebView2 cache is no longer cleaned on exit. Cache cleanup runs only before
  // this process starts, before the WebView2 environment is created (no browser process is alive then); deleting it on
  // exit could collide with another live instance and is pointless anyway (startup cleans it by size).
  if (mx) CloseHandle(mx);
  CoUninitialize();
  return 0;
}
