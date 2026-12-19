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
#include <condition_variable>
#include <deque>
#include <map>
#include <intrin.h>   
#include <immintrin.h> 
#include <mutex>
#include <sstream>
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
static std::atomic<int> g_wvFailKind{-1};
// Sandbox downgrade flag. Some antivirus engines block the Chromium renderer
// sandbox: the controller is created, the renderer exits immediately (kind=1)
// and the page never loads; adding --no-sandbox restores PAGE READY at once.
// Always start with the full sandbox and downgrade once only after repeated
// failures exhaust the retry budget, recording the downgrade in the log.
static std::atomic<bool> g_wvNoSandbox{false};
// Deliberate rebuild steps (ladder step 2 rebuild / step 3 downgrade) bypass the
// 3 s throttle in RecoverMainWebView; otherwise the follow-up step a few hundred
// milliseconds later would be swallowed and the downgrade would never happen.
static std::atomic<bool> g_wvRebuildUrgent{false};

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

#define GB_BRAND_NAME L"Meter Gomoku"
#define GB_BRAND_ACCENT L"Meter"
#define GB_BRAND_REVIEW_TITLE L"Review and analyze（Meter Gomoku 4.60）"

static const wchar_t* kRvcCls = L"GbCalcReviewChart";
static const wchar_t* kRvcTitle = L"Chart · " GB_BRAND_NAME L" 4.60";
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

// Persistent per-user data directory (%LOCALAPPDATA%\MeterGomoku). Window positions, UI
// prefs, recognition params and the current game state all live here; %TEMP% is wiped by
// Windows Disk Cleanup and reboots, which is why those settings kept resetting.
static std::wstring PersistDir() {
  wchar_t b[MAX_PATH] = {0};
  std::wstring d;
  if (GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH) && b[0]) d = std::wstring(b) + L"\\MeterGomoku";
  else d = ExeDir();
  CreateDirectoryW(d.c_str(), nullptr);
  return d;
}
// Returns the persistent path for a preference file, migrating the old %TEMP% copy once.
static std::wstring PersistFile(const wchar_t* name, const wchar_t* legacyTmpName) {
  std::wstring f = Join(PersistDir(), name);
  if (!FileExists(f) && legacyTmpName) {
    wchar_t tmp[MAX_PATH] = {0};
    if (GetTempPathW(MAX_PATH, tmp) > 0) {
      std::wstring legacy = Join(std::wstring(tmp), legacyTmpName);
      if (FileExists(legacy)) CopyFileW(legacy.c_str(), f.c_str(), FALSE);
    }
  }
  return f;
}

// Last settings patch pushed by the main window (`mainSync`). localStorage commits lazily
// in WebView2 and the host tears the page down on exit, so a settings change made shortly
// before closing could be lost. Mirror it on disk in the persistent directory and replay it
// after the page has restored its snapshot, so every look/engine/rule setting survives even
// when the localStorage write never landed.
static bool g_mainPatchLoaded = false;
static void EnsureMainPatchLoaded() {
  if (g_mainPatchLoaded) return;
  g_mainPatchLoaded = true;
  FILE* f = _wfopen(PersistFile(L"GomokuTrainer.settings.json", L"GomokuTrainer.settings.json").c_str(), L"rb");
  if (!f) return;
  std::string o;
  char b[4096];
  size_t n;
  while ((n = fread(b, 1, sizeof(b), f)) > 0 && o.size() < (256u << 10)) o.append(b, n);
  fclose(f);
  if (!o.empty() && o[0] == '{') g_mainPatch = o;
}
static void SaveMainPatchToDisk(const std::string& patch) {
  if (patch.empty() || patch[0] != '{' || patch.size() > (256u << 10)) return;
  std::wstring f = PersistFile(L"GomokuTrainer.settings.json", L"GomokuTrainer.settings.json");
  std::wstring tmp = f + L".tmp";
  FILE* fp = _wfopen(tmp.c_str(), L"wb");
  if (!fp) return;
  fwrite(patch.data(), 1, patch.size(), fp);
  fflush(fp);
  fclose(fp);
  if (!MoveFileExW(tmp.c_str(), f.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    FILE* f2 = _wfopen(f.c_str(), L"wb");
    if (f2) { fwrite(patch.data(), 1, patch.size(), f2); fclose(f2); }
    DeleteFileW(tmp.c_str());
  }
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
static std::string Utf8ToAnsi(const std::string& s) {
  std::wstring w = Utf8ToWide(s);
  if (w.empty()) return std::string();
  int n = WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string out((size_t)n, '\0');
  WideCharToMultiByte(CP_ACP, 0, w.c_str(), (int)w.size(), &out[0], n, nullptr, nullptr);
  return out;
}
static std::string AnsiToUtf8(const std::string& s) {
  if (s.empty()) return std::string();
  int n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), nullptr, 0);
  if (n <= 0) return s;
  std::wstring w((size_t)n, L'\0');
  MultiByteToWideChar(CP_ACP, 0, s.c_str(), (int)s.size(), &w[0], n);
  return WideToUtf8(w);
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

// 工作线程可能在主窗关闭/重建 WebView 的同时投递消息。先原子取走并 AddRef，
// 用完再 Release，避免 g_webview 被别的线程 Release 后出现 use-after-free。
static ICoreWebView2* WebviewAcquire() {
  ICoreWebView2* p = reinterpret_cast<ICoreWebView2*>(
      InterlockedCompareExchangePointer(reinterpret_cast<PVOID*>(&g_webview), nullptr, nullptr));
  if (p) p->AddRef();
  return p;
}
static void WebviewReleaseCurrent() {
  ICoreWebView2* p = reinterpret_cast<ICoreWebView2*>(
      InterlockedExchangePointer(reinterpret_cast<PVOID*>(&g_webview), nullptr));
  if (p) p->Release();
}

static void PostToPage(const std::string& json) {
  ICoreWebView2* wv = WebviewAcquire();
  if (!wv) {
    std::lock_guard<std::mutex> lk(g_outboxMtx);
    g_pending = json;
    return;
  }
  std::wstring w = Utf8ToWide(json);
  wv->PostWebMessageAsJson(w.c_str());
  wv->Release();
}

static const UINT_PTR kMainTimerOutbox = 6;
static const UINT_PTR kMainTimerHook = 7;
static const UINT_PTR kMainTimerPrewarmSet = 15;   // pre-create the settings window at boot
static const UINT_PTR kMainTimerTestSetMin = 16;   // GB_TEST_SET_MINIMIZE: minimize the settings window
static const UINT_PTR kMainTimerRecoverWv = 23;    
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

static std::atomic<int> g_syncInterval(200);   static std::atomic<int> g_syncGray(50);        static std::atomic<int> g_syncBlackOff(96);    static std::atomic<int> g_syncWhiteOff(96);    static std::atomic<int> g_syncBlackPct(33);    static std::atomic<int> g_syncWhitePct(33);    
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

/* The outbox is the only way a worker thread can reach the UI thread, so it is flushed by a
   timer. It used to be 1 ms: while the engine streams INFO lines that is a near-busy message
   loop (hundreds of wake-ups per second, each taking the outbox mutex) and it showed up as a
   UI that occasionally stuttered. 5 ms still feels instant and caps the wake-ups at 200/s. */
static void PostToPageSoon(const std::string& json) {
  OutboxPush(g_outboxPage, json);
  if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kMainTimerOutbox, 5, nullptr);
}
static void PostToRvPageSoon(const std::string& json) {
  OutboxPush(g_outboxRv, json);
  if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kMainTimerOutbox, 5, nullptr);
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

// Same, for a fractional field (devicePixelRatio arrives as e.g. 1.75).
static double JsonNumAfter(const std::string& s, const char* key, double defVal) {
  size_t p = s.find(key);
  if (p == std::string::npos) return defVal;
  p += strlen(key);
  while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
  char* end = nullptr;
  double v = strtod(s.c_str() + p, &end);
  return (end && end != s.c_str() + p) ? v : defVal;
}

static bool g_uiDark = true;
static COLORREF g_uiBg = RGB(0x26, 0x27, 0x2a);   
static COLORREF g_uiFg = RGB(0x9a, 0xa0, 0xa6);   
static std::wstring g_uiText = L"加载中…";
static bool g_mainPageShown = false;
static HWND g_splashLayer = nullptr;
static const UINT_PTR kMainTimerSplashTop = 18;
static const UINT_PTR kMainSplashTopIntervalMs = 20;
static const UINT_PTR kMainTimerSplashFade = 21;
static const UINT kMainSplashFadeStepMs = 16;
static const int  kMainSplashFadeStep = 18;
static int g_splashAlpha = 255;
static const UINT_PTR kMainTimerRevealSettle = 20;   static const UINT kMainRevealSettleMs = 300;
static const UINT_PTR kMainTimerPrewarmAll = 22;
static const UINT kMainPrewarmDelayMs = 120;   static const UINT kBootRvPrewarmDelayMs = 400;  static bool g_bootPrewarmStarted = false;
static const UINT_PTR kMainTimerReload = 5;
static const UINT_PTR kMainTimerEval = 8;
static const UINT_PTR kMainTimerTestLink = 10;
static const UINT_PTR kMainTimerTestLinkScan = 11;
static const UINT_PTR kMainTimerTestLinkCheck = 12;         
static const UINT_PTR kMainTimerTestLinkProbe = 13;
static const UINT_PTR kMainTimerTestLinkProbe2 = 14;

static const UINT_PTR kMainTimerSysMem = 9;
static const UINT_PTR kMainTimerRevealFallback = 17;   static const UINT_PTR kMainTimerRetryCtl = 33;         static const UINT_PTR kMainTimerClipWatch = 34;        static const UINT kSysMemIntervalMs = 3000;
static int g_mainReloads = 0;                    
static int g_mainCtrlRebuilds = 0;               
static std::atomic<int> g_dynMinCssW{0};          // page-reported floor: board column + one button row; 0 = use the static default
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

// 识图 dll 兜底用（见 VisDllRecognize）：dll 的 GbvRecognizeJson 要 base64 图，不吃文件路径。
static std::string Base64Encode(const unsigned char* p, size_t n) {
  static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string o;
  o.reserve((n + 2) / 3 * 4);
  for (size_t i = 0; i < n; i += 3) {
    const unsigned v = ((unsigned)p[i] << 16) |
                       ((i + 1 < n) ? ((unsigned)p[i + 1] << 8) : 0u) |
                       ((i + 2 < n) ? (unsigned)p[i + 2] : 0u);
    o.push_back(T[(v >> 18) & 63]);
    o.push_back(T[(v >> 12) & 63]);
    o.push_back((i + 1 < n) ? T[(v >> 6) & 63] : '=');
    o.push_back((i + 2 < n) ? T[v & 63] : '=');
  }
  return o;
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

static std::wstring PickDbPath(HWND owner, bool forSave, const std::wstring& suggested,
                               const std::string& action = "") {
  wchar_t buf[MAX_PATH] = {0};
  wcsncpy(buf, suggested.c_str(), MAX_PATH - 1);
  OPENFILENAMEW ofn = {};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = owner ? owner : g_hwnd;
  const wchar_t* filter = L"棋谱库 (*.db)\0*.db\0所有文件 (*.*)\0*.*\0";
  const wchar_t* defExt = L"db";
  if (action == "importLib" || action == "exportLib") {
    filter = L"弈心库 (*.lib)\0*.lib\0所有文件 (*.*)\0*.*\0";
    defExt = L"lib";
  } else if (action == "exportTxt" || action == "exportTxtAll") {
    filter = L"文本 (*.txt)\0*.txt\0所有文件 (*.*)\0*.*\0";
    defExt = L"txt";
  }
  ofn.lpstrFilter = filter;
  ofn.lpstrFile = buf;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrDefExt = defExt;
  ofn.lpstrTitle = forSave ? L"保存棋谱 / Save database" : L"打开棋谱 / Open database";
  ofn.Flags = (forSave ? (OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST)
                       : OFN_FILEMUSTEXIST) |
              OFN_EXPLORER | OFN_NOCHANGEDIR;
  BOOL ok = forSave ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
  return ok ? std::wstring(buf) : L"";
}

struct DbJob {
  std::string action, path, name, coord;
  std::string mark, label;     int rule = 0;
  // YixinBoard 全套 DB 操作：TVD 写值 / 批量删除类型 / 导出路径。
  int mask = 1, value = 0, depth = 0;
  std::string delType, outPath;
  bool recursive = false;  // YXDELETEDATABASEALL <type>RECURSIVE ...
  int gen = 0;   // page-side database session; echoed back so stale marks can be dropped
};

struct DbProc {
  HANDLE inW = nullptr, outR = nullptr, hProc = nullptr;
  std::wstring tmp, target;
  int rule = -1;
  int count = 0;
  bool writable = false;   
  bool alive() const { return hProc != nullptr; }
  void close() {
    if (hProc) { TerminateProcess(hProc, 0); CloseHandle(hProc); hProc = nullptr; }
    if (inW) { CloseHandle(inW); inW = nullptr; }
    if (outR) { CloseHandle(outR); outR = nullptr; }
    if (!tmp.empty()) { DeleteFileW(tmp.c_str()); tmp.clear(); }
    target.clear(); rule = -1; count = 0; writable = false;
  }
  bool spawn() {
    std::wstring dir = Join(eng::host::EngineDir(), L"rapfi-native");
    std::string variant = eng::GetCaps().variant;
    if (variant.empty()) variant = "avx512vnni";
    std::wstring exe = Join(dir, L"RapfiEngine-" + Utf8ToWide(variant) + L".exe");
    if (!FileExists(exe)) exe = Join(dir, L"RapfiEngine-sse.exe");

    SECURITY_ATTRIBUTES sa = {};
    sa.nLength = sizeof(sa); sa.bInheritHandle = TRUE;
    HANDLE inR = nullptr, outW = nullptr;
    if (!CreatePipe(&inR, &inW, &sa, 0)) return false;
    if (!CreatePipe(&outR, &outW, &sa, 0)) {
      CloseHandle(inR); CloseHandle(inW); inW = nullptr; CloseHandle(outR); outR = nullptr;
      return false;
    }
    SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si); si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = inR; si.hStdOutput = outW; si.hStdError = outW;
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = L"\"" + exe + L"\"";
    std::vector<wchar_t> cbuf(cmd.begin(), cmd.end()); cbuf.push_back(0);
    bool started = CreateProcessW(nullptr, cbuf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                  nullptr, dir.c_str(), &si, &pi) != FALSE;
    CloseHandle(inR); CloseHandle(outW);
    if (!started) {
      CloseHandle(inW); inW = nullptr; CloseHandle(outR); outR = nullptr;
      return false;
    }
    CloseHandle(pi.hThread);
    if (g_job) AssignProcessToJobObject(g_job, pi.hProcess);
    hProc = pi.hProcess;
    return true;
  }
  bool send(const std::string& script) {
    if (!inW || script.empty()) return false;
    DWORD written = 0;
    return WriteFile(inW, script.data(), (DWORD)script.size(), &written, nullptr) != FALSE;
  }
    bool wait(const char* token, DWORD timeoutMs, std::string& lines) {
    std::string pending;
    char rb[8192];
    bool found = false;
    auto consume = [&]() {
      size_t pos;
      while ((pos = pending.find('\n')) != std::string::npos) {
        std::string line = pending.substr(0, pos);
        pending.erase(0, pos + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (lines.size() < 4 * 1024 * 1024) { lines += line; lines += '\n'; }
        if (line.find(token) != std::string::npos) found = true;
      }
    };
    ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < timeoutMs) {
      DWORD avail = 0;
      if (!PeekNamedPipe(outR, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) {
        if (WaitForSingleObject(hProc, 30) == WAIT_OBJECT_0) {
          while (PeekNamedPipe(outR, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD n = 0; avail = avail > (DWORD)sizeof(rb) ? (DWORD)sizeof(rb) : avail;
            if (!ReadFile(outR, rb, avail, &n, nullptr) || !n) break;
            pending.append(rb, n);
          }
          consume();  // 子进程可能写完 token 立刻退出，尾包也要判定成功
          break;
        }
        Sleep(2);   // 让出 CPU：空转等 120s 会把整个主线程拖慢
        continue;
      }
      DWORD n = 0, want = avail > (DWORD)sizeof(rb) ? (DWORD)sizeof(rb) : avail;
      if (!ReadFile(outR, rb, want, &n, nullptr) || !n) break;
      pending.append(rb, n);
      size_t pos;
      while ((pos = pending.find('\n')) != std::string::npos) {
        std::string line = pending.substr(0, pos);
        pending.erase(0, pos + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (lines.size() < 4 * 1024 * 1024) { lines += line; lines += '\n'; }
        if (line.find(token) != std::string::npos) found = true;
      }
      if (found) break;
    }
    return found;
  }
};

static std::wstring DbAsciiTempPath() {
  wchar_t buf[MAX_PATH] = {0};
  DWORD n = GetTempPathW(MAX_PATH, buf);
  std::wstring base = (n && n < MAX_PATH) ? std::wstring(buf) : std::wstring(L"C:\\Windows\\Temp\\");
  for (wchar_t c : base) if (c > 127) { base = L"C:\\Windows\\Temp\\"; break; }
  static std::atomic<int> seq{0};
    return base + L"gbcalc-db-" + std::to_wstring(GetCurrentProcessId()) +
         L"-" + std::to_wstring(GetTickCount64()) + L"-" + std::to_wstring(++seq) + L".db";
}

/* YixinBoard 把打开的库同时交给搜索引擎（Rapfi setDatabase 会 attach 到 Engine）。
   我们给主引擎一份稳定的 ASCII 镜像：中文真路径不能直发，且查询 worker 的临时库
   每次重载都会换名字，主引擎必须一直指着同一份文件。 */
static std::wstring DbEngineBookPath() {
  wchar_t buf[MAX_PATH] = {0};
  DWORD n = GetTempPathW(MAX_PATH, buf);
  std::wstring base = (n && n < MAX_PATH) ? std::wstring(buf) : std::wstring(L"C:\\Windows\\Temp\\");
  for (wchar_t c : base) if (c > 127) { base = L"C:\\Windows\\Temp\\"; break; }
  return base + L"gbcalc-engine-book-" + std::to_wstring(GetCurrentProcessId()) + L".db";
}

/* 与 Rapfi YXDBStorage::flush() 的 num_backups_on_save=2 同款轮转：
   _bak2 <- _bak1 <- 当前文件，然后当前文件才被新库替换。 */
static void DbRotateBackups(const std::wstring& target) {
  if (!FileExists(target)) return;
  size_t slash = target.find_last_of(L"\\/");
  size_t dot = target.find_last_of(L'.');
  bool hasExt = (dot != std::wstring::npos && (slash == std::wstring::npos || dot > slash));
  std::wstring stem = hasExt ? target.substr(0, dot) : target;
  std::wstring ext = hasExt ? target.substr(dot) : std::wstring();
  for (int i = 2; i >= 1; --i) {
    std::wstring from = (i == 1) ? target : (stem + L"_bak" + std::to_wstring(i - 1) + ext);
    std::wstring to = stem + L"_bak" + std::to_wstring(i) + ext;
    DeleteFileW(to.c_str());
    MoveFileExW(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
  }
}

static void DbPublishEngineBook(const std::wstring& target, int rule) {
  std::wstring mirror = DbEngineBookPath();
  DeleteFileW(mirror.c_str());
  if (!CopyFileW(target.c_str(), mirror.c_str(), FALSE)) {
    LogMsg("[db] engine book mirror failed err=" + std::to_string(GetLastError()));
    return;
  }
  eng::BookAttach(WideToUtf8(mirror), rule, true);
}

static void DbDetachEngineBook() {
  eng::BookAttach("", 0, true);
  DeleteFileW(DbEngineBookPath().c_str());
}

static void DbPostResult(const DbJob& j, bool ok, int n, const std::string& msg) {
  std::wstring wp = Utf8ToWide(j.path);
  size_t slash = wp.find_last_of(L"\\/");
  std::wstring file = (slash == std::wstring::npos) ? wp : wp.substr(slash + 1);
      LogMsg("[db] result action=" + j.action + " ok=" + (ok ? "1" : "0") +
         " n=" + std::to_string(n) + " file=" + WideToUtf8(file) +
         (msg.empty() ? "" : (" err=" + msg.substr(0, 160))));
  PostToPageSoon(std::string("{\"type\":\"dbResult\",\"action\":") + JsonQuote(j.action) +
             ",\"ok\":" + (ok ? "true" : "false") +
             ",\"gen\":" + std::to_string(j.gen) +
             ",\"rule\":" + std::to_string(j.rule) +
             ",\"path\":" + JsonQuote(j.path) +
             ",\"file\":" + JsonQuote(WideToUtf8(file)) +
             ",\"name\":" + JsonQuote(j.name) +
             ",\"n\":" + std::to_string(n) +
             ",\"msg\":" + JsonQuote(ok ? "" : msg.substr(0, 240)) + "}");
}

static bool DbLoad(DbProc& proc, const std::wstring& target, int rule, bool readonly,
                   int& count, std::string& err) {
  proc.close();
  LogMsg("[db] load begin rule=" + std::to_string(rule) + " ro=" + (readonly ? "1" : "0") +
         " target=" + WideToUtf8(target));
  std::wstring tmp = DbAsciiTempPath();
  if (target.empty()) { err = "empty path"; return false; }
  if (!CopyFileW(target.c_str(), tmp.c_str(), FALSE)) {
    DWORD why = GetLastError();
    if (why == ERROR_FILE_NOT_FOUND) {
            DeleteFileW(tmp.c_str());
    } else if (why == ERROR_FILE_EXISTS || why == ERROR_ALREADY_EXISTS) {
      DeleteFileW(tmp.c_str());
      if (!CopyFileW(target.c_str(), tmp.c_str(), FALSE)) {
        err = "copy retry failed"; proc.close(); return false;
      }
    } else {
      err = "copy failed:" + std::to_string(why);
      proc.close(); return false;
    }
  }
  if (!proc.spawn()) { err = "engine start failed"; DeleteFileW(tmp.c_str()); return false; }
  std::string script = "START 15\nINFO DATABASE_READONLY " + std::string(readonly ? "1" : "0") +
                       "\nINFO RULE " + std::to_string(rule) +
                       "\nYXSETDATABASE " + WideToUtf8(tmp) + "\n";
    bool creating = !FileExists(target);
  std::string out;
  const char* token = creating ? "Opening yixin database" : "Loaded Yixin database";
  if (!proc.send(script) || !proc.wait(token, 120000, out)) {
    err = out.empty() ? "database load timeout" : out.substr(0, 200);
    LogMsg("[db] load failed: " + err.substr(0, 200));
    proc.close(); DeleteFileW(tmp.c_str()); return false;
  }
  LogMsg("[db] load done out=" + out.substr(0, 200));
  count = 0;
  size_t p = out.find("Loaded Yixin database (");
  if (p != std::string::npos) {
    p += std::string("Loaded Yixin database (").size();
    count = std::atoi(out.c_str() + p);
  }
  proc.tmp = tmp; proc.target = target; proc.rule = rule; proc.count = count;
  proc.writable = !readonly;
  return true;
}

/* YixinDB 的 key 里带着 rule，同一本库在错误规则下查询会「什么都查不到」。
   参考 Rapfi/YixinBoard 的做法：打开后对 0/1/2 三种规则各查一次根节点，
   按「带 boardText 的点数 × 1000 + 子节点数」打分，得分最高的就是库规则。 */
static int DbProbeRule(DbProc& proc, const std::string& coord) {
  int bestRule = -1, bestScore = -1;
  for (int r = 0; r <= 2; ++r) {
    std::string script = "INFO RULE " + std::to_string(r) + "\nYXQUERYDATABASEALL " +
                         (coord.empty() ? std::string() : coord + " ") + "DONE\n";
    std::string out;
    if (!proc.send(script) || !proc.wait("DATABASE DONE", 8000, out)) continue;
    int lines = 0, texts = 0;
    std::istringstream in(out);
    std::string line;
    while (std::getline(in, line)) {
      size_t p = line.find("MESSAGE DATABASE ");
      if (p == std::string::npos) continue;
      std::string rest = line.substr(p + std::string("MESSAGE DATABASE ").size());
      if (rest.compare(0, 4, "DONE") == 0 || rest.compare(0, 7, "REFRESH") == 0) continue;
      lines++;
      std::istringstream ss(rest);
      int a = 0, b = 0, c = 0, d = 0, e = 0, f = 0, g = 0;
      if (!(ss >> a >> b >> c >> d >> e >> f >> g)) continue;
      std::string tail;
      std::getline(ss, tail);
      while (!tail.empty() && tail[0] == ' ') tail.erase(tail.begin());
      size_t z = tail.find('\0');
      if (z != std::string::npos) tail.resize(z);
      if (!tail.empty()) texts++;
    }
    int score = texts * 1000 + lines;
    if (score > bestScore) { bestScore = score; bestRule = r; }
  }
  if (bestRule < 0) bestRule = 0;
  // 探测循环最后一条 INFO RULE 2 会留在引擎里；收尾恢复，否则后续查询用错规则。
  proc.send("INFO RULE " + std::to_string(bestRule) + "\n");
  return bestRule;
}

static void DbPostMarks(const DbJob& j, const std::string& lines) {
  std::string json = "{\"type\":\"dbMarks\",\"gen\":" + std::to_string(j.gen) + ",\"marks\":[";
  bool first = true;
  std::istringstream in(lines);
  std::string line;
  while (std::getline(in, line)) {
    size_t p = line.find("MESSAGE DATABASE ");
    if (p == std::string::npos) continue;
    std::string rest = line.substr(p + std::string("MESSAGE DATABASE ").size());
    if (rest.compare(0, 4, "DONE") == 0) continue;
    std::istringstream ss(rest);
    int x = -1, y = -1, label = 0, val = 0, depth = 0, bound = 0, hasCmt = 0;
    if (!(ss >> x >> y >> label >> val >> depth >> bound >> hasCmt)) continue;
    if (x < 0 || x >= 15 || y < 0 || y >= 15) continue;
    std::string text;
    std::getline(ss, text);
    while (!text.empty() && text[0] == ' ') text.erase(text.begin());
    size_t z = text.find('\0');
    if (z != std::string::npos) text.resize(z);
            bool hasHi = false;
    for (unsigned char c : text) if (c >= 0x80) { hasHi = true; break; }
    if (hasHi) text = AnsiToUtf8(text);
    if (text.empty() && label >= 0) {
            unsigned int lv = (unsigned int)label;
      for (int sh = 24; sh >= 0; sh -= 8) {
        char c = (char)((lv >> sh) & 0xff);
        if (c && c >= 32 && c < 127) text.push_back(c);
      }
    }
    if (text.size() > 8) text.resize(8);
    if (text.empty()) continue;
    if (!first) json += ','; first = false;
    json += "{\"x\":" + std::to_string(x) + ",\"y\":" + std::to_string(14 - y) +
            ",\"t\":" + JsonQuote(text) + "}";
  }
  json += "]}";
  PostToPageSoon(json);
}

static std::mutex g_dbQueueMtx;
static std::condition_variable g_dbQueueCv;
static std::deque<DbJob> g_dbQueue;

static void DbWorkerLoop() {
  DbProc proc;
  while (true) {
    DbJob j;
    {
      std::unique_lock<std::mutex> lk(g_dbQueueMtx);
      g_dbQueueCv.wait(lk, [] { return !g_dbQueue.empty(); });
      j = g_dbQueue.front(); g_dbQueue.pop_front();
    }
    std::wstring target = Utf8ToWide(j.path);

    if (j.action == "clear") {
      DbDetachEngineBook();
      proc.close();
      PostToPageSoon("{\"type\":\"dbCleared\",\"gen\":" + std::to_string(j.gen) + "}");
      continue;
    }
    if (j.action == "query") {
      if (!proc.alive()) { DbPostMarks(j, ""); continue; }
      std::string out;
      bool ok = proc.send("YXQUERYDATABASEALL " + j.coord + " DONE\n") &&
                proc.wait("DATABASE DONE", 8000, out);
      DbPostMarks(j, ok ? out : "");
      continue;
    }

    // YixinBoard: yxquerydatabaseone / yxquerydatabasetext。回包走 dbInfo，
    // 由页面把局面值或注释显示在状态行，不挂到棋盘标注层。
    if (j.action == "queryOne" || j.action == "queryText" || j.action == "queryAllText") {
      if (!proc.alive() || proc.target != target || proc.rule != j.rule) {
        int c = 0; std::string e;
        if (!DbLoad(proc, target, j.rule, true, c, e)) { DbPostResult(j, false, 0, e); continue; }
      }
      bool one = (j.action == "queryOne");
      // YXQUERYDATABASEALLT = queryDatabaseAll + queryDatabaseText(getPosition=false)，
      // 先吐局面标注再给一条 DATABASE TEXT "<全库文本>"，所以 token 仍是 DATABASE TEXT。
      const char* cmdName = (j.action == "queryAllText") ? "YXQUERYDATABASEALLT "
                            : (one ? "YXQUERYDATABASEONE " : "YXQUERYDATABASETEXT ");
      std::string out;
      bool ok = proc.send(std::string(cmdName) + j.coord + " DONE\n") &&
                proc.wait(one ? "DATABASE ONE" : "DATABASE TEXT",
                          (j.action == "queryAllText") ? 20000 : 8000, out);
      if (!ok) { DbPostResult(j, false, 0, "query failed"); continue; }
      std::string key = one ? "MESSAGE DATABASE ONE " : "MESSAGE DATABASE TEXT ";
      size_t p = out.find(key);
      std::string rest = (p == std::string::npos) ? std::string() : out.substr(p + key.size());
      while (!rest.empty() && rest[0] == ' ') rest.erase(rest.begin());
      if (!one) {
        while (rest.size() >= 2 && rest.front() == '"' && rest.back() == '"')
          rest = rest.substr(1, rest.size() - 2);
        bool hi = false;
        for (unsigned char c : rest) if (c >= 0x80) { hi = true; break; }
        if (hi) rest = AnsiToUtf8(rest);
      }
      PostToPageSoon("{\"type\":\"dbInfo\",\"gen\":" + std::to_string(j.gen) +
                     ",\"kind\":" + JsonQuote(j.action) +
                     ",\"text\":" + JsonQuote(rest) + "}");
      continue;
    }

    // YixinBoard: yxedittvddatabase / yxedittextdatabase / yxdeletedatabaseone|all。
    // 写完必须落盘真路径、轮转备份、再让主引擎重新挂库。
    if (j.action == "editComment" || j.action == "editTVD" ||
        j.action == "deleteOne" || j.action == "deleteAll") {
      int cnt = 0; std::string e;
      bool have = proc.alive() && proc.target == target && proc.rule == j.rule &&
                  proc.writable && !proc.tmp.empty();
      if (!have && !DbLoad(proc, target, j.rule, false, cnt, e)) {
        DbPostResult(j, false, 0, e); continue;
      }
      std::string script;
      std::string pos = j.coord.empty() ? std::string() : (j.coord + " ");
      if (j.action == "editComment") {
        script = "YXEDITTEXTDATABASE \"" + Utf8ToAnsi(j.label) + "\" " + pos + "DONE\n";
      } else if (j.action == "editTVD") {
        std::string lab = j.label.empty() ? std::string("W") : j.label;
        script = "YXEDITTVDDATABASE " + std::to_string(j.mask > 0 ? j.mask : 1) + " " +
                 lab + " " + std::to_string(j.value) + " " + std::to_string(j.depth) +
                 "\n" + pos + "DONE\n";
      } else if (j.action == "deleteOne") {
        script = "YXDELETEDATABASEONE " + pos + "DONE\n";
      } else {
        // Rapfi: YXDELETEDATABASEALL <type>[RECURSIVE] <pos>DONE
        // RECURSIVE 让不匹配记录的后续分支也不再遍历（NoDeleteRecursive）。
        std::string typ = j.delType;
        if (j.recursive && !typ.empty()) typ += "RECURSIVE";
        script = "YXDELETEDATABASEALL " +
                 (typ.empty() ? std::string() : (typ + " ")) + pos + "DONE\n";
      }
      script += "YXSAVEDATABASE\n";
      std::string out;
      bool ok = proc.send(script) && proc.wait("DATABASE SAVE DONE", 30000, out);
      if (ok) { DbRotateBackups(target);
        ok = MoveFileExW(proc.tmp.c_str(), target.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE; }
      if (!ok) { DbPostResult(j, false, 0, out.empty() ? "db edit failed" : out.substr(0, 200));
                 proc.close(); continue; }
      proc.tmp.clear();
      DbLoad(proc, target, j.rule, true, cnt, e);
      DbPublishEngineBook(target, j.rule);
      DbPostResult(j, true, 0, "");
      continue;
    }

    // YixinBoard: yxdbtotxt / yxdbtolib / yxdbtsplit. The engine accepts narrow-char
    // paths only; write an ASCII temporary file and copy it to the user-selected
    // path with CopyFileW.
    if (j.action == "exportTxt" || j.action == "exportTxtAll" ||
        j.action == "exportLib" || j.action == "split") {
      if (!proc.alive() || proc.target != target || proc.rule != j.rule) {
        int c = 0; std::string e;
        if (!DbLoad(proc, target, j.rule, true, c, e)) { DbPostResult(j, false, 0, e); continue; }
      }
      std::wstring outPath = Utf8ToWide(j.outPath.empty() ? j.path : j.outPath);
      std::wstring tmp = DbAsciiTempPath();
      std::string cmd, token;
      if (j.action == "exportTxt") { cmd = "YXDBTOTXT "; token = "Wrote "; }
      else if (j.action == "exportTxtAll") { cmd = "YXDBTOTXTALL "; token = "Wrote "; }
      else if (j.action == "exportLib") { cmd = "YXDBTOLIB "; token = "Exported "; }
      else { cmd = "YXDBSPLIT "; token = "Write "; }
      std::string out;
      bool ok = proc.send(cmd + WideToUtf8(tmp) + "\n") &&
                proc.wait(token.c_str(), 120000, out);
      if (ok) ok = CopyFileW(tmp.c_str(), outPath.c_str(), FALSE) != FALSE;
      DeleteFileW(tmp.c_str());
      DbPostResult(j, ok, 0, ok ? "" : (out.empty() ? "export failed" : out.substr(0, 200)));
      continue;
    }

    // YixinBoard: yxlibtodb / yxdbmerge。导入后必须落盘 + 轮转备份 + 主引擎重挂。
    if (j.action == "importLib" || j.action == "merge") {
      int cnt = 0; std::string e;
      bool have = proc.alive() && proc.target == target && proc.rule == j.rule &&
                  proc.writable && !proc.tmp.empty();
      if (!have && !DbLoad(proc, target, j.rule, false, cnt, e)) {
        DbPostResult(j, false, 0, e); continue;
      }
      std::wstring src = Utf8ToWide(j.outPath.empty() ? j.path : j.outPath);
      std::wstring tmp = DbAsciiTempPath();
      if (!CopyFileW(src.c_str(), tmp.c_str(), FALSE)) {
        DbPostResult(j, false, 0, "lib copy failed"); continue;
      }
      bool imp = (j.action == "importLib");
      std::string out;
      bool ok = proc.send(std::string(imp ? "YXLIBTODB " : "YXDBMERGE ") +
                          WideToUtf8(tmp) + "\n") &&
                proc.wait(imp ? "Imported " : "Merged ", 120000, out);
      DeleteFileW(tmp.c_str());
      if (ok) ok = proc.send("YXSAVEDATABASE\n") &&
                   proc.wait("DATABASE SAVE DONE", 30000, out);
      if (ok) { DbRotateBackups(target);
        ok = MoveFileExW(proc.tmp.c_str(), target.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE; }
      if (!ok) { DbPostResult(j, false, 0, out.empty() ? "import failed" : out.substr(0, 200));
                 proc.close(); continue; }
      proc.tmp.clear();
      DbLoad(proc, target, j.rule, true, cnt, e);
      DbPublishEngineBook(target, j.rule);
      DbPostResult(j, true, 0, "");
      continue;
    }

            if (j.action == "annot") {
      if (j.mark.empty() || j.label.empty()) { DbPostResult(j, false, 0, "empty mark"); continue; }
      if (!(proc.alive() && proc.target == target && proc.rule == j.rule && proc.writable)) {
        int cnt = 0; std::string e;
        if (!DbLoad(proc, target, j.rule, false, cnt, e)) { DbPostResult(j, false, 0, e); continue; }
      }
      std::string gbk = Utf8ToAnsi(j.label);
      std::string pos = j.coord.empty() ? std::string() : (j.coord + " ");
      std::string script = "YXEDITLABELDATABASE " + j.mark + " " + gbk + "\n" +
                           pos + "DONE\nYXSAVEDATABASE\n";
      std::string out;
      bool ok = proc.send(script) && proc.wait("DATABASE SAVE DONE", 30000, out);
      if (ok) DbRotateBackups(target); if (ok) ok = MoveFileExW(proc.tmp.c_str(), target.c_str(),
                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
      if (!ok) { DbPostResult(j, false, 0, out.empty() ? "annot failed" : out.substr(0, 200));
                 proc.close(); continue; }
      proc.tmp.clear();
      int cnt = 0; std::string e;
      DbLoad(proc, target, j.rule, true, cnt, e);
      DbPublishEngineBook(target, j.rule);
      DbPostResult(j, true, 0, "");
      continue;
    }

    int n = 0;
    std::string err;
    if (j.action == "open") {
      int count = 0;
      if (proc.alive() && proc.target == target && proc.rule == j.rule) {
        count = proc.count;
      } else {
        if (!DbLoad(proc, target, j.rule, true, count, err)) {
          DbPostResult(j, false, 0, err); continue;
        }
      }
      // 探测库本身使用的规则，探测到不同规则就用它重新装载（汉字标注全靠这个）。
      int realRule = DbProbeRule(proc, "");
      if (realRule >= 0 && realRule != j.rule) {
        int n2 = 0; std::string e2;
        if (DbLoad(proc, target, realRule, true, n2, e2)) {
          count = n2; j.rule = realRule;
        }
      }
      // 与 YixinBoard 的 setDatabase 对齐：主搜索引擎也挂上这本库，查库着法参与搜索。
      DbPublishEngineBook(target, j.rule);
      DbPostResult(j, true, count, "");
      continue;
    }

    if (j.action == "new") {
      DeleteFileW(target.c_str());         int count = 0;
      if (!DbLoad(proc, target, j.rule, false, count, err)) { DbPostResult(j, false, 0, err); continue; }
      std::string out;
      bool ok = proc.send("YXSAVEDATABASE\n") && proc.wait("DATABASE SAVE DONE", 30000, out);
      if (ok) DbRotateBackups(target); if (ok) ok = MoveFileExW(proc.tmp.c_str(), target.c_str(),
                               MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
      if (!ok) { DbPostResult(j, false, 0, "save failed"); proc.close(); continue; }
      proc.tmp.clear();
            DbLoad(proc, target, j.rule, true, count, err);
      DbPublishEngineBook(target, j.rule);
      DbPostResult(j, true, 0, "");
      continue;
    }

        std::vector<std::string> pts;
    std::istringstream iss(j.coord);
    std::string one;
    while (iss >> one) if (!one.empty()) pts.push_back(one);
    n = (int)pts.size();
    if (!n) { DbPostResult(j, false, 0, "empty"); continue; }
    if (!(proc.alive() && proc.target == target && proc.rule == j.rule && !proc.tmp.empty())) {
      int count = 0;
      if (!DbLoad(proc, target, j.rule, false, count, err)) { DbPostResult(j, false, 0, err); continue; }
    }
    std::string script = "INFO DATABASE_READONLY 0\n";
    std::string prefix;
    for (int i = 0; i < n; ++i) {
      prefix += (i ? " " : "") + pts[i];
      script += "YXEDITTEXTDATABASE \"" + j.name + "\" " + prefix + " DONE\n";
    }
    script += "YXSAVEDATABASE\n";
    std::string out;
    bool ok = proc.send(script) && proc.wait("DATABASE SAVE DONE", 30000, out);
    if (ok) DbRotateBackups(target); if (ok) ok = MoveFileExW(proc.tmp.c_str(), target.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
    if (!ok) { DbPostResult(j, false, 0, out.empty() ? "save failed" : out.substr(0, 200)); continue; }
    proc.tmp.clear();
    proc.send("INFO DATABASE_READONLY 1\n");
    DbPublishEngineBook(target, j.rule);
    DbPostResult(j, true, n, "");
  }
}

static void DbQueuePush(const DbJob& j) {
  {
    std::lock_guard<std::mutex> lk(g_dbQueueMtx);
    g_dbQueue.push_back(j);
  }
  g_dbQueueCv.notify_one();
  static std::once_flag once;
  std::call_once(once, [] { std::thread t(DbWorkerLoop); t.detach(); });
}

static void DbOpFromPage(const std::string& s) {
  DbJob j;
  j.action = JsonStrAfter(s, "\"action\":");
  j.path = JsonStrAfterDecoded(s, "\"path\":");
  j.name = JsonStrAfterDecoded(s, "\"name\":");
  j.coord = JsonStrAfterDecoded(s, "\"coord\":");
  j.mark = JsonStrAfterDecoded(s, "\"mark\":");
  j.label = JsonStrAfterDecoded(s, "\"label\":");
  j.mask = JsonIntAfter(s, "\"mask\":");   if (j.mask <= 0) j.mask = 1;
  j.value = JsonIntAfter(s, "\"value\":");
  j.depth = JsonIntAfter(s, "\"depth\":");
  j.delType = JsonStrAfterDecoded(s, "\"delType\":");
  j.outPath = JsonStrAfterDecoded(s, "\"outPath\":");
  j.recursive = s.find("\"recursive\":true") != std::string::npos;
  j.rule = JsonIntAfter(s, "\"rule\":");
  if (j.rule < 0 || j.rule > 2) j.rule = 0;
  j.gen = JsonIntAfter(s, "\"gen\":");
  if (j.gen < 0) j.gen = 0;
  DbQueuePush(j);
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
      if (ext != L".tsv" && ext != L".sgf") continue;         bool analyzed = false;
      int rule = -1;
      std::string head = BatchReadSmall(Join(dir, fn), 4096);
      if (ext == L".tsv") {
        analyzed = head.find("已分析") != std::string::npos ||
                   head.find("Analyzed") != std::string::npos;
      } else {
        if (head.find("RU[Renju]") != std::string::npos) rule = 2;
        else if (head.find("RU[Overline]") != std::string::npos ||
                 head.find("RU[Long]") != std::string::npos) rule = 1;
        else if (head.find("RU[") != std::string::npos) rule = 0;
      }
                  std::string src, group;
      size_t sp = head.find("#METER_SRC:"), gp = head.find("#METER_FILE:");
      if (sp != std::string::npos) {
        sp += 11;
        size_t e = head.find_first_of("\r\n", sp);
        src = head.substr(sp, e == std::string::npos ? std::string::npos : e - sp);
        if (src != "trainer" && src != "review" && src != "code") src.clear();
      }
      if (gp != std::string::npos) {
        gp += 12;
        size_t e = head.find_first_of("\r\n", gp);
        group = head.substr(gp, e == std::string::npos ? std::string::npos : e - gp);
        while (!group.empty() && group[group.size()-1] == ' ') group.resize(group.size()-1);
      }
      if (count) items += ",";
      items += "{\"date\":" + JsonQuote(WideToUtf8(d)) +
               ",\"name\":" + JsonQuote(WideToUtf8(fn)) +
               ",\"analyzed\":" + (analyzed ? "true" : "false") +
               ",\"sgf\":" + (ext == L".sgf" ? "true" : "false") +
               ",\"rule\":" + std::to_string(rule) +
               ",\"src\":" + JsonQuote(src) + ",\"file\":" + JsonQuote(group) + "}";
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
  if (!BatchDateOk(wdate)) {       LogMsg("[batch] history read rejected: bad date");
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
static void SaveSgfFromPage(const std::string& s, HWND owner) {
  std::string name = JsonStrAfterDecoded(s, "\"name\":");
  std::string data = JsonStrAfterDecoded(s, "\"data\":");
  bool wantMap = s.find("\"map\":true") != std::string::npos;
    bool quiet = s.find("\"quiet\":true") != std::string::npos;
    bool onlyMap = s.find("\"onlyMap\":true") != std::string::npos;
  if (quiet || onlyMap) wantMap = true;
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
    if (quiet && !onlyMap && !name.empty()) {
            std::wstring wname = Utf8ToWide(name);
      if (wname.find(L'/') == std::wstring::npos) {
        std::wstring cand = Join(dir, BatchSafeName(wname));
        if (WriteUtf8NoBom(cand, data)) mapped = WideToUtf8(BatchSafeName(wname));
      }
    }
    if (mapped.empty()) {
      for (int n = 1; n < 1000; n++) {
        wchar_t fn[160];
        if (n == 1) swprintf_s(fn, L"%s.sgf", base);
        else swprintf_s(fn, L"%s(%d).sgf", base, n);
        std::wstring cand = Join(dir, fn);
        if (GetFileAttributesW(cand.c_str()) != INVALID_FILE_ATTRIBUTES) continue;
        if (WriteUtf8NoBom(cand, data)) mapped = WideToUtf8(fn);
        break;
      }
    }
    LogMsg("[sgf] mapped trainer history: " + mapped);
  }
  std::wstring path;
  char tv[1024] = {0};
  DWORD tn = GetEnvironmentVariableA("GB_TEST_SAVE_SGF", tv, sizeof(tv));
  if (quiet || onlyMap) {
      } else if (tn > 0 && tn < sizeof(tv)) path = Utf8ToWide(tv);
  else path = PickSavePathAs(Utf8ToWide(name), owner,
                             L"SGF 棋谱 (*.sgf)\0*.sgf\0所有文件 (*.*)\0*.*\0",
                             L"sgf", L"保存 SGF 棋谱 / Save SGF");
  bool saved = false;
  if (!path.empty()) {
    saved = WriteUtf8NoBom(path, data);
    LogMsg(std::string("[sgf] saved: ") + (saved ? "ok " : "failed ") + WideToUtf8(path));
  } else if (!quiet && !onlyMap) {
    LogMsg("[sgf] save dialog cancelled by user");
  }
  PostToPage(std::string("{\"type\":\"sgfSaved\",\"ok\":") +
             ((saved || !mapped.empty()) ? "true" : "false") +
             ",\"name\":" + JsonQuote(name) +
             ",\"mapped\":" + JsonQuote(mapped) + "}");
}

static void SaveJsonFromPage(const std::string& s, HWND owner) {
  std::string name = JsonStrAfterDecoded(s, "\"name\":");
  std::string data = JsonStrAfterDecoded(s, "\"data\":");
  if (name.empty()) name = "puzzles.json";
  std::wstring path = PickSavePathAs(Utf8ToWide(name), owner,
                                     L"JSON 题库 (*.json)\0*.json\0所有文件 (*.*)\0*.*\0",
                                     L"json", L"导出题库 JSON / Export puzzle JSON");
  bool ok = false;
  if (!path.empty()) ok = WriteUtf8NoBom(path, data);
  LogMsg(std::string("[json] export ") + (ok ? "ok: " : "failed/cancelled: ") + WideToUtf8(path));
  PostToPage(std::string("{\"type\":\"jsonSaved\",\"ok\":") + (ok ? "true" : "false") +
             ",\"path\":" + JsonQuote(WideToUtf8(path)) + "}");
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

// Device pixels per CSS pixel measured from the page itself (clientWidth/innerWidth,
// stored as thousandths; 0 = not measured yet). Kept only as a fallback: the sample is
// taken when the message ARRIVES, and a drag moves the window between the page's
// measurement and the host's GetClientRect, so the ratio wandered between 1.79 and 2.0
// for one and the same window. A ratio ~8% too small converts the CSS floor to a size
// the window may legally shrink below - the last key then hangs outside the client area.
static std::atomic<int> g_pxPerCssMilli{ 0 };
// One place that answers "how many device pixels is one CSS pixel", in thousandths.
// Base is the window DPI - a constant for a given monitor, so the floor never breathes
// while the window is dragged. The page's devicePixelRatio is only used when it is
// LARGER: that means the WebView lays out at a finer scale than the window DPI (per
// monitor switch, or an explicit zoom), and mapping the CSS floor with the smaller DPI
// value would let the window shrink until the last key hangs outside the client area.
// A too-large ratio can only stop the window a little early, which is harmless.
static int GbCssMilli(HWND h) {
  int dpi = GbDpiFor(h) * 1000 / 96;
  int page = g_pxPerCssMilli.load();
  return page > dpi ? page : dpi;
}
static int GbCssToPx(HWND h, int css) {
  return (int)((long long)css * GbCssMilli(h) / 1000);
}

// Window frame (non-client area) in device pixels. The UI reports a floor for the
// CLIENT width, while ptMinTrackSize / SetWindowPos take the whole window: without
// adding the frame back the client ends up narrower than the button row and the
// keys get clipped on both sides instead of the window stopping.
static int GbFrameW(HWND h) {
  if (!h || !IsWindow(h)) return 0;
  RECT wr = {}, cr = {};
  if (!GetWindowRect(h, &wr) || !GetClientRect(h, &cr)) return 0;
  int d = (wr.right - wr.left) - (cr.right - cr.left);
  return d > 0 ? d : 0;
}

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

static std::atomic<int> g_visRcGray(50);        static std::atomic<int> g_visRcBlackOff(96);    static std::atomic<int> g_visRcWhiteOff(96);    static std::atomic<int> g_visRcBlackPct(33);    static std::atomic<int> g_visRcWhitePct(33);    
static std::wstring VisRecogPrefFile() {
  return PersistFile(L"GomokuTrainer.visrecog", L"GomokuTrainer.visrecog");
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

static bool VisionScanScreen(const std::string& body, std::string& out);   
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

static bool VisionScanScreen(const std::string& body, std::string& out) {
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

// ★ 进程内识图（dll）——安全软件拦子进程时的兜底路径。
// 为什么需要：GomokuVision.exe 要抓屏/读屏，在 360、火绒这类 HIPS 眼里是"屏幕监控"，
// 常驻服务和一次性 spawn 都可能被拦；一旦被拦，识图功能就整块失效。
// 而 GomokuVision.dll 是静态链 OpenCV 的独立产物（Vision/ 目录下没有别的 dll，实测可单独加载），
// 它和 exe 走同一条 scanOnce(forceSync)，读子口径一致；同进程调用不创建新进程、不碰屏幕，
// 是最不容易被拦的路径。定位：**只在命名管道失败后**才加载，正常路径一行不受影响。
static bool VisDllRecognize(const std::vector<unsigned char>& img, int boardSize, bool nosnap,
                            const std::string& recogJson, bool scanMode, std::string& out) {
  typedef int (*RecogFn)(const char*, int, char*, int);
  typedef int (*ScanFn)(const char*, int, int, char*, int);
  static HMODULE mod = nullptr;
  static RecogFn pRecog = nullptr;
  static ScanFn  pScan = nullptr;
  static bool tried = false;
  if (!tried) {
    tried = true;
    std::wstring p = Join(Join(ExeDir(), L"Vision"), L"GomokuVision.dll");
    mod = LoadLibraryW(p.c_str());
    if (!mod) {
      LogMsg("[vis] dll fallback: LoadLibrary failed err=" + std::to_string((int)GetLastError()));
      return false;
    }
    pRecog = (RecogFn)GetProcAddress(mod, "GbvRecognizeJson");
    pScan  = (ScanFn)GetProcAddress(mod, "GbvScanImage");
    LogMsg(std::string("[vis] dll fallback ready (recog=") + (pRecog ? "1" : "0") +
           ", scan=" + (pScan ? "1" : "0") + ")");
  }
  if (img.empty()) return false;
  std::vector<char> buf((size_t)1 << 18);          // 256 KB：识图 JSON 通常 << 100 KB
  int r = 0;
  if (scanMode) {
    if (!pScan) return false;
    r = pScan((const char*)img.data(), (int)img.size(), 1, buf.data(), (int)buf.size());
    if (r < 0 && -r >= (int)buf.size()) {
      buf.resize((size_t)(-r) + 64);
      r = pScan((const char*)img.data(), (int)img.size(), 1, buf.data(), (int)buf.size());
    }
  } else {
    if (!pRecog) return false;
    const std::string req = std::string("{\"mode\":\"image\",\"size\":") + std::to_string(boardSize) +
        ",\"algo\":\"sync\"" + (nosnap ? ",\"nosnap\":true" : "") +
        ",\"recog\":" + (recogJson.empty() ? "{}" : recogJson) +
        ",\"image\":\"data:image/png;base64," + Base64Encode(img.data(), img.size()) + "\"}";
    r = pRecog(req.data(), (int)req.size(), buf.data(), (int)buf.size());
    if (r < 0 && -r >= (int)buf.size()) {
      buf.resize((size_t)(-r) + 64);
      r = pRecog(req.data(), (int)req.size(), buf.data(), (int)buf.size());
    }
  }
  if (r <= 0) { LogMsg("[vis] dll recognize returned " + std::to_string(r)); return false; }
  out.assign(buf.data(), (size_t)r);
  return true;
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
      // ★ 先试进程内 dll，再去 spawn：被安全软件拦掉子进程时，spawn 一定失败，
      //   而 dll 同进程调用通常不受影响。成功就直接返回，连临时图文件都不用落盘。
      if (VisDllRecognize(bytes, boardSize, skipSnap, recogJson, mode == "scan", js)) {
        LogMsg("[vis] recognize ok (" + std::to_string(js.size()) +
               " bytes, mode=" + mode + ", via in-process dll)" + VisResultSummary(js));
        PostToVisPageSoon("{\"type\":\"visResult\",\"mode\":\"" + mode +
                          (seq.empty() ? "" : "\",\"seq\":" + seq) +
                          "\",\"result\":" + js + "}");
        return;
      }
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
  if (!ok) {
    const DWORD spawnErr = GetLastError();
    CloseHandle(rd);
    DeleteFileW(imgPath.c_str());
    // CreateProcessW 返回 FALSE（错误码常见 5=拒绝访问 / 225=AV 拦截）基本就是被安全软件拦了。
    // 这是最后一道兜底：走进程内 dll（不创建任何新进程），让识图在强力查杀下仍可用。
    {
      int bs = JsonIntAfter(req, "\"size\":");
      if (bs < 9 || bs > 25) bs = 15;
      std::string dj;
      if (VisDllRecognize(bytes, bs, skipSnap, recogJson, mode == "scan", dj)) {
        LogMsg("[vis] recognize ok (" + std::to_string(dj.size()) +
               " bytes, mode=" + mode + ", via in-process dll after spawn failed)" +
               VisResultSummary(dj));
        PostToVisPageSoon("{\"type\":\"visResult\",\"mode\":\"" + mode +
                          (seq.empty() ? "" : "\",\"seq\":" + seq) +
                          "\",\"result\":" + dj + "}");
        return;
      }
    }
    LogMsg("[vis] spawn failed err=" + std::to_string((int)spawnErr));
    fail("spawn failed");
    return;
  }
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
static bool g_clipWatchOn = false;
static int g_clipWatchTarget = 0;   static DWORD g_clipWatchSeq = 0;
static std::wstring g_clipWatchLast;
static void StartClipWatch(int target) {
  if (!g_hwnd || !IsWindow(g_hwnd)) return;
  g_clipWatchOn = true;
  g_clipWatchTarget = target;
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

static int CpuCount() {
  static const int cached = [] {
    SYSTEM_INFO si; GetNativeSystemInfo(&si);
    return (int)si.dwNumberOfProcessors;
  }();
  return cached > 0 ? cached : 4;
}
static int PhysCoreCount();   
static int ThreadsMax() {
  int n = CpuCount();
  if (n < 1) n = 1;
  // SMT (hyper-threading) is selectable up to the logical processor count.
  // 2026-12-19 benchmark on 8C/16T (Ryzen 7 8845H, 50 positions, 32-point
  // multi-PV): 12-16 threads beat the 8 physical-core cap at 300/500/1000 ms
  // (500 ms: depth 14.1 vs 13.0, mean |WR| error 3.63 vs 4.77 pp; 1 s: 3.39 vs
  // 3.63 pp). The engine process already runs unpinned on all logical CPUs.
  return n;
}

static int ThreadsDefault() {
  // Default half of the logical processors (ceil), leaving headroom for the UI,
  // recognition and the OS while still letting users raise it to ThreadsMax().
  int t = (ThreadsMax() + 1) / 2;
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

static std::atomic<int> g_usrThreads{0};             

static int PopCountPtr(DWORD_PTR v) {
  int n = 0;
  while (v) { v &= (v - 1); ++n; }
  return n;
}

static const CpuSplitInfo& CpuSplit() {
              int needWanted = ThreadsMax();
  static std::mutex csMu;
  static CpuSplitInfo cache;
  static int cachedNeed = -1;
  std::lock_guard<std::mutex> lk(csMu);
  if (cachedNeed == needWanted) return cache;
  cachedNeed = needWanted;
  cache = [needWanted] {
    CpuSplitInfo inf;
    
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
                            int need = needWanted;                        if (need < 1) need = 1;
    if (need > (int)CpuCount() - 1) {               inf.why = "逻辑核不足（引擎上限 " + std::to_string(need) + " / 共 " +
                std::to_string(CpuCount()) + "）";
      return inf;
    }
    DWORD_PTR all = 0, em = 0;
    for (int i = 0; i < n; ++i) all |= groups[i].mask;
    for (int i = 0; i < n; ++i) {                    DWORD_PTR g = groups[i].mask;
      if (g) em |= (g & (~g + 1));
    }
    int have = PopCountPtr(em);
    for (int i = 0; i < n && have < need; ++i) {         DWORD_PTR rest = groups[i].mask & ~em;
      while (rest && have < need) {
        DWORD_PTR low = rest & (~rest + 1);
        em |= low; rest &= ~low; ++have;
      }
    }
    DWORD_PTR vm = all & ~em;                      inf.engMask = em; inf.visMask = vm;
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
            const CpuSplitInfo& c = CpuSplit();
  if (!c.active) return false;
  LogCpuSplitOnce();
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
    // ★ pak 内容进程内缓存：calc.js 817KB + calc.css 137KB 每导航一次都要「整包读入 → 扫目录 →
    // FNV 校验 → 解密」，而 rv / set / rva 三个窗口各自导航一次，等于同一份字节白解好几遍
    // （启动日志里 [res] serve calc.js how=pak 会连着出现 3 次，合计 2.4MB 无效 IO）。
    // pak 在运行期只读，所以 key 带上「文件大小 + 最后写时间」当版本号：
    // pak 被换掉（重装/热更）时 key 自动变化，缓存失效，绝不会喂出陈旧 UI。
    const std::string name8 = WideToUtf8(path);
    const std::string ck = PakStamp() + "|" + name8;
    if (PakCached(ck, content)) { ok = true; how = "pak-cache"; }
            std::wstring enc = Join(UiDir(), path + L".enc");
    if (!ok && gbCalcReadUiPak(Join(UiDir(), L"ui.pak"), name8, content)) {
      ok = true; how = "pak";
      StorePak(ck, content);
    }
    else if (!ok && FileExists(enc) && gbCalcReadEncFile(enc, content)) { ok = true; how = "enc"; }
    else if (!ok && FileExists(enc)) { how = "enc-decrypt-FAILED"; }
    if (!ok) {
      std::wstring plain = Join(UiDir(), path);
      if (FileExists(plain)) {
        std::ifstream f(plain, std::ios::binary);
        if (f) { content.assign((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>()); ok = true; how = "plain"; }
      }
    }
    if (!ok || content.empty()) {
      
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

 private:
  // ui.pak 的版本戳（大小 + 最后写时间）。一次 GetFileAttributesEx 就能拿到，代价可忽略。
  static std::string PakStamp() {
    WIN32_FILE_ATTRIBUTE_DATA fa = {};
    const std::wstring p = Join(UiDir(), L"ui.pak");
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fa)) return "none";
    char b[80];
    snprintf(b, sizeof(b), "%lu.%lu:%lu.%lu",
             (unsigned long)fa.nFileSizeLow, (unsigned long)fa.nFileSizeHigh,
             (unsigned long)fa.ftLastWriteTime.dwLowDateTime,
             (unsigned long)fa.ftLastWriteTime.dwHighDateTime);
    return b;
  }
  bool PakCached(const std::string& key, std::vector<uint8_t>& out) {
    std::lock_guard<std::mutex> lk(pakMu_);
    auto it = pakCache_.find(key);
    if (it == pakCache_.end()) return false;
    out = it->second;
    return true;
  }
  void StorePak(const std::string& key, const std::vector<uint8_t>& v) {
    if (v.empty()) return;
    std::lock_guard<std::mutex> lk(pakMu_);
    if (pakCache_.size() < 64) pakCache_[key] = v;   // 一个 pak 至多 64 条，绝不让它无限长
  }
  std::mutex pakMu_;
  std::map<std::string, std::vector<uint8_t>> pakCache_;
};

static ResHandler g_resHandler;   

static void LayoutWebView() {
  if (!g_controller || !g_hwnd) return;
  RECT r;
  GetClientRect(g_hwnd, &r);
  g_controller->put_Bounds(r);
}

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

static std::string SysInfoJson();   namespace eng {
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
void OnVariantChanged() { PostToPage(SysInfoJson()); }

int PhysCores() { return PhysCoreCount(); }
int LogicCores() { return CpuCount(); }
int ThreadsMaxHost() { return ThreadsMax(); }
long long TotalPhysKB() { return (long long)MemTotalMB() * 1024; }

}  // namespace host
}  // namespace eng

static std::wstring StateDir() { return PersistDir(); }
static std::wstring StateFile() { return Join(StateDir(), L"state.json"); }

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

                if (s.find("\"stateSave\"") != std::string::npos) {
      std::string obj = JsonObjAfter(s, "\"data\":");
      bool ok = WriteStateAtomic(obj);
      if (!ok) LogMsg("[state] 写入失败（保留上一份完整文件）");
      return S_OK;
    }
    if (s.find("\"stateLoad\"") != std::string::npos) {
      EnsureMainPatchLoaded();
      std::string st = ReadStateFile();
      PostToPageSoon(std::string("{\"type\":\"stateLoaded\",\"data\":") +
                     (st.empty() ? "null" : st) + "}");
      // Replay the persisted settings patch after the restored snapshot; the page applies
      // it through setSync -> setPatchApply, so settings survive a lost localStorage commit.
      if (!g_mainPatch.empty())
        PostToPageSoon("{\"type\":\"setSync\",\"patch\":" + g_mainPatch + "}");
      return S_OK;
    }

            if (s.find("\"engine\"") != std::string::npos && s.find("\"op\":") != std::string::npos) {
      std::string op = JsonStrAfter(s, "\"op\":");
      int id = JsonIntAfter(s, "\"id\":");
      if (op == "db") { DbOpFromPage(s); return S_OK; }
      eng::HandleOp(op, id, s, false);
                  if (op == "config") PostToPage(SysInfoJson());
      return S_OK;
    }
    if (s.find("\"engineConfig\"") != std::string::npos) {
      int t = JsonIntAfter(s, "\"threads\":");
      int h = JsonIntAfter(s, "\"hashMB\":");
      bool cfgChanged = (t != g_threads || h != g_hashMB);
      g_threads = t; g_hashMB = h;
      LogMsg("[ai] engineConfig threads=" + std::to_string(t) + " hashMB=" + std::to_string(h) + " (in-page)");
            eng::SetUserPrefs(t, h);
      if (cfgChanged || g_linkCfgSeen == 0) {
        g_linkCfgSeen = 1;
        PostToLinkPageSoon(std::string("{\"type\":\"engineCfg\",\"threads\":") +
                           std::to_string(t) + ",\"hashMB\":" + std::to_string(h) + "}");
      }
      return S_OK;
    }

                if (s.find("\"minWinW\"") != std::string::npos) {
      // Dynamic window floor from the UI: the full key row plus a small margin, in
      // CSS pixels. The page also sends window.devicePixelRatio so the host can map
      // CSS to device pixels with the very factor the page laid out with.
      int w = JsonIntAfter(s, "\"w\":");
      int inner = JsonIntAfter(s, "\"inner\":");
      if (w >= 520 && w <= 2400) {
        g_dynMinCssW.store(w);
        // devicePixelRatio from the page. DPI stays the base; this only takes over when
        // the WebView lays out finer than the window (monitor switch / zoom), and it is
        // capped at 1.5x so a single odd report cannot pin the window at a huge minimum.
        double dpr = JsonNumAfter(s, "\"dpr\":", 0.0);
        int dpiMilli = GbDpiFor(g_hwnd) * 1000 / 96;
        if (dpr >= 0.5 && dpr <= 8.0) {
          int pm = (int)(dpr * 1000.0 + 0.5);
          g_pxPerCssMilli.store((pm > dpiMilli && pm < dpiMilli * 3 / 2) ? pm : 0);
        }
        // Log the ratio actually used for the conversion - one number that explains the
        // pixel floor in a bug report.
        int minPx = (g_hwnd && IsWindow(g_hwnd)) ? GbCssToPx(g_hwnd, w) : 0;
        LogMsg("[ui] dynamic min width " + std::to_string(w) + " css -> " +
               std::to_string(minPx) + " px (ratio " +
               std::to_string(w > 0 ? (minPx * 1000 / w) / 1000 : 0) + "." +
               std::to_string(w > 0 ? ((minPx * 1000 / w) % 1000) / 10 : 0) +
               ", dpr " + std::to_string(dpr) + ", inner " + std::to_string(inner) + ")");
        if (g_hwnd && IsWindow(g_hwnd)) {
          RECT cr = {}; GetClientRect(g_hwnd, &cr);
          if (cr.right - cr.left < minPx) {
            RECT wr = {}; GetWindowRect(g_hwnd, &wr);
            // Window width already contains the frame; the delta is client-only.
            int delta = minPx - (cr.right - cr.left);
            SetWindowPos(g_hwnd, nullptr, 0, 0, (wr.right - wr.left) + delta,
                         wr.bottom - wr.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
          }
        }
      }
      return S_OK;
    }

    if (s.find("\"painted\"") != std::string::npos) {
      if (!g_mainPageShown) {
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
      std::string p;
      {
        std::lock_guard<std::mutex> lk(g_outboxMtx);
        p.swap(g_pending);
      }
      if (!p.empty()) PostToPage(p);
      
      SaveUiPrefs(s);
      g_uiDark = (JsonStrAfterDecoded(s, JKey("theme").c_str()) != "light");
      ApplyDarkTitleBar(g_hwnd, g_uiDark);
      KillTimer(g_hwnd, kMainTimerReload);
      LogBoot("PAGE READY");
      LogMsg("[ui] main page ready - splash stays until the first UI frame is painted");
            SetTimer(g_hwnd, kMainTimerRevealFallback, 600, nullptr);
      
      SetTimer(g_hwnd, kMainTimerHook, 50, nullptr);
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
        g_mainPatchLoaded = true;
        SaveMainPatchToDisk(patch);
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

        if (s.find("\"chartTitle\"") != std::string::npos) {
      if (g_rvcHwnd && IsWindow(g_rvcHwnd))
        SetWindowTextW(g_rvcHwnd, kRvcTitle);
      return S_OK;
    }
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

        if (s.find("\"saveJson\"") != std::string::npos) {
      SaveJsonFromPage(s, g_hwnd);
      return S_OK;
    }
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
        if (s.find("\"batchClipWatchOn\"") != std::string::npos) {
      StartClipWatch(1);
      return S_OK;
    }
    if (s.find("\"codeClipWatchOn\"") != std::string::npos) {
      StartClipWatch(2);
      return S_OK;
    }
    if (s.find("\"codeClipWatchOff\"") != std::string::npos) {
      if (g_clipWatchTarget == 2) StopClipWatch();
      return S_OK;
    }
    if (s.find("\"batchClipWatchOff\"") != std::string::npos) {
      StopClipWatch();
      return S_OK;
    }
    if (s.find("\"batchClipRead\"") != std::string::npos) {
      std::wstring txt = ReadClipboardText();
      bool append = JsonIntAfter(s, "\"append\":") > 0;
      PostToPage(std::string("{\"type\":\"batchClip\",\"append\":") + (append ? "true" : "false") +
                 ",\"text\":" + JsonQuote(WideToUtf8(txt)) + "}");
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
        if (s.find("\"dbPick\"") != std::string::npos) {
      std::string action = JsonStrAfter(s, "\"action\":");
      std::string name = JsonStrAfterDecoded(s, "\"name\":");
      std::string coord = JsonStrAfterDecoded(s, "\"coord\":");
      int rule = JsonIntAfter(s, "\"rule\":");
      bool opening = (action == "open" || action == "importLib" || action == "merge");
      std::wstring ext = L".db";
      if (action == "exportTxt" || action == "exportTxtAll") ext = L".txt";
      else if (action == "importLib" || action == "exportLib") ext = L".lib";
      std::wstring suggest = opening ? L"" : (Utf8ToWide(name) + ext);
      std::wstring picked = PickDbPath(g_hwnd, !opening, suggest, action);
      PostToPage(std::string("{\"type\":\"dbPicked\",\"ok\":") +
                 (picked.empty() ? "false" : "true") +
                 ",\"action\":" + JsonQuote(action) +
                 ",\"path\":" + JsonQuote(WideToUtf8(picked)) +
                 ",\"name\":" + JsonQuote(name) +
                 ",\"coord\":" + JsonQuote(coord) +
                 ",\"rule\":" + std::to_string(rule) + "}");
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

static const long long kCachePurgeMinBytes = 96LL * 1024 * 1024;
static void ClearWebViewCache(const std::wstring& udf, const char* when) {
  if (udf.empty()) return;
  static const wchar_t* kDirs[] = {
    L"Cache", L"Code Cache", L"GPUCache", L"ShaderCache", L"VideoDecodeStats",
    L"blob_storage", L"Service Worker\\CacheStorage", L"Service Worker\\ScriptCache",
  };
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
    o += ",\"userThreads\":" + std::to_string(ec.userThreads);
  o += ",\"userHashMB\":" + std::to_string(ec.userHashMB);
  o += ",\"variant\":" + JsonQuote(ec.variant);
  o += ",\"cpuName\":" + JsonQuote(CpuName());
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

    char dbp[MAX_PATH] = {0};
  if (GetEnvironmentVariableA("GB_TEST_DB_OPEN", dbp, sizeof(dbp)) && dbp[0]) {
    DbOpFromPage("{\"engine\":1,\"op\":\"db\",\"id\":1,\"q\":{\"action\":\"open\",\"path\":" +
                 JsonQuote(dbp) + ",\"name\":\"test\",\"coord\":\"\",\"rule\":0}}");
  }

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

static void RecoverMainWebView();   
class ProcFailHandler : public Cb<ICoreWebView2ProcessFailedEventHandler> {
 public:
  explicit ProcFailHandler(std::wstring url) : url_(std::move(url)) {}
  HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2ProcessFailedEventArgs* e) override {
    COREWEBVIEW2_PROCESS_FAILED_KIND k = COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED;
    if (e) e->get_ProcessFailedKind(&k);
    if (k == COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
                        LogMsg("[wv2] browser process exited - scheduling full controller rebuild");
      g_wvFailKind.store((int)k);
      if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kMainTimerRecoverWv, 300, nullptr);
      return S_OK;
    }
    if (k == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE ||
        k == COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED) {
      // Retry budget: never navigate endlessly after repeated render-process crashes.
      // The ladder is:
      //   1-2: reload immediately (transient crashes, lowest cost)
      //   3  : back off 1.2 s and escalate to a full controller rebuild (replace the
      //        failed browser process instead of hanging on a dead tree)
      //   4  : one final attempt
      //   >5 : stop, log the cause and hand control back instead of spamming logs
      const int n = ++fails_;
      char b[192];
      snprintf(b, sizeof(b), "[wv2] render process died (kind=%d) attempt %d/%d",
               (int)k, n, kRenderRetryBudget);
      LogMsg(b);
      if (n == 1) {                      // 瞬时抖动：一次重载通常就回来了，代价最低
        if (sender) sender->Navigate(url_.c_str());
        return S_OK;
      }
      if (!g_wvNoSandbox.load()) {
        // 第二次还死 ⇒ 不是偶发：实测两次相邻失败只隔 80~120ms，都是「创建即死」。
        // 沙箱是**环境属性**，用同样参数再重建必然同样失败；而 WebView2 的 ProcessFailed
        // 事件最长要等 ~8s 才上报（旧日志里"每 8 秒一轮"就是这个延迟），多那一轮纯属白等。
        // 所以直接降级并点名原因，把启动耗时从 4~13s 压到 ~2s。
        g_wvNoSandbox.store(true);
        LogMsg("[wv2] sandbox appears blocked by a security product -> rebuilding WITHOUT sandbox "
               "(auto fallback; whitelist this app in your AV to restore full isolation)");
        g_wvFailKind.store((int)COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED);
        g_wvRebuildUrgent.store(true);
        if (g_hwnd && IsWindow(g_hwnd)) SetTimer(g_hwnd, kMainTimerRecoverWv, 300, nullptr);
        return S_OK;
      }
      LogMsg("[wv2] render process keeps dying even without sandbox - giving up auto-retry "
             "(check WebView2 UDF lock / ui.pak integrity)");
      g_wvFailKind.store((int)k);
      return S_OK;
    }
    return S_OK;
  }
 private:
  static constexpr int kRenderRetryBudget = 3;
  std::wstring url_;
  int fails_ = 0;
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

static void HardenWebviewSettings(ICoreWebView2* wv, const char* tag);

class CtlHandler : public Cb<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler> {
 public:
  HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* ctl) override {
    if (FAILED(hr) || !ctl) {
      LogMsg("[wv2] controller creation failed");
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
    {
      // One line that explains the pixel floor in a bug report: the ratio the window
      // minimum is mapped with (window DPI, or the page's larger devicePixelRatio).
      char b[128] = {0};
      int mm = GbCssMilli(g_hwnd);
      sprintf_s(b, "[dpi] floor ratio %d.%03d (window dpi %d)", mm / 1000, mm % 1000,
                GbDpiFor(g_hwnd));
      LogMsg(b);
    }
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
      
      g_webview->Navigate(MainNavUrl(UiBaseUrl("rva").c_str()).c_str());
      LogMsg("[wv2] navigated to " + WideToUtf8(MainNavUrl(UiBaseUrl("rva").c_str())));
#else
      g_webview->Navigate(MainNavUrl(UiBaseUrl(nullptr).c_str()).c_str());
      LogMsg("[wv2] navigated to " + WideToUtf8(MainNavUrl(UiBaseUrl(nullptr).c_str())));   
#endif
    }
    
    SetWebviewBg(ctl, g_uiBg);
                    if (GbPageSplashMode()) {
            SetWebviewBgTransparent(ctl);
      LayoutWebView();
      ctl->put_IsVisible(TRUE);
      LogMsg("[ui] page-splash mode (transparent webview, no popup cover)");
      return S_OK;
    }
    ctl->put_IsVisible(FALSE);          LayoutWebView();
    ShowSplashLayer();
    ctl->put_IsVisible(TRUE);
    return S_OK;
  }
};

static std::wstring GbWv2BrowserArgs() {
  auto getenvW = [](const char* n) -> std::wstring {
    char b[2048] = {0};
    DWORD n2 = GetEnvironmentVariableA(n, b, sizeof(b));
    return (n2 > 0 && n2 < sizeof(b)) ? Utf8ToWide(std::string(b, n2)) : std::wstring();
  };
  std::wstring over = getenvW("GB_WV2_ARGS");
    if (_wcsicmp(over.c_str(), L"none") == 0) return L"";
  if (!over.empty()) return over;
      std::wstring a =
      L"--disable-background-timer-throttling"                L" --disable-backgrounding-occluded-windows"            L" --disable-renderer-backgrounding"                    L" --disable-features=CalculateNativeWinOcclusion";       {
    MEMORYSTATUSEX ms = {}; ms.dwLength = sizeof(ms);
    SYSTEM_INFO si = {};
    GetSystemInfo(&si);
    bool lowRes = false;
    if (GlobalMemoryStatusEx(&ms))
      lowRes = (ms.ullTotalPhys < (8ull << 30)) || (si.dwNumberOfProcessors < 4);
    if (!lowRes)
      a += L" --enable-gpu-rasterization"                          L" --enable-zero-copy"                                  L" --enable-features=CanvasOopRasterization";   }
  a +=
                  L" --no-first-run --no-default-browser-check"
      L" --disable-background-networking --disable-component-update --disable-sync"
      L" --disable-default-apps --disable-breakpad --disable-crash-reporter"
      L" --metrics-recording-only --disable-domain-reliability"
      L" --disable-client-side-phishing-detection";
  // 沙箱被安全产品拦掉时才降级（见 g_wvNoSandbox 注释）。本 app 只渲染自家 ui.pak，
  // NavGuardHandler 又把一切外部导航打死，降级后的攻击面很小；正常机器上这一行不会生效。
  if (g_wvNoSandbox.load()) a += L" --no-sandbox";
  std::wstring extra = getenvW("GB_WV2_ARGS_EXTRA");
  if (!extra.empty()) { a += L" "; a += extra; }
  return a;
}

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

static void HardenWebviewSettings(ICoreWebView2* wv, const char* tag) {
  if (!wv) return;
  ICoreWebView2Settings* st = nullptr;
  if (FAILED(wv->get_Settings(&st)) || !st) return;
  st->put_IsStatusBarEnabled(FALSE);
  st->put_AreDefaultContextMenusEnabled(FALSE);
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
                  if (m_allowFallback) {
        LogMsg(std::string("[wv2] env create with args failed hr=") + hrbuf +
               " -> retry with defaults");
        HRESULT hr2 = CreateCoreWebView2EnvironmentWithOptions(
            nullptr, WebView2UserDataDir().c_str(), nullptr, new EnvHandler(false));
        if (SUCCEEDED(hr2)) return S_OK;
        sprintf_s(hrbuf, "0x%08X", (unsigned)hr2);
      }
      LogMsg(std::string("[wv2] environment creation failed - is WebView2 Runtime installed? hr=") + hrbuf);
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

static void RecoverMainWebView() {
  if (!g_hwnd || !IsWindow(g_hwnd)) return;
  int kind = g_wvFailKind.exchange(-1);
  if (kind < 0) return;
  static DWORD lastRecover = 0;
  DWORD now = GetTickCount();
  // Intentionally triggered recovery steps (step 2 rebuild / step 3 downgrade)
  // use the urgent path; throttling only suppresses repeated automatic Recover
  // calls within one round, which fails_ already limits.
  const bool urgent = g_wvRebuildUrgent.exchange(false);
  if (!urgent && lastRecover && now - lastRecover < 3000) return;
  lastRecover = now;
  if (kind == (int)COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED) {
    LogMsg("[wv2] browser process exited -> rebuild environment/controller");
    WebviewReleaseCurrent();
    if (g_controller) { g_controller->Release(); g_controller = nullptr; }
    if (g_env) { g_env->Release(); g_env = nullptr; }
    // ★ 重建时也要带上 GbWv2BrowserArgs()：原来传 nullptr，等于把首次启动的
    // throttle-free / GPU 光栅化参数全丢了（恢复后界面反而更卡），而且降级用的
    // --no-sandbox 根本传不进去 —— 那这条自愈路径就白建了。
    HRESULT hr = CreateCoreWebView2EnvironmentWithOptions(
        nullptr, WebView2UserDataDir().c_str(), new EnvOptions(GbWv2BrowserArgs()),
        new EnvHandler(true));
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
  return PersistFile(L"GomokuTrainer.ui", L"GomokuTrainer.ui");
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
// EnginePrefFile: the host gets the message synchronously, so writing here beats the page's
// lazily-committed localStorage. Format: `interval|gray|blackOff|whiteOff|blackPct|whitePct`.
static std::wstring LinkRecogPrefFile() {
  return PersistFile(L"GomokuTrainer.linkrecog", L"GomokuTrainer.linkrecog");
}

static void ClampLinkRecog(int& interval, int& gray, int& blackOff, int& whiteOff,
                           int& blackPct, int& whitePct) {
  auto clamp = [](int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); };
  interval = clamp(interval, 40, 2000);     gray     = clamp(gray, 0, 255);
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

static std::wstring LinkRecogSlotsFile() {
  return PersistFile(L"GomokuTrainer.linkrecog.slots", L"GomokuTrainer.linkrecog.slots");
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
  if (p == std::string::npos || out[p] != '[') return std::string("[]");     return out;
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

static void DisableDwmTransitions(HWND h) {
  if (!h || !IsWindow(h)) return;
  BOOL on = TRUE;
  DwmSetWindowAttribute(h, DWMWA_TRANSITIONS_FORCEDISABLED, &on, sizeof(on));
}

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

static void SetWebviewBgTransparent(ICoreWebView2Controller* ctl) {
  if (!ctl) return;
  ICoreWebView2Controller2* c2 = nullptr;
  if (FAILED(ctl->QueryInterface(__uuidof(ICoreWebView2Controller2), (void**)&c2)) || !c2) return;
  COREWEBVIEW2_COLOR col = { 0, 0, 0, 0 };
  c2->put_DefaultBackgroundColor(col);
  c2->Release();
}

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
      HideSplashLayer();
  if (g_controller) g_controller->put_IsVisible(TRUE);
  if (g_hwnd && IsWindow(g_hwnd)) InvalidateRect(g_hwnd, nullptr, TRUE);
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

static LRESULT CALLBACK SplashLayerProc(HWND h, UINT m, WPARAM w, LPARAM l) {
  switch (m) {
    case WM_CREATE:
      DisableDwmTransitions(h);                         return 0;
    case WM_ERASEBKGND:
      return 1;                                      case WM_PAINT:
      PaintSplash(h, false, kBrandName);                return 0;
    case WM_NCHITTEST:
      return HTTRANSPARENT;                           case WM_MOUSEACTIVATE:
      return MA_NOACTIVATE;
    case WM_GETDLGCODE:
      return DLGC_STATIC;
    default:
      break;
  }
  return DefWindowProcW(h, m, w, l);
}

static void SplashLayerPlace() {
  if (!g_splashLayer || !IsWindow(g_splashLayer) || !g_hwnd || !IsWindow(g_hwnd)) return;
  RECT cr;
  GetClientRect(g_hwnd, &cr);
  if (cr.right <= 0 || cr.bottom <= 0) return;
  POINT pt = { cr.left, cr.top };
  ClientToScreen(g_hwnd, &pt);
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
        g_splashLayer = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
                                  L"GbSplashLayer", L"",
                                  WS_POPUP | WS_VISIBLE,
                                  pt.x, pt.y, rc.right, rc.bottom,
                                  g_hwnd, nullptr, g_hInst, nullptr);
  if (!g_splashLayer) { LogMsg("[ui] splash layer create failed"); return; }
  g_splashAlpha = 255;
  SetLayeredWindowAttributes(g_splashLayer, 0, (BYTE)g_splashAlpha, LWA_ALPHA);
  SplashLayerPlace();
  UpdateWindow(g_splashLayer);                         if (g_hwnd && IsWindow(g_hwnd))
    SetTimer(g_hwnd, kMainTimerSplashTop, kMainSplashTopIntervalMs, nullptr);
  LogMsg("[ui] splash layer on (top-level popup above the webview)");
}

static void HideSplashLayer() {
  if (g_hwnd && IsWindow(g_hwnd)) KillTimer(g_hwnd, kMainTimerSplashTop);
  if (!g_splashLayer || !IsWindow(g_splashLayer)) { g_splashLayer = nullptr; return; }
  if (g_splashAlpha >= 255) g_splashAlpha = 255;
  if (g_hwnd && IsWindow(g_hwnd))
    SetTimer(g_hwnd, kMainTimerSplashFade, kMainSplashFadeStepMs, nullptr);
  LogMsg("[ui] splash layer fading out");
}

static void FinishSplashLayer() {
  if (g_hwnd && IsWindow(g_hwnd)) KillTimer(g_hwnd, kMainTimerSplashFade);
  if (g_splashLayer && IsWindow(g_splashLayer)) DestroyWindow(g_splashLayer);
  g_splashLayer = nullptr;
  g_splashAlpha = 255;
  LogMsg("[ui] splash layer off");
  EnableTransitionsSoon(g_hwnd);         if (g_hwnd && IsWindow(g_hwnd))
    SetTimer(g_hwnd, kMainTimerPrewarmAll, kMainPrewarmDelayMs, nullptr);
}

static const wchar_t* kRvCls = L"GbCalcReview";
static const wchar_t* kRvTitle = L"复盘 · Gomoku Review";

static std::wstring RvWinPosFile() {
  return PersistFile(L"GomokuReview.pos", L"GomokuReview.pos");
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
  return PersistFile(L"GomokuReviewChart.pos", L"GomokuReviewChart.pos");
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
  ShowChartWindow();    LogMsg("[rvc] chart window created");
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
  DestroyWindow(g_rvcHwnd);  }

static const wchar_t* kVisCls = L"GbCalcVis";
static const wchar_t* kVisTitle = L"识图 · Gomoku Vision";

static const wchar_t* kBrandNameVis = L"Gomoku Vision";

static std::wstring VisWinPosFile() {
  return PersistFile(L"GomokuVis.pos", L"GomokuVis.pos");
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
                  PostToVisPage("{\"type\":\"visRecog\",\"recog\":" + VisRecogJson() + "}");
      return S_OK;
    }
    
    if (s.find("\"visShot\"") != std::string::npos) {
      PostMessageW(g_hwnd, kMsgVisShot, 0, 0);
      return S_OK;
    }
    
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
  return PersistFile(L"GomokuLink.pos", L"GomokuLink.pos");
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
          period = g_syncInterval.load();           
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
                                        //   LINK_ACK_TIMEOUT / LINK_ENG_STATUS / LINK_BOOT_GUARD / LINK_TT_RESET /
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
            PostToLinkPage("{\"type\":\"linkRecog\",\"recog\":" + LinkRecogJson() + "}");
                  PostToLinkPage("{\"type\":\"linkRecogSlots\",\"json\":" + JsonQuote(ReadLinkRecogSlots()) + "}");
      LogMsg("[link] recog slots backfilled: " + std::to_string(ReadLinkRecogSlots().size()) + " bytes");
      ShowLinkWindow();
      return S_OK;
    }
    
    if (s.find("\"linkSelect\"") != std::string::npos) {
      PostMessageW(g_hwnd, kMsgLinkSelect, 0, 0);
      return S_OK;
    }
    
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
      g_linkRescanSoon.store(true);            g_linkFastLeft.store(3);               };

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
      lkApplyRecog(s, true);                  LogMsg("[link] recog live: " + LinkRecogJson());
      return S_OK;
    }

    if (s.find("\"linkRecogCancel\"") != std::string::npos) {
      lkApplyRecog(s, true);                  LogMsg("[link] recog reverted to: " + LinkRecogJson());
      return S_OK;
    }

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
#ifdef GB_REVIEW_APP
  return PersistFile(L"GomokuReviewApp.pos", L"GomokuReviewApp.pos");
#else
  return PersistFile(L"GomokuTrainer.pos", L"GomokuTrainer.pos");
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
      EnsureMainPatchLoaded();
      g_setPageReady = true;
      RevealSetPage();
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

static void StartBootPrewarm() {
  if (g_bootPrewarmStarted) return;
  g_bootPrewarmStarted = true;
#ifdef GB_REVIEW_APP
  
  return;
#endif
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
    SetTimer(g_hwnd, kMainTimerPrewarmSet, 1500, nullptr);          ScheduleRvPrewarm(6000);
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
            SplashLayerPlace();
      return 0;
    case WM_ACTIVATE:
            if (LOWORD(w) != WA_INACTIVE) SplashLayerPlace();
      break;
    case WM_MOVE:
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
          std::string kind = (g_clipWatchTarget == 2) ? "clip" : "batchClip";
          PostToPage("{\"type\":\"" + kind + "\",\"text\":" +
                     JsonQuote(WideToUtf8(txt)) + ",\"auto\":true}");
        }
        return 0;
      }
      if (w == kMainTimerSplashTop) {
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
                KillTimer(h, kMainTimerRevealSettle);
        if (!g_mainPageShown) RevealMainPage();
        return 0;
      }
      if (w == kMainTimerPrewarmAll) {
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
                                        if (g_mainCtrlRebuilds < 2 && g_env && g_hwnd) {
          g_mainCtrlRebuilds++;
          LogMsg("[ui] 页面始终无 ready ⇒ 重建 WebView2 控制器（换渲染进程）#" +
                 std::to_string(g_mainCtrlRebuilds) + "/2");
          WebviewReleaseCurrent();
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
        for (size_t i = 0; i < pg.size(); ++i) {
          if (pg[i].find("\"dbResult\"") != std::string::npos ||
              pg[i].find("\"dbMarks\"") != std::string::npos) {
            LogMsg("[db] outbox -> page: " + pg[i].substr(0, 180));
          }
          PostToPage(pg[i]);
        }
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
                {
          char lev[2048] = {0};
          if (GetEnvironmentVariableA("GB_TEST_EVAL_LINK", lev, sizeof(lev)) && lev[0] && g_linkWebview) {
            g_linkWebview->ExecuteScript(Utf8ToWide(lev).c_str(), nullptr);
            LogMsg("[test] GB_TEST_EVAL_LINK injected (" + std::to_string(strlen(lev)) + " chars)");
          }
        }
                                                        char pv2[8] = {0};
        if (GetEnvironmentVariableA("GB_TEST_LINK_PROBE", pv2, sizeof(pv2)) && pv2[0] == '1') {
                                                  SetTimer(h, kMainTimerTestLinkProbe2, 6000, nullptr);
          SetTimer(h, kMainTimerTestLinkProbe, 16000, nullptr);
          LogMsg("[test] link probe armed (rule-sync @6s on non-empty board, empty-board @16s)");
        }
        SetTimer(h, kMainTimerTestLinkCheck, 4000, nullptr);
        return 0;
      }
      if (w == kMainTimerTestLinkProbe) {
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
                                                        if (g_webview) {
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
      int dyn = g_dynMinCssW.load();
      int cssW = dyn > 0 ? dyn : kMainMinCssW;
      int mw = GbCssToPx(h, cssW) + GbFrameW(h), mh = GbPx(h, kMainMinCssH);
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
      CloseChartWindow();        g_running.store(false);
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
  // ★ 启动前点名「UDF 是否还被别人攥着」。Chromium 会在 UDF 根下建 SingletonLock / LOCK 并独占持有；
  // 若另一个实例（另一份安装、上次被强杀后残留的浏览器进程）还开着同一个 UDF，WebView2 创建
  // controller 时渲染进程会被直接打死，表现出来的就是「窗口出来了、但永远卡在遮罩」。
  // 换数据目录能绕过去，但会丢 localStorage（主题/布局偏好），所以这里只做**探测 + 日志点名**，
  // 不擅自改路径 —— 下次真出问题，日志第一屏就能看到病根，而不是对着 err=9 猜。
  {
    auto lockedByOther = [](const std::wstring& p) {
      HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, 0 /* share=0：独占探测 */, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); return false; }
      const DWORD e = GetLastError();
      return e == ERROR_SHARING_VIOLATION || e == ERROR_LOCK_VIOLATION;
    };
    const std::wstring udfRoot = Join(nu, L"EBWebView");
    if (lockedByOther(Join(udfRoot, L"SingletonLock")) || lockedByOther(Join(udfRoot, L"LOCK")))
      LogMsg("[boot] WARN WebView2 user data dir is held by another process: " + WideToUtf8(nu));
  }
  return nu;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
  g_bootT0 = GetTickCount();                 
  g_hInst = hInst;
  
  GbSetDpiAwareness();
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  
  LogCpuSplitOnce();
  EnsureJob();                                   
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
    int dyn = g_dynMinCssW.load();
    int mw = GbPx(nullptr, dyn > 0 ? dyn : kMainMinCssW), mh = GbPx(nullptr, kMainMinCssH);
    GbClampToWorkArea(nullptr, mw, mh);
    if (w < mw) w = mw;
    if (h < mh) h = mh;
  }
  
    // scan loop start from the user's real choice.
  LoadLinkRecogPrefs();
  LoadVisRecogPrefs();        g_hwnd = CreateWindowExW(0, kCls, kTitle,
                           WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                           x, y, w, h, nullptr, nullptr, hInst, nullptr);
  if (!g_hwnd) { LogMsg("[boot] CreateWindowEx failed"); return 1; }
  {
    // The saved/pre-set size is a window size; grow it if its CLIENT area cannot
    // hold the UI floor (board column == full key row), otherwise the keys would
    // overflow the board column right after the first paint.
    int dynW = g_dynMinCssW.load();
    int minClient = GbCssToPx(g_hwnd, dynW > 0 ? dynW : kMainMinCssW);
    RECT cr = {}; GetClientRect(g_hwnd, &cr);
    if (cr.right - cr.left < minClient) {
      RECT wr = {}; GetWindowRect(g_hwnd, &wr);
      SetWindowPos(g_hwnd, nullptr, 0, 0,
                   (wr.right - wr.left) + (minClient - (cr.right - cr.left)),
                   wr.bottom - wr.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
      LogMsg("[boot] window widened to client floor " + std::to_string(minClient) + " px");
    }
  }
  ApplyDarkTitleBar(g_hwnd, g_uiDark);
      DisableDwmTransitions(g_hwnd);
  ShowWindow(g_hwnd, maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL);
  
#ifndef GB_REVIEW_APP
  PrewarmVisionServiceAsync();
#endif
  UpdateWindow(g_hwnd);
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
    eng::Init();   
  std::thread([] {
    int delays[] = { 2500, 7000, 15000 };
    for (int i = 0; i < 3; i++) {
      Sleep(delays[i]);
      if (!g_running.load()) return;
      BoostWebViewPriority();
    }
  }).detach();
#ifndef GB_REVIEW_APP
  std::thread(HttpHistoryServer).detach();
#endif
  std::thread(InboxFileWatcher).detach();
#ifdef GB_SUITE_ENGINE
  
  std::thread(EngineWatchdog).detach();
#endif
  if (!argCodeFile.empty()) {
    std::string fm = OpenFileMsgFromPath(argCodeFile);
    if (!fm.empty()) { std::lock_guard<std::mutex> lk(g_outboxMtx); g_pending = fm; }
  } else if (!argPayload.empty()) {
    std::string msg = "{\"type\":\"external\",\"payload\":" + JsonQuote(argPayload) + "}";
    std::lock_guard<std::mutex> lk(g_outboxMtx); g_pending = msg;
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
        if (mx) CloseHandle(mx);
  CoUninitialize();
  return 0;
}
