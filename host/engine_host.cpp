// engine_host.cpp - Rapfi "fast edition" engine-call layer (the single authority on the host side)
// Contract: see engine_host.h; design: .trae/documents/rapfi-engine-call-layer-rebuild.md
//
// 1) Small helpers / reading values out of request JSON
// 2) Global state
// 3) ISA detection and variant fallback (.variant-ok cache + smoke test)
// 4) Resource defaults and user preferences (threads / hash)
// 5) Process lifecycle (Spawn / ReaderThread / Shutdown)
// 6) INFO-only parser (ParseLine)
// 7) ask orchestration (result JSON / worker / delivery)
// 8) Public APIs (Init / HandleOp / GetCaps / ...)

#include "engine_host.h"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <intrin.h>
#include <iterator>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace eng {

// ============================================================ 1) Helpers
static std::wstring Join(const std::wstring& a, const std::wstring& b) {
  if (a.empty()) return b;
  if (a.back() == L'\\' || a.back() == L'/') return a + b;
  return a + L"\\" + b;
}
static bool FileExists(const std::wstring& p) {
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}
static std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
  std::wstring w(n > 0 ? (size_t)n : 0, 0);
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
  return w;
}
static std::string WideToUtf8(const std::wstring& w) {
  if (w.empty()) return std::string();
  int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
  std::string s(n > 0 ? (size_t)n : 0, 0);
  if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
  return s;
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
static DWORD NowMs() { return GetTickCount(); }

#define ELOG(x) host::Log(std::string("[eng] ") + (x))

// ---- Request JSON getters (page messages are tiny; no full JSON parser needed) ----
static bool QHas(const std::string& s, const char* key) {
  std::string k = std::string("\"") + key + "\":";
  return s.find(k) != std::string::npos;
}
static int QInt(const std::string& s, const char* key) {
  std::string k = std::string("\"") + key + "\":";
  size_t p = s.find(k);
  if (p == std::string::npos) return 0;
  return atoi(s.c_str() + p + k.size());
}
static int64_t QI64(const std::string& s, const char* key) {
  std::string k = std::string("\"") + key + "\":";
  size_t p = s.find(k);
  if (p == std::string::npos) return 0;
  return _strtoi64(s.c_str() + p + k.size(), nullptr, 10);
}
static std::string QStr(const std::string& s, const char* key) {
  std::string k = std::string("\"") + key + "\":\"";
  size_t p = s.find(k);
  if (p == std::string::npos) return std::string();
  p += k.size();
  std::string o;
  for (size_t i = p; i < s.size(); ++i) {
    char c = s[i];
    if (c == '"') break;
    if (c == '\\' && i + 1 < s.size()) { ++i; o += s[i]; continue; }
    o += c;
  }
  return o;
}
static bool QBool(const std::string& s, const char* key) {
  std::string k = std::string("\"") + key + "\":";
  size_t p = s.find(k);
  return p != std::string::npos && s.compare(p + k.size(), 4, "true") == 0;
}
// Parse a nested integer array of the form "[[a,b,..],[..]]" (shared by board / pv)
static std::vector<std::vector<int>> QInt2D(const std::string& s, const char* key) {
  std::vector<std::vector<int>> out;
  std::string k = std::string("\"") + key + "\"";
  size_t p = s.find(k);
  if (p == std::string::npos) return out;
  p = s.find('[', p);
  if (p == std::string::npos) return out;
  int depth = 0;
  std::vector<int> row;
  for (size_t i = p; i < s.size(); ++i) {
    char c = s[i];
    if (c == '[') { depth++; if (depth == 2) row.clear(); }
    else if (c == ']') {
      depth--;
      if (depth == 1) out.push_back(row);
      else if (depth <= 0) break;
    } else if ((c >= '0' && c <= '9') || c == '-') {
      char* end = nullptr;
      long v = strtol(s.c_str() + i, &end, 10);
      if (end && end > s.c_str() + i) { row.push_back((int)v); i = (size_t)(end - s.c_str()) - 1; }
    }
  }
  return out;
}
// "x,y x,y ..." -> coordinate list (page coordinates; axis flips are round-tripped inside the engine via X_flipY)
static std::vector<std::pair<int, int>> ParseCoordList(const std::string& s) {
  std::vector<std::pair<int, int>> out;
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    if (i >= s.size() || s[i] < '0' || s[i] > '9') { break; }
    char* e1 = nullptr;
    long x = strtol(s.c_str() + i, &e1, 10);
    if (!e1 || *e1 != ',') break;
    long y = strtol(e1 + 1, &e1, 10);
    out.push_back({(int)x, (int)y});
    i = (size_t)(e1 - s.c_str());
  }
  return out;
}
static bool IsBareMove(const std::string& s) {
  if (s.empty() || s.size() > 12) return false;
  bool comma = false;
  for (char c : s) {
    if (c == ',') { comma = true; continue; }
    if (c == ' ') continue;
    if (c < '0' || c > '9') return false;
  }
  return comma;
}

// ============================================================ 2) Global state
struct Engine {
  HANDLE     hProcess = nullptr;
  HANDLE     hStdin    = nullptr;
  std::mutex spawnMu;
  std::atomic<bool> alive{false};
  // Whether the engine has "spoken" yet (emitted its first stdout line).
  // Rapfi 0.44 inflates four NNUE weights (~38 MB) plus the hash table on startup; measured 300-800 ms before the main loop.
  // measured 300-800 ms before the main loop. Previously ask was allowed as soon as spawn returned;
  // an ask landing in that window timed out with an empty candidate list,
  std::atomic<bool> spoke{false};
  // and the page showed "AI engine not ready (first launch loads the model)". See the wait at the end of SpawnLocked.
  // "Speaking" does not mean "ready": after printing `MESSAGE Load config from ...` Rapfi still inflates four
  // NNUE weights (~38 MB) before emitting `MESSAGE Evaluator set to ...`. That 300-800 ms is completely silent,
  // so a fixed "silence for N ms" test cannot distinguish loading from loaded (a 120 ms threshold
  // falsely declared ready at 234 ms and the first ask wasted most of its budget).
  // Replaced with an active probe: boot sends `ABOUT` and only `name="Rapfi"` sets ready - the pipe is FIFO,
  // so the ABOUT reply necessarily arrives after model loading; this is the only unambiguous signal.
  std::atomic<bool> ready{false};
  std::atomic<DWORD> lastOutMs{0};
  std::atomic<int>  gen{0};
};

static Engine       g_e;
static std::wstring g_dir;
static std::string  g_variant;
static std::string  g_badVariant;
static std::string  g_diag;
static bool         g_probed = false;
static bool         g_avail  = false;
static std::atomic<int> g_appliedThreads{0};
static std::atomic<int> g_appliedHashKB{0};
static int          g_appliedRule    = -1;
static int          g_appliedPonder  = -1;
// Aligned with gomocalc's command sequence: Rapfi's `options.swapable` defaults to **false**;
// only `INFO SWAPABLE 1` makes it search the swap variation at the root (searchengine.cpp:429).
// gomocalc sends `INFO SWAPABLE (swaped ? 0 : 1)` every round; we used to send none, so under
// SWAP1/SWAP2 rules (engineRule() maps to 5) the engine never considered a swap at all.
static int          g_appliedSwapable = -1;
// Last `INFO ANALYSIS` value sent to the engine: 1 = keep the board at the asked position
// after a search ends/is stopped (terminal move printed, not played), so an analysis that
// follows the moves can advance with `YXTURN x,y <pv>` instead of replaying YXBOARD.
static int          g_analysisMode  = -1;
// Live single-PV analysis lets the engine run its own root VCT reconnaissance (the
// upstream-named `INFO VCT_RECON` path: a proven forced win ends the search with the mate
// line). The 前瞻 panel is gone; this is how VCT/VCF is "used automatically inside the engine".
static int          g_appliedVctRecon = -1;
// Flipped off if a live ask ever needs the silence self-heal: that means the engine did
// not understand the incremental frames (an older binary swapped into rapfi-native), so
// subsequent analysis asks fall back to full YXBOARD replays.
static bool         g_yxTurnOk     = true;
// Added candidate range / max depth / max nodes (user request):
// all three are gomocup INFO options, pushed from the settings panel and applied on the next round when changed.
// - candRange 0..5 -> INFO CAUTION_FACTOR (3 = square3_line4, the official recommendation)
// - maxDepth 1..99 -> INFO MAX_DEPTH (72 = official ceiling; unreachable in 2 s, a pure safety net)
// - maxNodes >=1 -> INFO MAX_NODE (0 / unset = unlimited)
// Changing CAUTION_FACTOR rebuilds the board (gomocup.cpp:280), so only send it on an actual change.
static int          g_candRange      = -1;
static int          g_maxDepth       = -1;
static long long    g_maxNodes       = -1;
// 棋风 (Yixin-style threat check), pushed by the page in the same `op:config` message:
//   0 = 不检查 (pure evaluation, no reconnaissance), 1 = 检查VCF, 2 = 检查VCT.
// Only 2 has an engine-side switch -- rapfi's SearchOptions carries a single `vctRecon` flag
// (search/searchcommon.h, `INFO VCT_RECON`), a superset of the fours-only search; the page runs
// the `YXVCF` fours-only solver itself for mode 1. Applied on the next ask, no process restart.
static int          g_styleMode      = 0;
// User-selected engine variant ("" = auto-detect, walking kVariantOrder from high to low).
static std::string  g_variantOverride;
// Added an engine-weights drop-down to Game Setup (user request): NNUE vs. purely classical evaluation.
// Pushed by the page in engineConfig (the page already falls back by machine: old CPUs without AVX2 default to classic).
// Switching **restarts the engine process** - cleaner than a live RELOADCONFIG (no stale state from re-inflating
// the model and rebuilding the TT); startup costs 300-800 ms and only happens when the user actually changes the list.
static std::string  g_weightsMode = "nnue";    // "nnue" | "classic"

// Incremental (YXTURN) sequence bookkeeping: the last position sent to the engine plus
// whether the previous round changed the board. Defined early because BookAttach resets it.
static std::vector<std::pair<int, int>> g_seqBl, g_seqWh;
static int  g_seqSide = 0;         // No priority / queueing / mutex policy: run one request at a time; an old request is simply invalidated.
static bool g_seqValid = false;    // Book the debt before the terminal move of the STOP-interrupted old search arrives,
static bool g_seqNoIncr = false;   // otherwise that tail is mistaken for the new ask's terminal ack (drainBooked records it only once).

static std::mutex g_writeMu;   // Serialize stdin writes

struct Cur {
  bool       active = false;
  bool       done = false;
  bool       superseded = false;
  bool       alive = true;
  // Explicit failure reason (user: "clicking must not silently skip analysis"):
  // when self-healing (STOP cleanup / engine restart / full position replay) all fails, record a clear cause;
  // the ack uses it in place of the vague "search timeout" so the page can stop its spinner and show a readable hint.
  std::string fail;
  int        id = 0;
  int64_t    key = 0;
  bool       fromLink = false;
  std::string opName = "ask";    // Ack op name (ask / balance)
  int        side = 0;          // Side to move in the engine, derived from the **actual position sent to the engine** (authoritative)
  bool       scan = false;      // Defend scan (YXSEARCHDEFEND, full multi-PV)
  bool       noTick = false;    // Review batches and other requests that only need the final reply: skip the progress ticks
  int        outstanding = 0;   // Number of YXNBEST moves issued but not yet answered with a bare coordinate
  bool       drainBooked = false;  // Whether this invalidation has already been accounted for (avoid double counting on op and teardown paths)
  // VCT/VCF reconnaissance (`YXVCT`) replies with a single YXVCTLINE/YXVCTNONE line and emits
  // no INFO blocks on purpose. The "no INFO for 1.5 s" silence watchdog must not mistake that
  // for a swallowed ask and restart the engine under it.
  bool       expectVct = false;
  ParseState ps;
  DWORD      t0 = 0;
  DWORD      lastTick = 0;
  // Call-layer instrumentation: command issued -> first INFO; parsed snapshot -> PostPage return (PV -> UI).
  DWORD      tWriteMs = 0;
  DWORD      firstInfoMs = 0;
  bool       firstTick = false;   // first progress tick of this ask has been pushed
  DWORD      tickCostSum = 0;
  DWORD      tickCostMax = 0;
  int        tickCostN = 0;
  uint64_t   writes0 = 0;
};
static Cur                     g_cur;
static std::mutex              g_stMu;
static std::condition_variable g_stCv;
// Bare moves still owed by invalidated searches: their acks must not write into the current ask's state
static int                     g_drain = 0;
// YXHASHCLEAR ack (engine prints `MESSAGE Transposition table cleared.`); guarded by g_stMu
static bool                    g_hashCleared = false;
// Tick push interval. User asked to slow the win-rate numbers to 3/s:
// the old 120 ms (~8.3/s) serialized the whole candidate JSON each time and pushed it through the WebView message pump;
// during evaluation an 8-thread engine saturates all physical cores and those messages competed with search.
// 333 ms = 3/s leaves the engine untouched and the numbers readable.
static const DWORD             kTickMs = 333;

struct Pending { AskRequest req; int id = 0; bool fromLink = false; };
static std::deque<Pending>     g_queue;
static std::mutex              g_qMu;
static std::condition_variable g_qCv;
static std::thread             g_worker;
static bool                    g_workerRun = false;
static bool                    g_workerStop = false;
// Heartbeat thread (user: "analysis often does not re-evaluate after a move, dashboard sticks on the previous move"):
// ticks used to fire only when OnEngineLine saw an INFO line - a Rapfi deep-think iteration can take tens of seconds
// with no new INFO, so the page received no frames at all (the live budget is 3600000 ms and never self-closes).
// This heartbeat keeps sending ticks at kTickMs while a search is in flight, using the last parsed state:
// depth/eval freeze at the last completed iteration (correct), while elapsed time and nodes keep refreshing.
static std::thread             g_tickThread;
static std::atomic<bool>       g_tickRun{false};

// Reader/parser split: the reader thread only does large-buffer ReadFile into a lock-free SPSC byte ring;
// line scanning, protocol parsing and JSON serialization moved to a dedicated parser thread. In the old single-thread
// model parsing (worst with 80 candidates x 6-move PVs) blocked ReadFile: once the 1 MB pipe filled the engine
// blocked writing stdout, the search thread stalled too, and the same 2 s budget produced far less search.
// The ring is single-producer/single-consumer: only the reader writes head, only the parser writes tail; no locks.
struct ByteRing {
  static constexpr size_t kCap = 8u << 20;   // 8 MiB (power of two, so index = mask)
  char* buf = nullptr;
  std::atomic<uint64_t> head{0};         // Producer's cumulative bytes written
  std::atomic<uint64_t> tail{0};         // Consumer's cumulative bytes read
  std::atomic<bool>     done{false};
  HANDLE                ev = nullptr;    // Auto-reset event: wakes the parser thread when new bytes arrive
};
static std::atomic<uint64_t> g_linesParsed{0};
static std::atomic<uint64_t> g_writeCalls{0};
static std::atomic<uint64_t> g_ringFullWaits{0};   // Spins caused by a full ring (normally always 0)

static int g_usrThreads = 0;   // 0 = auto (floor(physical cores / 2))
static int g_usrHashMB  = 0;   // 0 = auto (512 MB)

// ---- Forward declarations ----
static void WriteRaw(const std::string& text);
static bool EnsureAlive();
static void ReaderThread(HANDLE out, int myGen, ByteRing* ring);
static void ParserThread(ByteRing* ring, int myGen);
static void OnEngineLine(const std::string& line);
static void StartWorker();
static void DoAsk(const AskRequest& req, int id, bool fromLink);
static std::string BuildAskCmds(const AskRequest& req, bool forceFull = false);
static std::string ResJson(const Cur& c);
static void SavePrefs(int threads, int hashMB);
static std::wstring PrefFile();
static int MaxThreads();
static int EffectiveThreads();
static int EffectiveHashKB();

// ============================================================ 3) ISA detection / variants
struct CpuCaps { bool sse = false, sse41 = false, avx2 = false, avx512f = false, avx512vnni = false, avxvnni = false; };

static CpuCaps CpuIdCaps() {
  CpuCaps c;
  int r[4] = {0, 0, 0, 0};
  __cpuidex(r, 0, 0);
  // Keep the max basic leaf before any other leaf overwrites r[0] (the old code tested the
  // leaf-1 signature against 7, then read leaf 7 on pre-Ivy Bridge CPUs that lack it).
  const unsigned maxLeaf = (unsigned)r[0];
  if (maxLeaf < 1) return c;
  __cpuidex(r, 1, 0);
  const unsigned ecx1 = (unsigned)r[2];
  c.sse    = true;                                   // x86-64 baseline (SSE2) build
  c.sse41  = (ecx1 & (1u << 19)) != 0;               // diagnostic only; sse tier is baseline SSE2
  const bool osxsave = (ecx1 & (1u << 27)) != 0;
  const bool avxSup  = (ecx1 & (1u << 28)) != 0;
  unsigned long long xcr0 = 0;
#if defined(_MSC_VER) || defined(__clang__)
  if (osxsave) xcr0 = _xgetbv(0);
#endif
  const bool xmmYmm = osxsave && (xcr0 & 0x06) == 0x06;   // XMM + YMM state saved by the OS
  const bool zmm    = osxsave && (xcr0 & 0xE6) == 0xE6;   // + opmask, ZMM_Hi256, Hi16_ZMM
  if (maxLeaf < 7) return c;
  __cpuidex(r, 7, 0);
  // CPUID leaf 7 subleaf 1 must be checked for existence first (user: "my CPU may not support AVX-VNNI").
  // By spec an unsupported subleaf returns zero, but some older CPUs/VMs echo subleaf 0 data, which would
  // falsely mark AVX-VNNI available and crash with 0xC000001D (illegal instruction). Gate strictly on maxSubLeaf.
  const unsigned maxSub = (unsigned)r[0];
  const bool avx2bit = ((unsigned)r[1] >> 5) & 1;
  const bool f512 = ((unsigned)r[1] >> 16) & 1, dq = ((unsigned)r[1] >> 17) & 1,
             bw = ((unsigned)r[1] >> 30) & 1, vl = ((unsigned)r[1] >> 31) & 1;
  const bool v512 = ((unsigned)r[2] >> 11) & 1;
  c.avx2       = avxSup && xmmYmm && avx2bit;
  c.avx512f    = c.avx2 && zmm && f512 && dq && bw && vl;
  c.avx512vnni = c.avx512f && v512;
  if (maxSub >= 1) {
    __cpuidex(r, 7, 1);
    c.avxvnni = c.avx2 && (((unsigned)r[0] >> 4) & 1) != 0;
  }
  return c;
}

static std::string CpuFingerprint() {
  int r[4] = {0, 0, 0, 0};
  __cpuidex(r, 0, 0);
  unsigned vendor[3] = {(unsigned)r[1], (unsigned)r[3], (unsigned)r[2]};
  unsigned maxLeaf = (unsigned)r[0];
  unsigned sig = 0, feat7 = 0, feat7c = 0, feat7_1 = 0;
  unsigned long long xcr0 = 0;
  if (maxLeaf >= 1) {
    __cpuidex(r, 1, 0); sig = (unsigned)r[0];
    if (((unsigned)r[2] & (1u << 27)) != 0) xcr0 = _xgetbv(0);
  }
  if (maxLeaf >= 7) {
    __cpuidex(r, 7, 0);
    feat7 = (unsigned)r[1]; feat7c = (unsigned)r[2];
    if ((unsigned)r[0] >= 1) { __cpuidex(r, 7, 1); feat7_1 = (unsigned)r[0]; }
  }
  char b[224];
  snprintf(b, sizeof(b), "%08X%08X%08X-%08X-%08X%08X-%08X-%d-%llX",
           vendor[0], vendor[1], vendor[2], sig, feat7, feat7c, feat7_1, host::LogicCores(), xcr0);
  return std::string(b);
}

// Found the real culprit (user reported a strength drop after a rebuild):
// the auto-bench mis-classified **avx2** as fastest and cached it in .variant-bench (see bench notes below),
// and Probe preferred it, so the build actually ran a 3x slower variant (lower speed, lower accuracy).
// Two guards: (1) bench only compares within the same width tier (avx2 can never displace the avx512 family);
// (2) tier order puts avx512 ahead of avxvnni (512-bit VNNI and non-VNNI both beat 256-bit).
// Re-check (user: "Rapfi got weaker"): the 10-24 PGO build of avx512vnni
// managed only 160k-200k nps in several middlegame positions (non-PGO ~2M), depth fell from 22-24 to
// 15-17 and accuracy collapsed with it. The shipped avx512vnni was reverted to the stable non-PGO build.
// Re-benchmark (3s x 6 positions x 3 rounds, 8 threads, 1 GB hash): non-PGO avx512vnni 2684k nps /
// depth 24.7 / 4.9M nodes, avx512 2483k / 23.6 / 4.4M - VNNI is ~8% faster and ~1 ply deeper,
// so VNNI is first choice again (it is no longer that 10x-slower PGO build).
static const char* kVariantOrder[] = {"avx512vnni", "avx512", "avxvnni", "avx2", "sse"};

static bool VariantCpuOk(const std::string& v, const CpuCaps& c) {
  if (v == "avx512vnni") return c.avx512vnni;
  if (v == "avxvnni")    return c.avxvnni;
  if (v == "avx512")     return c.avx512f;
  if (v == "avx2")       return c.avx2;
  return true;
}

// Width tier (only used to forbid cross-tier overrides, not as a speed ranking):
// 512-bit (avx512/avx512vnni)=3, 256-bit VNNI=2, 256-bit AVX2=1, SSE=0
static int VariantTier(const std::string& v) {
  if (v == "avx512vnni" || v == "avx512") return 3;
  if (v == "avxvnni") return 2;
  if (v == "avx2")    return 1;
  return 0;
}

// Highest tier supported by **this machine** (avx512 family=3 / avxvnni=2 / avx2=1)
static int TopTier(const CpuCaps& c) {
  if (c.avx512f) return 3;
  if (c.avxvnni) return 2;
  if (c.avx2)    return 1;
  return 0;
}

// First-run fallback validation: actually run a search; the variant is usable only if it returns a bare move
static bool SmokeVariantOk(const std::wstring& dir, const std::string& name) {
  std::wstring exe = Join(dir, std::wstring(L"RapfiEngine-") + Utf8ToWide(name) + L".exe");
  SECURITY_ATTRIBUTES sa = {};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr;
  if (!CreatePipe(&inR, &inW, &sa, 0)) return false;
  if (!CreatePipe(&outR, &outW, &sa, 0)) { CloseHandle(inR); CloseHandle(inW); return false; }
  SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = inR; si.hStdOutput = outW; si.hStdError = outW;
  PROCESS_INFORMATION pi = {};
  std::wstring cmd = L"\"" + exe + L"\"";
  std::vector<wchar_t> cbuf(cmd.begin(), cmd.end());
  cbuf.push_back(0);
  if (!CreateProcessW(nullptr, cbuf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                      nullptr, dir.c_str(), &si, &pi)) {
    CloseHandle(inR); CloseHandle(inW); CloseHandle(outR); CloseHandle(outW);
    return false;
  }
  CloseHandle(pi.hThread);
  HANDLE job = host::Job();
  if (job) AssignProcessToJobObject(job, pi.hProcess);
  host::ChildTracked(pi.hProcess);
  CloseHandle(inR);
  CloseHandle(outW);
  const char* script =
      "START 15\nINFO RULE 0\nINFO TIMEOUT_TURN 300\nINFO TIMEOUT_MATCH 5000\n"
      "INFO TIME_LEFT 5000\nYXBOARD 7,7,1 7,8,2 DONE\nYXNBEST 1\n";
  DWORD written = 0;
  WriteFile(inW, script, (DWORD)strlen(script), &written, nullptr);
  CloseHandle(inW);

  bool sawMove = false;
  std::string pending;
  char rb[4096];
  const DWORD t0 = NowMs();
  while (NowMs() - t0 < 5000) {
    DWORD avail = 0;
    if (PeekNamedPipe(outR, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
      DWORD n = 0;
      DWORD want = avail > (DWORD)sizeof(rb) ? (DWORD)sizeof(rb) : avail;
      if (ReadFile(outR, rb, want, &n, nullptr) && n > 0) {
        pending.append(rb, n);
        size_t pos = 0;
        while ((pos = pending.find('\n')) != std::string::npos) {
          std::string line = pending.substr(0, pos);
          pending.erase(0, pos + 1);
          if (!line.empty() && line.back() == '\r') line.pop_back();
          if (IsBareMove(line)) sawMove = true;
        }
      }
    }
    DWORD code = 0;
    if (GetExitCodeProcess(pi.hProcess, &code) && code != STILL_ACTIVE) {
      TerminateProcess(pi.hProcess, 0);
      CloseHandle(pi.hProcess);
      CloseHandle(outR);
      return sawMove && code == 0;
    }
    if (sawMove) break;
    Sleep(40);
  }
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  if (code == STILL_ACTIVE) TerminateProcess(pi.hProcess, 0);
  CloseHandle(pi.hProcess);
  CloseHandle(outR);
  return sawMove && (code == 0 || code == STILL_ACTIVE);
}

// and the process exits cleanly.
// ============================================================ 3a) On-machine variant bench (auto-bench)
// On a 8845H/Zen4, avx512 and avx512vnni are within thermal noise of each other (avx2 is clearly slower),
// same-tier variants - on a 8845H/Zen4, avx512 and avx512vnni are within thermal noise of each other (avx2 is clearly slower),
// so real speed must be **measured**. Init runs a short bench on a background thread: each candidate gets a warm-up game plus
// two scoring games on a fixed middlegame compared by TOTALNODES (best round wins, resisting occasional preemption);
// the winner is written to .variant-bench (with a CPU fingerprint, invalidated on a different machine) and Probe()
static long long BenchOneRound(const std::wstring& dir, const std::string& name, int threads) {
  std::wstring exe = Join(dir, std::wstring(L"RapfiEngine-") + Utf8ToWide(name) + L".exe");
  SECURITY_ATTRIBUTES sa = {};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr;
  if (!CreatePipe(&inR, &inW, &sa, 0)) return -1;
  if (!CreatePipe(&outR, &outW, &sa, 0)) { CloseHandle(inR); CloseHandle(inW); return -1; }
  SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = inR; si.hStdOutput = outW; si.hStdError = outW;
  PROCESS_INFORMATION pi = {};
  std::wstring cmd = L"\"" + exe + L"\"";
  std::vector<wchar_t> cbuf(cmd.begin(), cmd.end());
  cbuf.push_back(0);
  if (!CreateProcessW(nullptr, cbuf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                      nullptr, dir.c_str(), &si, &pi)) {
    CloseHandle(inR); CloseHandle(inW); CloseHandle(outR); CloseHandle(outW);
    return -1;
  }
  CloseHandle(pi.hThread);
  HANDLE job = host::Job();
  if (job) AssignProcessToJobObject(job, pi.hProcess);
  host::ChildTracked(pi.hProcess);
  CloseHandle(inR);
  // prefers it after an explicit user choice and before .variant-ok. If the engine is idle and the variant differs, hot-swap
  std::string script =
      "START 15\nINFO RULE 0\nINFO SHOW_DETAIL 2\nINFO THREAD_NUM " + std::to_string(threads) +
      "\nINFO HASH_SIZE 65536\nINFO PONDERING 0\nINFO TIMEOUT_MATCH 6000000\nINFO TIME_LEFT 6000000\n"
      "INFO TIMEOUT_TURN 500\n"
      "YXBOARD 7,7,1 7,8,2 8,8,1 6,7,2 8,7,1 6,8,2 9,9,1 DONE\nYXNBEST 1\n";
  DWORD written = 0;
  WriteFile(inW, script.data(), (DWORD)script.size(), &written, nullptr);
  CloseHandle(inW);

  long long nodes = 0;
  bool sawMove = false;
  std::string pending;
  char rb[4096];
  const DWORD t0 = NowMs();
  while (NowMs() - t0 < 4000) {
    DWORD avail = 0;
    if (PeekNamedPipe(outR, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
      DWORD n = 0;
      DWORD want = avail > (DWORD)sizeof(rb) ? (DWORD)sizeof(rb) : avail;
      if (ReadFile(outR, rb, want, &n, nullptr) && n > 0) {
        pending.append(rb, n);
        size_t pos = 0;
        while ((pos = pending.find('\n')) != std::string::npos) {
          std::string line = pending.substr(0, pos);
          pending.erase(0, pos + 1);
          if (!line.empty() && line.back() == '\r') line.pop_back();
          if (line.compare(0, 16, "INFO TOTALNODES ") == 0) {
            long long v = _atoi64(line.c_str() + 16);
            if (v > nodes) nodes = v;
          } else if (IsBareMove(line)) {
            sawMove = true;
          }
        }
      }
    }
    if (sawMove) break;
    DWORD code2 = 0;
    if (GetExitCodeProcess(pi.hProcess, &code2) && code2 != STILL_ACTIVE) break;
    Sleep(30);
  }
  DWORD code = 0;
  GetExitCodeProcess(pi.hProcess, &code);
  if (code == STILL_ACTIVE) TerminateProcess(pi.hProcess, 0);
  CloseHandle(pi.hProcess);
  CloseHandle(outR);
  return sawMove ? nodes : -1;
}

static std::atomic<bool> g_benchRun{false};

static void BenchThreadMain() {
  // (restart the process); if busy, the change takes effect on the next launch.
  for (int i = 0; i < 8 && g_benchRun; ++i) Sleep(500);
  if (!g_benchRun) return;
  CpuCaps caps = CpuIdCaps();
  // [SCI] Bench with a single thread: relative variant speed ranking is stable
  // across thread counts, so a full-core bench would burn CPU for no ranking value.
  int threads = 1;
  std::string cur = g_variant;                 // Fixed middlegame position (7 moves, no forced win; same as thread-quality.js POS[1]), 1 s budget compared by TOTALNODES.

  // Wait out the startup CPU spike (pages and recognition all competing) before measuring, or results are skewed.
  // logged avx512vnni=1099k, avx512=1231k, avx2=1783k, apparently 62% faster for avx2;
  // but re-testing avx2 and avx512vnni on the same fixed 8-thread position gave ~1.1M nodes/s for both (2% apart).
  // logged avx512vnni=1099k, avx512=1231k, avx2=1783k, apparently 62% faster for avx2;
  struct Cand { std::string name; long long s[3]; bool dead; long long score; };
  std::vector<Cand> cands;
  const int topTier = TopTier(caps);
  for (const char* v : kVariantOrder) {
    std::string name(v);
    if (name == "sse") break;                  // but re-testing avx2 and avx512vnni on the same fixed 8-thread position gave ~1.1M nodes/s for both (2% apart).
    if (!VariantCpuOk(name, caps)) continue;
    // 2026-10-25: compare only within the same tier (this machine's avx512 family -> only avx512/avx512vnni compete).
    // sse is a last-resort fallback and is excluded from the bench
    // Compare only within the same tier (this machine's avx512 family -> only avx512/avx512vnni compete).
    if (VariantTier(name) != topTier) continue;
    if (!FileExists(Join(g_dir, std::wstring(L"RapfiEngine-") + Utf8ToWide(name) + L".exe"))) continue;
    cands.push_back({name, {-1, -1, -1}, false, -1});
  }
  if (cands.size() <= 1 || !g_benchRun) return;
  for (auto& c : cands) {                      // Node count in a 1 s game is highly sensitive to an early forced win or differing reached depths; a cross-tier winner
    if (!g_benchRun) return;
    if (BenchOneRound(g_dir, c.name, threads) < 0) {
      ELOG("auto-bench: " + c.name + " 跑不动（非法指令？）跳过");
      c.dead = true;
    }
  }
  // [SCI] One round per variant is enough for ranking (median of 3 adds little).
  for (int r = 0; r < 1 && g_benchRun; ++r)
    for (auto& c : cands) {
      if (c.dead || !g_benchRun) continue;
      c.s[r] = BenchOneRound(g_dir, c.name, threads);
    }

  std::string log;
  std::string best;
  long long bestN = -1, curN = -1;
  for (auto& c : cands) {
    if (c.dead) continue;
    long long v[3];
    int n = 0;
    for (long long x : c.s) if (x > 0) v[n++] = x;
    long long sc = -1;
    if (n >= 3)      sc = std::max(std::min(v[0], v[1]), std::min(std::max(v[0], v[1]), v[2]));
    else if (n == 2) sc = std::min(v[0], v[1]);
    else if (n == 1) sc = v[0];
    if (sc < 0) continue;
    c.score = sc;
    log += c.name + "=" + std::to_string(sc / 1000) + "k ";
    if (sc > bestN) { bestN = sc; best = c.name; }
    if (c.name == cur) curN = sc;
  }
  if (!g_benchRun || best.empty()) return;
  // would be the 3x-slower avx2 (a past incident). Cross-tier speed is a known fact and needs no measurement.
  if (VariantTier(best) < TopTier(caps)) { ELOG("auto-bench: 判定跨档，忽略（" + best + "）"); return; }
  // Do not switch when the current variant is within 12% of the best: same-tier variants sit inside thermal noise (measured avx512 vs avx512vnni
  // re-test differed 2%); restarting the engine for 5% noise just throws away a full hash table.
  if (curN > 0 && curN * 100 >= bestN * 88) best = cur;
  ELOG("auto-bench（T" + std::to_string(threads) + " 节点/局，1 轮）: " + log + "→ " + best);
  {
    FILE* f = _wfopen(Join(g_dir, L".variant-bench").c_str(), L"wb");
    if (f) {
      std::string rec = best + " " + CpuFingerprint() + "\n";
      fwrite(rec.data(), 1, rec.size(), f);
      fclose(f);
    }
  }
  if (best == cur || !g_variantOverride.empty()) return;   // Do not switch when the current variant is within 12% of the best: same-tier variants sit inside thermal noise
  bool busy = false;
  { std::lock_guard<std::mutex> ls(g_stMu); busy = g_cur.active || g_cur.alive; }
  if (busy) { ELOG("auto-bench: 引擎忙，" + best + " 下次启动生效"); return; }
  g_probed = false; g_avail = false; g_variant.clear();
  if (g_e.alive) {
    std::lock_guard<std::mutex> lk(g_e.spawnMu);
    if (g_e.hProcess) { TerminateProcess(g_e.hProcess, 0); CloseHandle(g_e.hProcess); g_e.hProcess = nullptr; }
    { std::lock_guard<std::mutex> lw(g_writeMu); if (g_e.hStdin) { CloseHandle(g_e.hStdin); g_e.hStdin = nullptr; } }
    g_e.alive = false;
    { std::lock_guard<std::mutex> ls(g_stMu);
      g_cur.active = false; g_cur.alive = false; g_cur.done = true; g_drain = 0; }
    g_stCv.notify_all();
  }
  ELOG("auto-bench: 热切换 → " + best + "（下次 ask 生效）");
  host::OnVariantChanged();
}


static std::string ReadBenchCache() {
  FILE* f = _wfopen(Join(g_dir, L".variant-bench").c_str(), L"rb");
  if (!f) return std::string();
  char buf[256] = {0};
  size_t n = fread(buf, 1, sizeof(buf) - 1, f);
  fclose(f);
  std::string cached(buf, n);
  while (!cached.empty() && (cached.back() == '\n' || cached.back() == '\r' || cached.back() == ' '))
    cached.pop_back();
  size_t sp = cached.find(' ');
  std::string v = (sp != std::string::npos) ? cached.substr(0, sp) : cached;
  std::string fp = (sp != std::string::npos) ? cached.substr(sp + 1) : std::string();
  if (v.empty() || fp != CpuFingerprint()) return std::string();
  // (re-test avx512 vs avx512vnni differs by 2%); restarting the engine for 5% noise just throws away a full hash table.
  // Already chosen by the user / already the current variant
  CpuCaps caps = CpuIdCaps();
  if (VariantTier(v) < TopTier(caps)) {
    ELOG("auto-bench 缓存跨档（" + v + " 低于本机最高档位）→ 作废");
    return std::string();
  }
  return v;
}

static std::string ReadEngineSourceTag(const std::string& variant) {
  FILE* f = _wfopen(Join(g_dir, L"engines.json").c_str(), L"rb");
  if (!f) return std::string();
  std::string all;
  char b[4096];
  size_t n = 0;
  while ((n = fread(b, 1, sizeof(b), f)) > 0) all.append(b, n);
  fclose(f);
  size_t p = all.find("\"" + variant + "\"");
  if (p == std::string::npos) return std::string();
  size_t s = all.find("\"source\"", p);
  if (s == std::string::npos) return std::string();
  return QStr(all.substr(s), "source");
}

static bool Probe() {
  if (g_probed) return g_avail;
  g_probed = true;
  std::wstring dir = Join(host::EngineDir(), L"rapfi-native");
  if (!FileExists(Join(dir, L"config.toml"))) {
    g_diag = "rapfi-native/config.toml 不存在";
    ELOG("探测失败：" + g_diag);
    return false;
  }
  g_dir = dir;
  CpuCaps caps = CpuIdCaps();
  // Hard guard: a cached variant must be this machine's highest tier. A bench once wrote avx2 (3x slower) into the // cache and it took over execution -> all old caches are discarded; a different tier counts as no cache at all.
  // A variant chosen on the page takes priority over auto-detection; an invalid or missing file clears it and falls back to auto (no error, no stall).
  if (!g_variantOverride.empty()) {
    if (VariantCpuOk(g_variantOverride, caps) &&
        FileExists(Join(dir, std::wstring(L"RapfiEngine-") + Utf8ToWide(g_variantOverride) + L".exe"))) {
      g_variant = g_variantOverride;
      g_avail   = true;
      ELOG("可用（用户指定变体）：variant=" + g_variant);
      return true;
    }
    ELOG("用户指定的变体不可用 → 回退自动探测：" + g_variantOverride);
    g_variantOverride.clear();
  }
  ELOG("cpuid: sse41=" + std::string(caps.sse41 ? "1" : "0") +
       " avx2=" + std::string(caps.avx2 ? "1" : "0") +
       " avx512f=" + std::string(caps.avx512f ? "1" : "0") +
       " avx512vnni=" + std::string(caps.avx512vnni ? "1" : "0") +
       " avxvnni=" + std::string(caps.avxvnni ? "1" : "0"));

  {  // Cache of the fastest variant measured on this machine (written by the background bench thread; carries a CPU fingerprint and is invalidated on a different machine).
     // Ranked after an explicit user choice but before .variant-ok (last successful) - a measured winner beats a lucky previous run.
    std::string v = ReadBenchCache();
    if (!v.empty() && VariantCpuOk(v, caps) &&
        FileExists(Join(dir, std::wstring(L"RapfiEngine-") + Utf8ToWide(v) + L".exe"))) {
      g_variant = v;
      g_avail = true;
      ELOG("可用（本机实测最快）：variant=" + g_variant);
      return true;
    }
    if (!v.empty()) ELOG(".variant-bench 与本机不匹配 → 跳过（" + v + "）");
  }

  {  // Cache of the last successful variant (CPU fingerprinted; invalidated when the machine or directory changes)
    FILE* f = _wfopen(Join(dir, L".variant-ok").c_str(), L"rb");
    if (f) {
      char buf[256] = {0};
      size_t n = fread(buf, 1, sizeof(buf) - 1, f);
      fclose(f);
      std::string cached(buf, n);
      while (!cached.empty() && (cached.back() == '\n' || cached.back() == '\r')) cached.pop_back();
      std::string v = cached, fp;
      size_t sp = cached.find(' ');
      if (sp != std::string::npos) { v = cached.substr(0, sp); fp = cached.substr(sp + 1); }
      if (!fp.empty() && fp == CpuFingerprint() && VariantCpuOk(v, caps) &&
          FileExists(Join(dir, std::wstring(L"RapfiEngine-") + Utf8ToWide(v) + L".exe"))) {
        g_variant = v;
        g_avail = true;
        ELOG("可用（沿用上次的变体）：variant=" + g_variant);
        return true;
      }
      if (!v.empty()) ELOG(".variant-ok 与本机 CPU 不匹配 → 作废，重新探测");
    }
  }

  std::string firstOk;
  for (const char* v : kVariantOrder) {
    if (!FileExists(Join(dir, std::wstring(L"RapfiEngine-") + Utf8ToWide(v) + L".exe"))) continue;
    if (v == g_badVariant) continue;
    if (!VariantCpuOk(v, caps)) continue;
    if (firstOk.empty()) firstOk = v;
    if (SmokeVariantOk(dir, v)) { g_variant = v; break; }
    ELOG(std::string("variant=") + v + " 冒烟失败（CPU 不支持该指令集？）→ 降一档");
  }
  if (g_variant.empty()) {
    g_variant = firstOk;
    if (g_variant.empty() && FileExists(Join(dir, L"RapfiEngine-sse.exe"))) g_variant = "sse";
  }
  if (g_variant.empty()) {
    g_diag = "rapfi-native/ 里没有可在本机运行的引擎 exe";
    ELOG(g_diag);
    return false;
  }
  g_avail = true;
  {
    FILE* f = _wfopen(Join(dir, L".variant-ok").c_str(), L"wb");
    if (f) {
      std::string rec = g_variant + " " + CpuFingerprint();
      fwrite(rec.data(), 1, rec.size(), f);
      fclose(f);
    }
  }
  ELOG("可用：variant=" + g_variant + " dir=" + WideToUtf8(dir));
  return true;
}

// ============================================================ 4) Resources / preferences
static int MaxThreads() {
  int phys = host::PhysCores();
  int mx = phys > 2 ? phys - 1 : (phys > 1 ? 2 : 1);
  int hostMax = host::ThreadsMaxHost();
  if (hostMax > mx) mx = hostMax;   // Host ceiling: logical cores incl. SMT (measured best on 8C/16T)
  return mx < 1 ? 1 : mx;
}
static int DefaultThreads() {
  // Same convention as the host's ThreadsDefault(): default to half of the logical processors,
  // while the user-selectable ceiling (MaxThreads) stays at the full logical count.
  int t = (host::ThreadsMaxHost() + 1) / 2;
  return t < 1 ? 1 : t;
}
static int DefaultHashKB() {
  // [SCI] RAM-adaptive default. Larger transposition tables reduce re-searches of
  // repeated positions within the same time budget, the cheapest depth gain on
  // 20x20 boards; the host process is long-lived and extra table memory barely
  // affects other programs as long as the pagefile is untouched. The old tiers
  // (512 MB only from 16 GB) were too conservative for 32/64 GB machines.
  // Thresholds must use Windows' reported physical memory, not nominal capacity:
  // GlobalMemoryStatusEx often reports ~32060 MB on 32 GB systems due to
  // integrated graphics/firmware reservations, so a 32768 threshold drops a tier.
  long long ramMB = host::TotalPhysKB() / 1024;
  if (ramMB >= 30000) return 1536 * 1024;   // ~32 GB+ -> 1.5 GB
  if (ramMB >= 15000) return 1024 * 1024;   // ~16 GB   -> 1 GB
  if (ramMB >= 7500)  return 512 * 1024;    // ~8 GB    -> 512 MB
  return 256 * 1024;                        // 8 GB 以下 -> 256 MB
}
static int ClampHashKB(int kb) {
  long long ramKB = host::TotalPhysKB();
  long long hi = std::min<long long>(8192LL * 1024, std::max<long long>(262144, ramKB / 4));
  if (kb < 131072) kb = 131072;  // [SCI] floor 128 MB (was 256 MB)
  if (kb > (int)hi) kb = (int)hi;
  return kb;
}
static int EffectiveThreads() {
  int t = g_usrThreads > 0 ? g_usrThreads : DefaultThreads();
  return std::max(1, std::min(t, MaxThreads()));
}
static int EffectiveHashKB() {
  int kb = ClampHashKB(g_usrHashMB > 0 ? g_usrHashMB * 1024 : DefaultHashKB());
  // A page-supplied value of 512 is usually not a deliberate user choice: the
  // legacy frontend migration hashTuned512 clamps every value above 512 back to
  // 512 on each start, so "512 in settings" does not express user intent.
  // Raise only that legacy clamped value according to installed RAM; explicit
  // other choices are left untouched.
  if (g_usrHashMB == 512) {
    const long long ramMB = host::TotalPhysKB() / 1024;
    if (ramMB >= 30000)      kb = std::max(kb, 1536 * 1024);
    else if (ramMB >= 15000) kb = std::max(kb, 1024 * 1024);
    kb = ClampHashKB(kb);
  }
  return kb;
}

// User preferences must survive Temp cleanup / reboots: keep them next to state.json in
// %LOCALAPPDATA%\MeterGomoku instead of %TEMP%. The old %TEMP% file is read once and migrated.
static std::wstring PersistDir() {
  wchar_t b[MAX_PATH] = {0};
  if (GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH) && b[0]) {
    std::wstring d = std::wstring(b) + L"\\MeterGomoku";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
  }
  return host::EngineDir();
}
static std::wstring PrefFile() {
  std::wstring f = Join(PersistDir(), L"GomokuTrainer.engine");
  if (!FileExists(f)) {
    wchar_t tmp[MAX_PATH] = {0};
    if (GetTempPathW(MAX_PATH, tmp) > 0) {
      std::wstring legacy = Join(std::wstring(tmp), L"GomokuTrainer.engine");
      if (FileExists(legacy)) CopyFileW(legacy.c_str(), f.c_str(), FALSE);
    }
  }
  return f;
}
static void SavePrefs(int threads, int hashMB) {
  // 0|0 means "auto" and must be written too: otherwise resetting a manual choice back to
  // auto was never persisted and the old thread/hash values came back on the next launch.
  std::string line = std::to_string(threads > 0 ? threads : 0) + "|" +
                     std::to_string(hashMB > 0 ? hashMB : 0);
  FILE* f = _wfopen(PrefFile().c_str(), L"wb");
  if (!f) return;
  fwrite(line.data(), 1, line.size(), f);
  fflush(f);   // Persist immediately: a hard kill must not lose it
  fclose(f);
}

void SetUserPrefs(int threads, int hashMB) {
  g_usrThreads = threads > 0 ? threads : 0;
  g_usrHashMB  = hashMB > 0 ? hashMB : 0;
  SavePrefs(g_usrThreads, g_usrHashMB);
  int t  = EffectiveThreads();
  int kb = EffectiveHashKB();
  if (t == g_appliedThreads && kb == g_appliedHashKB) return;
  // While a search is running the engine ignores every command except STOP, so an INFO
  // sent now would be silently dropped while g_applied* already claimed it was applied.
  // In that case BuildAskCmds() prepends the pending thread/hash commands to the next ask.
  bool busy = false;
  {
    std::lock_guard<std::mutex> lk(g_stMu);
    busy = g_cur.active && !g_cur.done && g_cur.alive;
  }
  if (g_e.alive.load() && !busy) {
    std::string cmd;
    if (t != g_appliedThreads) cmd += "INFO THREAD_NUM " + std::to_string(t) + "\n";
    if (kb != g_appliedHashKB) cmd += "INFO HASH_SIZE " + std::to_string(kb) + "\n";
    g_appliedThreads = t;
    g_appliedHashKB = kb;
    WriteRaw(cmd);
  }
  ELOG("配置生效：threads=" + std::to_string(t) + " hashKB=" + std::to_string(kb));
}

void LoadPrefs() {
  FILE* f = _wfopen(PrefFile().c_str(), L"rb");
  if (f) {
    char buf[64] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    int t = 0, h = 0;
    if (sscanf(buf, "%d|%d", &t, &h) != 2) { t = 0; h = 0; }
    int t2 = t, h2 = h;
    if (t > 0) {
      t = std::max(1, std::min(t, MaxThreads()));
      if (t != t2) ELOG("LINK_ENG_CLAMP threads " + std::to_string(t2) + " -> " + std::to_string(t));
    }
    if (h > 0) {
      int hc = (int)(ClampHashKB(h * 1024) / 1024);
      if (hc != h2) ELOG("LINK_ENG_CLAMP hashMB " + std::to_string(h2) + " -> " + std::to_string(hc));
      h = hc;
    }
    if (t > 0) g_usrThreads = t;
    if (h > 0) g_usrHashMB  = h;
    if (t != t2 || h != h2) SavePrefs(t, h);
    ELOG("读回用户偏好 threads=" + std::to_string(t) + " hashMB=" + std::to_string(h));
  }
  g_appliedThreads = EffectiveThreads();
  g_appliedHashKB  = EffectiveHashKB();
}

// ============================================================ 5) Process lifecycle
static void WriteRaw(const std::string& text) {
  std::lock_guard<std::mutex> lk(g_writeMu);
  if (!g_e.hStdin) return;
  std::string s = text;
  if (s.empty() || s.back() != '\n') s += "\n";
  // One message = one WriteFile (multiple commands are already merged into a single string in BuildAskCmds / boot to cut syscalls);
  // pipe writes may be short, so loop to complete them instead of dropping the tail.
  g_writeCalls.fetch_add(1, std::memory_order_relaxed);
  size_t off = 0;
  while (off < s.size()) {
    DWORD wr = 0;
    if (!WriteFile(g_e.hStdin, s.data() + off, (DWORD)(s.size() - off), &wr, nullptr) || wr == 0) {
      ELOG("write FAIL err=" + std::to_string(GetLastError()));
      break;
    }
    off += wr;
  }
}

void BookAttach(const std::string& asciiPathUtf8, int rule, bool readonly) {
  if (!g_e.alive.load()) return;
  if (asciiPathUtf8.empty()) {
    // Same as YixinBoard's "use database moves = 0": detach storage from search.
    WriteRaw("INFO USEDATABASE 0\n");
    ELOG("[book] detach search database");
    return;
  }
  if (rule < 0 || rule > 2) rule = 0;
  // Rapfi's YXSETDATABASE sets DatabaseCfg.url and calls Engine::setupDatabase(),
  // i.e. the loaded book is consulted by the search itself. DATABASE_READONLY
  // keeps our loaded book pristine; the separate DB worker owns all annotations.
  std::string cmd = "INFO DATABASE_READONLY " + std::string(readonly ? "1" : "0") +
                    "\nINFO RULE " + std::to_string(rule) +
                    "\nYXSETDATABASE " + asciiPathUtf8 + "\n";
  {
    // Keep BuildAskCmds() from immediately overwriting the book rule with a stale UI rule.
    // INFO RULE rebuilds the engine board (newGame + clear TT), so the incremental YXTURN
    // bookkeeping from the previous round is no longer valid.
    std::lock_guard<std::mutex> lk(g_stMu);
    g_appliedRule = rule;
    g_seqValid = false;
    g_seqNoIncr = true;
    g_seqBl.clear();
    g_seqWh.clear();
  }
  WriteRaw(cmd);
  ELOG("[book] attach search database rule=" + std::to_string(rule) +
       " ro=" + (readonly ? "1" : "0") + " path=" + asciiPathUtf8);
}

static void SpawnLocked() {
  // Self-healing race: the generation must be incremented **before** killing the old process.
  // The old reader exits via the 'gen mismatch -> return' branch; if we increment only after the new process is up,
  // the old thread first marks g_cur.alive false and the new ask is immediately judged 'engine down'
  // (measured: after self-healing in a storm the ask failed in 15 ms and the page showed offline).
  int myGen = 0;
  {
    std::lock_guard<std::mutex> lk(g_stMu);
    myGen = g_e.gen.fetch_add(1) + 1;
    g_e.alive = false;
  }
  if (g_e.hProcess) { TerminateProcess(g_e.hProcess, 0); CloseHandle(g_e.hProcess); g_e.hProcess = nullptr; }
  { std::lock_guard<std::mutex> lk(g_writeMu); if (g_e.hStdin) { CloseHandle(g_e.hStdin); g_e.hStdin = nullptr; } }

  std::wstring exe = Join(g_dir, std::wstring(L"RapfiEngine-") + Utf8ToWide(g_variant) + L".exe");
  SECURITY_ATTRIBUTES sa = {};
  sa.nLength = sizeof(sa);
  sa.bInheritHandle = TRUE;
  HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr;
  if (!CreatePipe(&inR, &inW, &sa, 0)) return;
  // Give the stdout pipe a 1 MB buffer (default 4 KB). A scan / multi-PV round emits tens of KB;
  // when the reader is occasionally busy building JSON, a full 4 KB pipe blocks the engine on stdout write (search stalls).
  if (!CreatePipe(&outR, &outW, &sa, 1 << 20)) { CloseHandle(inR); CloseHandle(inW); return; }
  SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);

  STARTUPINFOW si = {};
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = inR;
  si.hStdOutput = outW;
  si.hStdError = outW;
  PROCESS_INFORMATION pi = {};
  std::wstring cmd = L"\"" + exe + L"\"";
  std::vector<wchar_t> buf(cmd.begin(), cmd.end());
  buf.push_back(0);
  // CWD must be the engine directory: with NO_COMMAND_MODULES stripping the CLI, config is read only from CWD/exe-level config.toml.
  BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                           nullptr, g_dir.c_str(), &si, &pi);
  CloseHandle(inR);
  CloseHandle(outW);
  if (!ok) {
    CloseHandle(inW); CloseHandle(outR);
    g_diag = "启动引擎进程失败 err=" + std::to_string(GetLastError());
    ELOG(g_diag);
    return;
  }
  CloseHandle(pi.hThread);
  HANDLE job = host::Job();
  if (job) AssignProcessToJobObject(job, pi.hProcess);
  host::ApplyAffinity(pi.hProcess);
  // Do not be too aggressive with CPU priority (user: overheating causes throttling):
  // ABOVE_NORMAL made the engine contend with the UI/recognition for scheduling and hit the thermal wall sooner on laptops.
  // NORMAL still let a full-width search starve the WebView2 renderer on 4-8 thread machines, which
  // showed up as a UI that "sometimes stutters, sometimes freezes". The search is throughput work
  // with a time budget, so it sits just below the UI: BELOW_NORMAL keeps the window at 60 fps and
  // only costs the engine the cycles the desktop is not using.
  SetPriorityClass(pi.hProcess, BELOW_NORMAL_PRIORITY_CLASS);
  host::PinHostAway();
  host::ChildTracked(pi.hProcess);

  g_e.hProcess = pi.hProcess;
  g_e.hStdin   = inW;
  g_e.spoke = false;
  g_e.ready = false;
  g_e.lastOutMs = NowMs();
  g_e.alive = true;
  {
    // New process has taken over: old reader cleanup was (or will be) skipped due to gen mismatch, so mark in-flight asks alive again.
    std::lock_guard<std::mutex> lk(g_stMu);
    g_cur.alive = true;
  }
  // Reader thread + parser thread: the ring's lifetime is owned by the parser thread (it frees itself after reading the done marker).
  ByteRing* ring = new ByteRing();
  ring->buf = new char[ByteRing::kCap];
  ring->ev  = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  std::thread(ParserThread, ring, myGen).detach();
  std::thread(ReaderThread, outR, myGen, ring).detach();

  g_appliedRule    = -1;      // The new process needs rules / thinking mode re-issued
  g_appliedPonder  = -1;
  g_analysisMode   = -1;
  g_appliedVctRecon = -1;
  g_appliedSwapable = -1;
  g_appliedThreads = EffectiveThreads();
  g_appliedHashKB  = EffectiveHashKB();
  // CAUTION_FACTOR (the style caution from Game Setup) is **always** sent at boot, before START.
  // Two reasons:
  // 1) the first Board is created with the user's chosen candidate range, avoiding a save-history -> rebuild-Board -> replay cycle;
  // 2) more importantly, if boot does not send it, the first ask finds candRange still nullopt and
  // the engine source (rapfi/command/gomocup.cpp:294) treats `!prevCandRange.has_value()` as a change,
  // The engine source (rapfi/command/gomocup.cpp:294) treats `!prevCandRange.has_value()` as a change,
  // Sending it up front makes prevCandRange already equal, eliminating that needless clear.
  // (Changing style at runtime needs no restart - the same source hot-rebuilds the Board when the value changes.)
  // SHOW_DETAIL 3 = INFO_DETAIL + INFO_REALTIME. The host parses only `INFO` frames
  int crBoot = (g_candRange >= 0 && g_candRange <= 5) ? g_candRange : 3;
  std::string boot = "INFO CAUTION_FACTOR " + std::to_string(crBoot) + "\n";
  // (EVAL/WINRATE/BESTLINE) and never reads `MESSAGE REALTIME REFRESH`; the 0.44 engine emits a full extra MESSAGE line
  // every round in realtime mode - pure pipe noise. Dropping to 2 keeps all structured
  // candidate data while removing one output stream and one writer contention source.
  // Classical-only evaluation: immediately switch the config to config-classic.toml at startup (that file merely comments out
  boot += "START 15\nINFO RULE 0\nINFO SHOW_DETAIL 2\n";
  // the whole [model.evaluator] table and its weights subtable; all other parameters match this directory's config.toml).
  // Must come **after** START (RELOADCONFIG needs an existing board) and **before** THREAD_NUM/HASH_SIZE
  // - reloadConfig rebuilds the TT from the config's default_tt_size_kb, so placing it later would
  // overwrite the hash size chosen by the user.
  // Ready probe: the ABOUT reply is always ordered after 'model fully loaded' (FIFO pipe); see the Engine::ready comment.
  if (g_weightsMode == "classic") boot += "RELOADCONFIG config-classic.toml\n";
  boot += "INFO THREAD_NUM " + std::to_string(g_appliedThreads) + "\n";
  boot += "INFO HASH_SIZE "  + std::to_string(g_appliedHashKB)  + "\n";
  // Wait until the engine truly 'speaks' (first stdout line) before allowing asks. 0.44 inflates four NNUE weights (38 MB)
  boot += "ABOUT\n";
  WriteRaw(boot);
  ELOG("已启动 " + WideToUtf8(exe) + " (gen=" + std::to_string(myGen) +
       ", threads=" + std::to_string(g_appliedThreads) +
       ", hashKB=" + std::to_string(g_appliedHashKB) + ")");

  // and allocates the hash table on startup, measured 300-800 ms; asks sent in that window time out at 375 ms on the page,
  // return empty candidates, show 'engine not ready' and waste a round. Wait at most 2.5 s, then continue anyway (slow but no deadlock).
  // and allocates the hash table, measured 300-800 ms; asks sent in that window time out at 375 ms on the page,
  // Producer: only 'large-buffer read -> lock-free ring'. Never parse or serialize on this thread, so the pipe is always drained.
  DWORD tSpoke0 = NowMs();
  // 64 KB: one read takes a whole screen of scan output, cutting syscalls to single digits
  for (;;) {
    if (!g_e.alive.load()) break;
    if (g_e.ready.load()) break;
    if (NowMs() - tSpoke0 > 5000) break;
    Sleep(10);
  }
  if (g_e.ready.load())
    ELOG("引擎已就绪（ABOUT 探针用时 " + std::to_string(NowMs() - tSpoke0) + "ms）");
  else
    ELOG("引擎 5s 内没有回应 ABOUT，继续（首次加载模型可能更慢）");
}

static bool EnsureAlive() {
  if (!Probe()) return false;
  std::lock_guard<std::mutex> lk(g_e.spawnMu);
  if (g_e.alive.load()) return true;
  SpawnLocked();
  return g_e.alive.load();
}

static void WitnessCrash(DWORD code) {
  std::string d;
  bool downgrade = false;
  if (code == 0xC000001D) { d = "引擎非法指令退出（本机 CPU 不支持该变体指令集）→ 自动降档"; downgrade = true; }
  else if (code == 0xC0000135 || code == 0xC0000139) { d = "引擎缺少运行库（请安装 VC++ Redistributable x64）"; downgrade = true; }
  else if (code == 0xC0000005) d = "引擎被安全软件拦截或文件损坏（请把 rapfi-native 加入白名单）";
  else { char b[64]; snprintf(b, sizeof(b), "引擎异常退出 code=0x%08lX", (unsigned long)code); d = b; }
  g_diag = d;
  ELOG(d);
  if (downgrade && !g_variant.empty()) {
    g_badVariant = g_variant;
    g_variant.clear();
    g_probed = false;
    g_avail  = false;
    DeleteFileW(Join(g_dir, L".variant-ok").c_str());
    host::UnpinHost();
    ELOG("变体已降档，下次启动引擎时将重挑可用 ISA");
  }
}

// Write into the SPSC ring: only this thread writes head, only the parser writes tail. Yield briefly when full (the 8 MB ring normally never fills).
static void ReaderThread(HANDLE out, int myGen, ByteRing* ring) {
  char* buf = new char[65536];          // The parser thread frees the ring itself once drained
  for (;;) {
    DWORD n = 0;
    if (!ReadFile(out, buf, 65536, &n, nullptr) || n == 0) break;
    // Generation check and state reset must happen under the same lock: otherwise the old thread can pass the check before SpawnLocked
    for (;;) {
      uint64_t h = ring->head.load(std::memory_order_relaxed);
      uint64_t t = ring->tail.load(std::memory_order_acquire);
      if (h - t + n <= ByteRing::kCap) break;
      g_ringFullWaits.fetch_add(1, std::memory_order_relaxed);
      Sleep(0);
    }
    uint64_t h = ring->head.load(std::memory_order_relaxed);
    size_t idx = (size_t)(h & (ByteRing::kCap - 1));
    size_t first = (size_t)n < (ByteRing::kCap - idx) ? (size_t)n : (ByteRing::kCap - idx);
    memcpy(ring->buf + idx, buf, first);
    if (first < (size_t)n) memcpy(ring->buf, buf + first, (size_t)n - first);
    ring->head.store(h + n, std::memory_order_release);
    if (ring->ev) SetEvent(ring->ev);
  }
  delete[] buf;
  CloseHandle(out);
  ring->done.store(true, std::memory_order_release);   // increments the generation and mark g_cur.alive dead after the new ask is created (the same 'engine down' race).
  if (ring->ev) SetEvent(ring->ev);
  DWORD code = 0;
  {
    std::lock_guard<std::mutex> lk(g_stMu);
    // Consumer: split the ring into lines (reuse one std::string per line to avoid a heap allocation each time),
    // then parse the protocol and push. Fully decoupled from the reader thread.
    if (g_e.gen.load() != myGen) return;
    if (g_e.hProcess) GetExitCodeProcess(g_e.hProcess, &code);
    g_e.alive = false;
    g_cur.alive = false;
    g_cur.done = true;
    g_cur.ps.finished = false;
    g_drain = 0;
  }
  g_stCv.notify_all();
  char cb[32];
  snprintf(cb, sizeof(cb), "0x%lX", (unsigned long)code);
  ELOG(std::string("引擎进程退出 code=") + cb);
  if (code != 0) WitnessCrash(code);
}

// Engine 'speaks' (first stdout line)
// Discard all leftover frames from the old process
static void ParserThread(ByteRing* ring, int myGen) {
  std::string line;
  line.reserve(8192);
  uint64_t tail = 0;
  for (;;) {
    if (ring->ev) WaitForSingleObject(ring->ev, 60);
    else Sleep(1);
    uint64_t head = ring->head.load(std::memory_order_acquire);
    while (tail < head) {
      size_t idx = (size_t)(tail & (ByteRing::kCap - 1));
      size_t chunk = (size_t)((head - tail) < (ByteRing::kCap - idx) ? (head - tail) : (ByteRing::kCap - idx));
      const char* p = ring->buf + idx;
      const char* end = p + chunk;
      while (p < end) {
        const char* nl = (const char*)memchr(p, '\n', (size_t)(end - p));
        if (!nl) { line.append(p, (size_t)(end - p)); break; }
        line.append(p, (size_t)(nl - p));
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) {
          g_linesParsed.fetch_add(1, std::memory_order_relaxed);
          g_e.spoke = true;                 // ============================================================ 6) Parser (trust INFO only)
          g_e.lastOutMs = NowMs();
          if (line.compare(0, 12, "name=\"Rapfi\"") == 0) g_e.ready = true;
          if (g_e.gen.load() == myGen) OnEngineLine(line);   // EVAL text -> number, same convention as evalNum in the web calc/worker.js
        }
        line.clear();
        p = nl + 1;
      }
      tail += chunk;
    }
    ring->tail.store(tail, std::memory_order_release);
    if (ring->done.load(std::memory_order_acquire) && ring->head.load(std::memory_order_acquire) == tail)
      break;
  }
  if (ring->ev) CloseHandle(ring->ev);
  delete[] ring->buf;
  delete ring;
}


// ("M3" = mate in 3 -> 9900+3; "-M3" negated; ordinary scores via strtod).
// Used for **sorting only**; the raw eval text in the ack is left unchanged.
// ("M3" = mate in 3 -> 9900+3; "-M3" negated; ordinary scores via strtod).
// Unfilled / coordinate-less slots stay in place (same semantics as empty pvs[i] slots in worker.js).
static bool EvalNumOf(const std::string& e, double& out) {
  if (e.empty()) return false;
  size_t i = 0;
  double sign = 1.0;
  if (e[0] == '-') { sign = -1.0; i = 1; }
  else if (e[0] == '+') { i = 1; }
  if (i >= e.size()) return false;
  if (e[i] == 'M' || e[i] == 'm') {
    std::string rest = e.substr(i + 1);
    if (rest.empty()) return false;
    int ply = atoi(rest.c_str());
    if (ply < 1) ply = 1;
    out = sign * (9900.0 + (double)ply);
    return true;
  }
  char* end = nullptr;
  double v = strtod(e.c_str() + i, &end);
  if (end == e.c_str() + i) return false;
  out = sign * v;
  return true;
}

// Values without a number always sort last
// Commit a whole 'round' of candidates as the public snapshot (see engine_host.h ParseState::pend).
static void SortSearchedPrefix(ParseState& st, int upto) {
  if (upto < 1) return;
  int lim = upto;
  if ((size_t)lim >= st.pend.size()) lim = (int)st.pend.size() - 1;
  if (lim < 1) return;
  std::vector<Candidate> list;
  list.reserve((size_t)lim + 1);
  for (int i = 0; i <= lim; ++i)
    if (st.pend[(size_t)i].x >= 0) list.push_back(st.pend[(size_t)i]);
  if (list.size() < 2) return;
  std::stable_sort(list.begin(), list.end(), [](const Candidate& a, const Candidate& b) {
    double va = 0.0, vb = 0.0;
    bool oa = EvalNumOf(a.eval, va), ob = EvalNumOf(b.eval, vb);
    if (!oa) return false;    // Only at round boundaries: (1) the next `INFO PV 0` arrives; (2) before the search ends (bare move / SWAP).
    if (!ob) return true;
    return va > vb;
  });
  size_t j = 0;
  for (int i = 0; i <= lim; ++i)
    if (st.pend[(size_t)i].x >= 0) st.pend[(size_t)i] = list[j++];
}

// An empty round is not committed, so an unfinished round cannot overwrite the previous one.
// Depth also advances only on 'committed whole rounds': the panel's depth = completed depth, same round as the candidate table.
// (The uncommitted round is still emitting ranks; its DEPTH has been reported but candidates are incomplete -
static void CommitRound(ParseState& st) {
  if (st.pend.empty()) return;
  // Hierarchical multi-PV: complete deep rounds report only the leading block and a
  // periodic wide round refreshes every point. Keep the previous snapshot's points
  // behind the fresh prefix whenever the new round is shorter (or was stopped part
  // way through a wide round), de-duplicating by coordinate. This lives in the C++
  // parser so every client (trainer, review app, batch) gets one consistent table.
  if (st.sortPv && st.numPv > 0 && (int)st.pend.size() < st.numPv && !st.cands.empty()) {
    std::vector<std::pair<int, int>> seen;
    seen.reserve(st.pend.size() + 4);
    for (const Candidate& c : st.pend)
      if (c.x >= 0) seen.emplace_back(c.x, c.y);
    for (const Candidate& old : st.cands) {
      if ((int)st.pend.size() >= st.numPv) break;
      if (old.x < 0) continue;
      bool dup = false;
      for (const auto& p : seen)
        if (p.first == old.x && p.second == old.y) { dup = true; break; }
      if (dup) continue;
      st.pend.push_back(old);
      seen.emplace_back(old.x, old.y);
    }
  }
  st.cands.swap(st.pend);
  st.pend.clear();
  st.numPv = (int)st.cands.size();
  // showing it would offset depth by one round - the 'completed' value in official `MESSAGE Depth <done>-<current>` uses this convention.)
  // The engine just re-sorted the searched prefix right after this PV (see SortSearchedPrefix).
  // Normal asks / scans follow it; balance PVs are not root candidates and are not sorted.
  for (const Candidate& c : st.cands)
    if (c.x >= 0 && c.depth > st.maxDepth) st.maxDepth = c.depth;
}

void ParseVctLine(const std::string& line, ParseState& st) {
  Candidate cand;
  st.pend.assign(1, cand);
  if (line.compare(0, 9, "YXVCTLINE") == 0) {
    // Format: `YXVCTLINE <depth> <x,y> <x,y> ...`; the coordinate list is page coordinates
    // (the engine already applied its own axis conversion).
    std::string rest = line.substr(9);
    // Skip leading blanks, read the depth token, then the coordinate list. (A plain
    // find(' ') would land on the leading blank and feed "1 10,7 ..." to the parser.)
    size_t p0 = rest.find_first_not_of(" \t");
    int    depth = p0 == std::string::npos ? 0 : atoi(rest.c_str() + p0);
    size_t p1 = p0 == std::string::npos ? std::string::npos : rest.find_first_of(" \t", p0);
    if (p1 != std::string::npos)
      st.pend[0].pv = ParseCoordList(rest.substr(p1 + 1));
    st.pend[0].depth = depth;
    st.pend[0].selDepth = depth * 2;
    if (!st.pend[0].pv.empty()) {
      st.pend[0].x = st.pend[0].pv[0].first;
      st.pend[0].y = st.pend[0].pv[0].second;
      st.pend[0].winrateBp = 10000;     // proven forced win
      st.pend[0].eval = "+M" + std::to_string(st.pend[0].pv.size());
    }
  }
  // YXVCTNONE: no forced line; leave the candidate empty (x/y = -1) and still finish the round.
  st.cands = st.pend;
  st.pend.clear();
  st.numPv = 1;
  st.pendNumPv = 1;
  if (!st.cands.empty() && st.cands[0].x >= 0) {
    st.bestX = st.cands[0].x;
    st.bestY = st.cands[0].y;
  }
  if (!st.cands.empty() && st.cands[0].depth > st.maxDepth) st.maxDepth = st.cands[0].depth;
  st.finished = true;
}

// YXBALANCE* reports progress as `MESSAGE Depth 23-37 | Eval -279 | Time 1936ms | G9 G6 ...`.
// The trailing coordinate list is the balance line: point 1 = the balancing move, point 2 = its reply - exactly the pair
// the page draws. Turning that line into a normal candidate lets the ordinary tick path deliver it while the search
// deepens. Without this the host had to wait for the bare terminal line, which the engine only prints once
// `INFO MAX_NODE` cuts the search off (that was the "balance point can never keep deepening" bug).
static void ParseBalanceMessage(const std::string& line, ParseState& st) {
  size_t pd = line.find("Depth ");
  size_t pe = line.find("Eval ");
  size_t bar = line.rfind('|');
  if (pd == std::string::npos || pe == std::string::npos || bar == std::string::npos) return;
  int depth = atoi(line.c_str() + pd + 6);
  std::string ev;
  for (size_t i = pe + 5; i < line.size(); ++i) {
    char ch = line[i];
    if (ch == ' ' || ch == '|' || ch == '\t') break;
    ev += ch;
  }
  std::string tail = line.substr(bar + 1);
  std::vector<std::pair<int, int>> pv = ParseCoordList(tail);
  if (pv.empty()) {
    // MESSAGE spells the line in board notation (`G9 J10 ...`), not `x,y`: on this build
    // point (x,y) is printed as column letter y (A..O) + row 15-x, so the inverse is
    // x = 15 - row, y = column. Verified against the terminal move: Bestline `J8` == terminal `7,9`.
    int col = -1, row = 0;
    for (size_t i = 0; i <= tail.size(); ++i) {
      char ch = i < tail.size() ? tail[i] : ' ';
      if (ch >= 'A' && ch <= 'O') { col = ch - 'A'; row = 0; }
      else if (ch >= '0' && ch <= '9') {
        if (col >= 0) row = row * 10 + (ch - '0');
      } else {
        if (col >= 0 && row >= 1 && row <= 15) pv.push_back({15 - row, col});
        col = -1; row = 0;
      }
    }
  }
  if (pv.empty()) return;
  Candidate c;
  c.pv = pv;
  c.x = pv[0].first;
  c.y = pv[0].second;
  c.depth = depth;
  c.selDepth = depth;   // MESSAGE carries the completed depth only
  c.eval = ev;          // engine value, side-to-move viewpoint (same convention as INFO EVAL)
  // Not a root multi-PV round: replace the whole snapshot, so a tick can never mix a shallower old pair with a newer one.
  st.cands.assign(1, c);
  st.pend.clear();
  st.numPv = 1;
  st.pendNumPv = 1;
  if (depth > st.maxDepth) st.maxDepth = depth;
}

void ParseLine(const std::string& line, ParseState& st) {
  if (line.empty()) return;
  if (line.compare(0, 5, "INFO ") == 0) {
    const char* p = line.c_str() + 5;
    size_t i = 0;
    while (p[i] && p[i] != ' ') i++;
    std::string tok(p, i);
    std::string val = (p[i] == ' ') ? std::string(p + i + 1) : std::string();
    if (tok == "PV") {
      if (val == "DONE") {
        if (st.inPv && st.pvIdx >= 0) {
          if (st.livePv) {
            // Yixin-Board semantics: publish this slot at once, then drop
            // entries that the round has not refreshed once the last PV of
            // the round completes (`boarddepth < curdepth` in main.c).
            size_t i = (size_t)st.pvIdx;
            if (st.cands.size() <= i) st.cands.resize(i + 1);
            st.cands[i] = st.cur;
            if (st.cur.depth > st.maxDepth) st.maxDepth = st.cur.depth;
            if (st.roundNumPv > 0 && (int)i + 1 >= st.roundNumPv) {
              std::vector<Candidate> keep;
              keep.reserve(st.cands.size());
              for (const Candidate& cd : st.cands)
                if (cd.x >= 0 && cd.depth >= st.cur.depth) keep.push_back(cd);
              st.cands.swap(keep);
              st.maxDepth = st.cur.depth;
            }
          }
          else {
            if ((size_t)st.pvIdx >= st.pend.size()) st.pend.resize((size_t)st.pvIdx + 1);
            st.pend[(size_t)st.pvIdx] = st.cur;
            // Rank back to 0 = previous round finished -> commit the whole round; fields within one rank's block arrive afterwards.
            // Defend scan: every live round re-sends full-point INFO from PV 0; if this round has fewer PVs than the last,
            if (st.sortPv) SortSearchedPrefix(st, st.pvIdx);
          }
        }
        st.inPv = false;
      } else {
        int idx = atoi(val.c_str());
        // the old tail linger as 'two candidates at the same coordinate' (the panel showing 2 j9 / 3 j9 is this). NUMPV gives
        if (idx == 0) { if (!st.livePv) CommitRound(st); st.pendNumPv = 0; }
        st.pvIdx = idx;
        st.cur = Candidate();
        st.inPv = true;
      }
      return;
    }
    if (!st.inPv) return;
    if (tok == "NUMPV") {
      // the round's total on the first PV, so trim the old tail first.
      // A candidate's coordinate = first move of BESTLINE (the engine gives no separate x/y field).
      // Measured (RapfiEngine-avx512vnni, SHOW_DETAIL 3), each round emits only
      // `INFO PV <idx>` ... `INFO BESTLINE x,y ...` ... `INFO PV DONE`;
      int n = atoi(val.c_str());
      st.pendNumPv = n;
      if (st.livePv) st.roundNumPv = n;
      if (!st.livePv && n >= 0 && (size_t)n < st.pend.size()) st.pend.resize((size_t)n);
    }
    else if (tok == "DEPTH")      st.cur.depth = atoi(val.c_str());
    else if (tok == "SELDEPTH")   { st.cur.selDepth = atoi(val.c_str()); if (st.cur.selDepth > st.selDepth) st.selDepth = st.cur.selDepth; }
    else if (tok == "NODES")      st.cur.nodes = _strtoi64(val.c_str(), nullptr, 10);
    else if (tok == "TOTALNODES") st.totalNodes = _strtoi64(val.c_str(), nullptr, 10);
    else if (tok == "TOTALTIME")  st.timeMs = atoi(val.c_str());
    else if (tok == "SPEED")      st.speed = _strtoi64(val.c_str(), nullptr, 10);
    else if (tok == "EVAL")       { st.cur.eval = val; st.lastEvalSide = st.pvIdx; }
    else if (tok == "WINRATE") {
      double d = atof(val.c_str());
      int bp = (int)(d * 10000.0 + 0.5);
      st.cur.winrateBp = bp < 0 ? 0 : (bp > 10000 ? 10000 : bp);
    } else if (tok == "BESTLINE") {
      // without taking coordinates here candidate.x/y stays -1 and the structured result is always empty.
      // Measured (RapfiEngine-avx512vnni, SHOW_DETAIL 3), each round emits only
      // BALANCE_TWO ends with two coordinates (`x1,y1 x2,y2`); BALANCE_ONE / YXNBEST end with one.
      // Collect all into movePts; bestX/bestY take the first move (a normal ask needs only that).
      st.cur.pv = ParseCoordList(val);
      if (!st.cur.pv.empty()) { st.cur.x = st.cur.pv[0].first; st.cur.y = st.cur.pv[0].second; }
    }
    return;
  }
  // Before the search ends, also commit the final (possibly half-emitted) round: cands[0] must agree with this bare move,
  if (line.compare(0, 8, "MESSAGE ") == 0) return;
  if (line.compare(0, 6, "ERROR ") == 0)   { ELOG("engine ERROR: " + line.substr(6)); return; }
  if (line.compare(0, 6, "FORBID") == 0) {
    // Engine format (gomocup.cpp showForbid): `FORBID ` + two-digit x/y pairs + `.` with no
    // separator (e.g. "FORBID 0807."). The old ParseCoordList expected "x,y" and always
    // produced an empty list. Accept both forms defensively.
    std::string body = line.substr(6);
    std::vector<std::pair<int, int>> pts = ParseCoordList(body);
    if (pts.empty()) {
      size_t i = 0;
      while (i < body.size() && body[i] == ' ') ++i;
      while (i + 4 <= body.size() && body[i] >= '0' && body[i] <= '9' &&
             body[i + 1] >= '0' && body[i + 1] <= '9' && body[i + 2] >= '0' && body[i + 2] <= '9' &&
             body[i + 3] >= '0' && body[i + 3] <= '9') {
        int x = (body[i] - '0') * 10 + (body[i + 1] - '0');
        int y = (body[i + 2] - '0') * 10 + (body[i + 3] - '0');
        pts.push_back({x, y});
        i += 4;
      }
    }
    st.forbid = pts;
    return;
  }
  if (line == "SWAP") { CommitRound(st); st.swap = true; st.finished = true; return; }
  if (IsBareMove(line)) {
    auto c = ParseCoordList(line);
    // because the page places the stone from r.best but reads the score from c0 - they cannot come from different rounds.
    // Exception for scans (livePv): the GUI keeps the last whole round plus back-filled entries at teardown (old cards not cleared),
    // so committing a whole round here would trim the panel to a sparse 'only last half round' point set.
    // ============================================================ 7) ask orchestration
    // Dedupe candidates at the engine-ack layer (user: analysis points must not repeat the same coordinate; keep the
    // higher-scoring one; the point count is a cap, not a guarantee - the engine itself does this).
    if (!c.empty()) {
      if (!st.livePv) CommitRound(st);
      st.movePts = c; st.bestX = c[0].first; st.bestY = c[0].second; st.finished = true;
    }
  }
}

// Candidate dedup lives here, not duplicated in each page (link calc.js / trainer calc.js).
static std::string ResJson(const Cur& c) {
  const ParseState& ps = c.ps;
  int bx = -1, by = -1;
  std::string be;
  if (ps.bestX >= 0) { bx = ps.bestX; by = ps.bestY; }
  else if (!ps.cands.empty() && ps.cands[0].x >= 0) { bx = ps.cands[0].x; by = ps.cands[0].y; }
  if (!ps.cands.empty()) be = ps.cands[0].eval;

  char h[64];
  std::string r = "{\"side\":" + std::to_string(c.side);
  r += ",\"key\":" + std::to_string(c.key);
  r += ",\"op\":" + JsonQuote(c.opName);
  snprintf(h, sizeof(h), ",\"bestX\":%d,\"bestY\":%d", bx, by);
  r += h;
  r += ",\"bestEval\":" + JsonQuote(be);
  snprintf(h, sizeof(h), ",\"depth\":%d,\"selDepth\":%d,\"timeMs\":%d", ps.maxDepth, ps.selDepth, ps.timeMs);
  r += h;
  r += ",\"nodes\":" + std::to_string(ps.totalNodes);
  r += ",\"speed\":" + std::to_string(ps.speed);
  r += ",\"superseded\":" + std::string(c.superseded ? "true" : "false");
  r += ",\"finished\":" + std::string(ps.finished ? "true" : "false");
  r += ",\"swap\":" + std::string(ps.swap ? "true" : "false");
  // Root cause is multithreaded Lazy SMP: several search threads each emit a round of `INFO PV <idx>` at **different depths**,
  // and PVs fill by 'rank slot' - when last round's rank 3 rises to rank 1 this round, the old slot is not cleared,
  // so one coordinate occupies two slots -> two rings on the board and two identical rows in the right-hand list.
  // Dedupe here by (x,y) preserving order: Rapfi's PV rank is descending score, so the first occurrence is the higher rank/score;
  // later duplicates (lower score) are dropped. The count after dedup is <= the page's 'analysis points' cap
  // but **not guaranteed equal** - the engine may legitimately return fewer (narrow position, small range, forced win).
  // Dedupe must be at the output layer, not the st.cands storage layer: slot index = PV number, deleting an item mid-round would
  // make later PVs overwrite the wrong slot and scramble everything across rounds.
  // Same point: keep the first occurrence (higher rank / score)
  // A defend scan returns 80+ candidates in one round: keep only the top 6 moves (the route box needs to show what follows,
  // but the tick JSON must not blow up).
  std::vector<std::pair<int, int>> seenCd;
  seenCd.reserve(16);
  r += ",\"candidates\":[";
  bool first = true;
  for (const Candidate& cd : ps.cands) {
    if (cd.x < 0) continue;
    bool dup = false;
    for (size_t si = 0; si < seenCd.size(); ++si) {
      if (seenCd[si].first == cd.x && seenCd[si].second == cd.y) { dup = true; break; }
    }
    if (dup) continue;                          // Build the position: YXBOARD expects a **move sequence** (1=first player Black, 2=second player White) and replays it.
    seenCd.push_back(std::make_pair(cd.x, cd.y));
    if (!first) r += ",";
    first = false;
    snprintf(h, sizeof(h), "{\"x\":%d,\"y\":%d,\"depth\":%d,\"selDepth\":%d,\"nodes\":%lld,",
             cd.x, cd.y, cd.depth, cd.selDepth, cd.nodes);
    r += h;
    r += "\"winrateBp\":" + std::to_string(cd.winrateBp);
    r += ",\"eval\":" + JsonQuote(cd.eval);
    r += ",\"pv\":[";
    // Interleaving B,W,B,W... automatically satisfies 'black == white (Black to move) or black == white+1 (White to move)',
    size_t pvN = c.scan ? (cd.pv.size() > 6 ? 6 : cd.pv.size()) : cd.pv.size();
    for (size_t i = 0; i < pvN; ++i) {
      if (i) r += ",";
      r += "[" + std::to_string(cd.pv[i].first) + "," + std::to_string(cd.pv[i].second) + "]";
    }
    r += "]}";
  }
  r += "],\"pts\":[";
  for (size_t i = 0; i < ps.movePts.size(); ++i) {
    if (i) r += ",";
    r += "[" + std::to_string(ps.movePts[i].first) + "," + std::to_string(ps.movePts[i].second) + "]";
  }
  r += "],\"forbid\":[";
  for (size_t i = 0; i < ps.forbid.size(); ++i) {
    if (i) r += ",";
    r += "[" + std::to_string(ps.forbid[i].first) + "," + std::to_string(ps.forbid[i].second) + "]";
  }
  r += "]}";
  return r;
}

// and at the end the engine's side to move equals the side derived from position parity.
// When the position has **exactly one more move** than last round, use Gomocup's `TURN x,y` instead of a full YXBOARD.
// Difference at source level: YXBOARD -> getPosition() -> `board->newGame()` clears board history, leaving only the TT;
// TURN -> board->move() + direct think() preserves board history / lastMove / TT. Measured at the same budget
// (14 threads / 512 MB TT / even opening): depth +1 (18->19).
// TURN fixes multiPV=1 and thinks immediately, so use it only when topN==1 and not a scan or balance;
// defend scan inserts a PASS and balance changes board state, so both set noIncr and fall back to a full replay next round.
// Side to move at the time the last round was **sent** (1 Black / 2 White)
// preserving board history / lastMove / TT. Measured at the same budget (14 threads / 512 MB TT / even opening): depth +1 (18->19).
// Last round changed board (scan PASS / balance) -> incremental TURN forbidden
// Back to the 4.46 semantics: a **new ask immediately preempts the in-flight search and clears the whole queue**.

// The page cares only about the newest position; all queued older items are invalidated
// Record the debt once (see DoAsk teardown); drainBooked prevents double counting, which would swallow the terminal moves of the next few rounds.
// assign coefficients from the previous move's eval / stability, overdraw a time pool). Official Rapfi does none of that:
// - per-move time is computed entirely inside search/timecontrol.cpp:
// maximum = min(TIMEOUT_TURN, TIMEOUT_MATCH share) - turnTimeReserved(30 ms)
// optimum = maximum * advanced_stop_ratio (official default 0.9, see searchconfig.h:81)
// - the protocol layer simply forwards the UI's per-move time **verbatim** (command/gomocup.cpp:185-196 setTimeControl),
// with no arithmetic at all - the reference bundle Rapfi-YixinBoard does the same.
// - the starting depth is decided by config.toml's startDepth (official default 2, searchcommon.h:137);
// START_DEPTH in the protocol is a Yixin extension that the official bundle / YixinBoard never send.
// So all of the above state was removed; the host is a pure protocol pass-through (time-semantics mapping is noted in BuildAskCmds).

// Whether this round used incremental TURN (the DoAsk watchdog uses this to decide whether to fall back to a full replay)
static bool g_askIncr = false;
// `INFO TIMEOUT_MATCH` sent this round (ack log only, for later verification of time semantics)
static int  g_lastMatchMs = 0;

// (2026-11-01: the custom time-coefficient / time-pool / depth-skip functions above were removed at the user's request;
// the host no longer guesses 'how many milliseconds this move deserves' - that is search/timecontrol.cpp's job.)

static std::string BuildAskCmds(const AskRequest& req, bool forceFull) {
  std::vector<std::pair<int, int>> bl, wh;
  for (size_t y = 0; y < req.board.size(); ++y)
    for (size_t x = 0; x < req.board[y].size(); ++x) {
      int v = req.board[y][x];
      if (v == 1) bl.push_back({(int)x, (int)y});
      else if (v == 2) wh.push_back({(int)x, (int)y});
    }
  std::string board = "YXBOARD";
  size_t n = std::max(bl.size(), wh.size());
  for (size_t i = 0; i < n; ++i) {
    if (i < bl.size()) board += " " + std::to_string(bl[i].first) + "," + std::to_string(bl[i].second) + ",1";
    if (i < wh.size()) board += " " + std::to_string(wh[i].first) + "," + std::to_string(wh[i].second) + ",2";
  }
  board += " DONE\n";
  // Defend scan (user: 'follow Rapfi-YixinBoard strictly'):
  // the reference searchDefend() does exactly one thing - `options.multiPV = movesLeft()` then think()
  // (rapfi/command/gomocup.cpp:692) - it does **not** insert a PASS or change the side to move.
  // So each candidate's WINRATE is the win rate after 'the side to move plays here':
  // Black's win rate when Black is to move, White's when White is to move. The host's extra PASS used to pin it
  // to 'the opponent's win rate', inconsistent with the reference bundle / Yixin UI; it has been removed.

  // Official balance search is node-bounded (rapfi/search/opening.h): BALANCE_ONE = 1M nodes,
  // BALANCE_TWO = 2.5M nodes. Never let the UI's per-move clock cut it short.
  const bool balanceMode = (req.mode == 1 || req.mode == 2);
  int budget = req.budgetMs;
  if (req.live || balanceMode) {
    // Restore the 4.46 engine logic on request: back to the 1-hour long task.
    // Give the engine a large TIMEOUT_TURN and let the page's stop / move preemption finish it (= 4.46 continuous-analysis semantics).
    budget = 3600000;
  } else {
    if (budget < 200)   budget = 200;
    /* Standalone Review and analyze: the UI allows 1-100 s per move, so the host ceiling is raised to 100 s as well. */
    if (budget > 100000) budget = 100000;
    // Also back to 4.46: the UI's N ms is forwarded **verbatim** as TIMEOUT_TURN.
    // The engine wraps up by its official formula (search/timecontrol.cpp):
    // maximum = min(TIMEOUT_TURN, share) - turnTimeReserved(30 ms)
    // optimum = maximum * advanced_stop_ratio (config.toml [search.timectl] = 0.94)
    // The host applies no multiplier at all - 4.46 forwarded it verbatim; multipliers come only from the engine's own config.
  }
  // ★ 2026-12-06 (user request to squeeze Rapfi to the limit): the old cap was hard-wired to 8 while review batches ask for 12 --
  // silently truncated to YXNBEST 8, so the played move often fell outside the candidate list and had to be inferred from the next position,
  // subtracting two different searches => jittery loss estimates and unstable grades. The cap is now 24 (Rapfi trims again by
  // rootMoves.size() internally), so the review gets the full root candidate list.
  // ★ 2026-12-19: the analysis point cap is 32 (MAX_AN_POINTS in the UI). 32 points are
  // enough to cover every plausible reply around the stones and keep the hierarchical
  // multi-PV schedule (deep top-8 + periodic wide rounds) sharp; Rapfi still trims to
  // rootMoves.size() internally, so a narrow position simply returns fewer rows.
  int topN = req.topN < 1 ? 1 : (req.topN > 32 ? 32 : req.topN);
  // Live analysis (multi-PV or the defend scan) tells the engine not to advance its board
  // when a search is stopped: the board then equals the asked position, so the next position
  // of the same analysis can be sent as YXTURN x,y <pv> (one stone forward, history + TT kept).
  const int wantAnalysis = (g_yxTurnOk && req.live && (req.mode == 0 || req.mode == 3)) ? 1 : 0;

  // ---- Incremental detection (see g_seq* comments above): new position = last position + exactly one move ----
  // Changed the test to 'set containment + exactly one extra', no longer requiring the new stone to be last in row-major order.
  // The old std::equal prefix check only held when the new stone happened to be the last of its color,
  // which in practice almost never happened => the TURN path was effectively unused (zero 'incremental TURN sent' log lines).
  // Note bl / wh are built in **row-major order** (y outer) while std::pair's default order is x-first; they disagree;
  // this uses per-element lookup for set membership, independent of ordering (n <= 225, one pass per ask, negligible).
  auto hasPt = [](const std::vector<std::pair<int, int>>& v, const std::pair<int, int>& p) {
    return std::find(v.begin(), v.end(), p) != v.end();
  };
  auto hasAll = [&](const std::vector<std::pair<int, int>>& small,
                    const std::vector<std::pair<int, int>>& big) {
    for (const auto& p : small) if (!hasPt(big, p)) return false;
    return true;
  };
  bool incr = false;
  int  ix = -1, iy = -1;
  // Rounds with clearHash always replay the full board: when clearing the TT, a STOP from evaluation / live analysis
  // may already have made the engine insert its best move into its internal board (sendActionAndUpdateBoard);
  // TURN would then stack the new stone on the wrong board.
  const bool canIncr =
      !forceFull && !req.clearHash && g_seqValid && !g_seqNoIncr && g_seqSide != 0 &&
      ((req.mode == 0 && (topN == 1 || wantAnalysis)) || (req.mode == 3 && wantAnalysis));
  if (canIncr) {
    int newColor = 0;
    if (bl.size() == g_seqBl.size() && wh.size() == g_seqWh.size() + 1 &&
        hasAll(g_seqBl, bl) && hasAll(g_seqWh, wh))
      newColor = 2;                                   // Exactly one extra white stone
    else if (wh.size() == g_seqWh.size() && bl.size() == g_seqBl.size() + 1 &&
             hasAll(g_seqWh, wh) && hasAll(g_seqBl, bl))
      newColor = 1;                                   // Exactly one extra black stone
    // The new stone must be by the opponent of the last side to move, otherwise the board was undone/overwritten -> full replay.
    if (newColor && newColor == 3 - g_seqSide) {
      const std::vector<std::pair<int, int>>& src = (newColor == 2) ? wh : bl;
      const std::vector<std::pair<int, int>>& old = (newColor == 2) ? g_seqWh : g_seqBl;
      for (const auto& p : src)
        if (!hasPt(old, p)) { ix = p.first; iy = p.second; incr = true; break; }
    }
  }

  std::string c;
  // Deliver deferred thread/hash changes (SetUserPrefs defers while a search is running).
  const int wantT = EffectiveThreads(), wantKB = EffectiveHashKB();
  if (wantT != g_appliedThreads) { g_appliedThreads = wantT; c += "INFO THREAD_NUM " + std::to_string(wantT) + "\n"; }
  if (wantKB != g_appliedHashKB) { g_appliedHashKB = wantKB; c += "INFO HASH_SIZE " + std::to_string(wantKB) + "\n"; }
  if (req.rule != g_appliedRule) { g_appliedRule = req.rule; c += "INFO RULE " + std::to_string(req.rule) + "\n"; }
  int pon = req.live ? 0 : (req.pondering ? 1 : 0);
  if (pon != g_appliedPonder) { g_appliedPonder = pon; c += "INFO PONDERING " + std::to_string(pon) + "\n"; }
  if (wantAnalysis != g_analysisMode) {
    g_analysisMode = wantAnalysis;
    c += "INFO ANALYSIS " + std::to_string(wantAnalysis) + "\n";
  }
  // Auto VCT reconnaissance for uninterrupted single-PV analysis (网络/分析计算 with one
  // analysis point): the engine proves a forced VCT/VCF line at the root and answers +M
  // immediately instead of spending its budget rediscovering it. Multi-PV/play/scan keep
  // the reference behaviour (off) so a timed search never pays the recon cost.
  // Root VCT reconnaissance stays off on the product search path. It runs before the
  // alpha-beta search starts and can spend hundreds of milliseconds on quiet positions
  // (or the whole short budget), which delays the first result and can starve the
  // search; the dedicated look-ahead commands (mode 4/5) still call it explicitly.
  // 棋风 (page `op:config` -> g_styleMode) is the user's switch for exactly this cost:
  // 0 不检查 = off (unchanged default), 2 检查VCT = on for single-PV live analysis only.
  // 1 检查VCF has no engine-side flag (SearchOptions carries the vctRecon superset only);
  // the page runs the fours-only `YXVCF` solver itself for that mode.
  const int wantVctRecon = (g_styleMode == 2 && req.live && req.mode == 0 && topN == 1) ? 1 : 0;
  if (wantVctRecon != g_appliedVctRecon) {
    g_appliedVctRecon = wantVctRecon;
    c += "INFO VCT_RECON " + std::to_string(wantVctRecon) + "\n";
    if (wantVctRecon) c += "INFO VCT_RECON_DEPTH 12\nINFO VCT_RECON_NODES 1500000\n";
  }
  // Only SWAP1/SWAP2 (mapped to rule 5) need the engine to search the swap branch; send 0 elsewhere so it does not waste search.
  int swapable = (req.rule == 5) ? 1 : 0;
  if (swapable != g_appliedSwapable) {
    g_appliedSwapable = swapable;
    c += "INFO SWAPABLE " + std::to_string(swapable) + "\n";
  }
  // Candidate range / max depth / max nodes: safe to resend each round (the engine does not rebuild the board when values are unchanged).
  // BUGFIX: MAX_DEPTH/MAX_NODE are safety nets for **timed games** (only reached if 72 ply is not found in 2 s);
  // in unlimited analysis (live) they became time bombs - the engine reached the limit after a few minutes and finished on its own,
  // the page re-sent the ask 350 ms later => it looked like 'analysis restarted from scratch'.
  // live never sends either limit (the engine config's max_search_depth=99 is the safety net, practically unreachable).
  // Scan analysis aligned with Rapfi-YixinBoard: geometry is not the full board.
  // The reference searchDefend() only sets options.multiPV = movesLeft() and **never touches CAUTION_FACTOR**;
  // root candidates always follow the user's Candidate Range setting (reference config.toml defaults to square3_line4).
  // So the scan point set is the ring-shaped area expanding around the stones, changing with the board - not fixed geometry, let alone the whole board.
  // Therefore scans, like other analyses, forward g_candRange verbatim; the old line forcing FULL_BOARD was removed.
  int candEff = (g_candRange >= 0 && g_candRange <= 5) ? g_candRange : 3;
  if (candEff >= 0) c += "INFO CAUTION_FACTOR " + std::to_string(candEff) + "\n";
  // ★ 2026-12-06: review batches pass deep=1 -- that is offline analysis and must not be cut short by the match-level
  // MAX_DEPTH / MAX_NODE caps (once the user fills those two fields in the settings,
  // the review report would suddenly be three or four plies shallower at the same budget, with no hint at all).
  if (balanceMode) {
    // Rapfi-YixinBoard / the official opening generator run the balance search under a fixed node budget
    // (ONE = 100k probe + 900k, TWO = 2.5M) and read the bare terminal pair: shallow, and it can never deepen.
    // The page's live balance (op=balance + live=1) is the opposite shape - one uninterrupted search that keeps
    // deepening while it streams pairs - so it must not be node-capped; only the one-shot fallback keeps the
    // official cap so it still terminates on its own.
    c += "INFO MAX_DEPTH 99\n";
    if (req.live) c += "INFO MAX_NODE 0\n";
    else c += "INFO MAX_NODE " + std::to_string(req.mode == 1 ? 1000000ULL : 2500000ULL) + "\n";
  } else if (!req.live && !req.deep) {
    // Always send MAX_DEPTH too: the engine's options.maxDepth persists across asks, so
    // clearing the user's depth cap (setting "none") used to leave the old cap active.
    c += "INFO MAX_DEPTH " + std::to_string(g_maxDepth >= 2 ? g_maxDepth : 99) + "\n";
    if (g_maxNodes >= 1)  c += "INFO MAX_NODE "  + std::to_string(g_maxNodes) + "\n";
    else                  c += "INFO MAX_NODE 0\n";
  } else {
    // A previous ask's depth/node cap or balance node limit must not leak into live
    // analysis / normal play (engine options persist between asks).
    c += "INFO MAX_DEPTH 99\nINFO MAX_NODE 0\n";
  }
  c += "INFO TIMEOUT_TURN " + std::to_string(budget) + "\n";
  // No priority / queueing / mutex policy: run one request at a time; an old request is simply invalidated.
  // INFO TIMEOUT_TURN = the UI's N ms per move (verbatim)
  // INFO TIMEOUT_MATCH = 6000000 (100-minute total limit, always sent)
  // INFO TIME_LEFT = 6000000 (in step with the total limit, so the engine always takes the 'ample' branch per move)
  // INFO TIME_LEFT = 6000000 (in step with the total limit, so the engine always takes the ample branch per move)
  // optimum = advanced_stop_ratio(0.94) * (min(turn, share) - turnTimeReserved(30 ms))
  // Note: too small a TIMEOUT_MATCH drops into the non-ample saving branch (measured 3 ply fewer); 4.46 never did that.
  // Iterative-deepening start ply is decided by config.toml's startDepth (official default 2);
  g_lastMatchMs = 6000000;
  c += "INFO TIMEOUT_MATCH 6000000\nINFO TIME_LEFT 6000000\n";
  // no more INFO START_DEPTH (a Yixin extension the official bundle never uses; skipping plies swallowed the first N plies of INFO output).
  // TURN calls think() itself (equivalent to YXNBEST 1) and **must not be followed by YXNBEST** (discarded while thinking).
  if (incr) {
    char tb[64];
    if (wantAnalysis) {
      // One stone forward on the kept board: pv = topN, or 0 = full-point defend scan.
      snprintf(tb, sizeof(tb), "YXTURN %d,%d %d\n", ix, iy, req.mode == 3 ? 0 : topN);
    } else {
      // Defend scan / normal play: TURN carries multiPV 1.
      snprintf(tb, sizeof(tb), "TURN %d,%d\n", ix, iy);
    }
    c += tb;
  } else {
    c += board;
    if (req.mode == 4 || req.mode == 5) {
      // VCT (4) / VCF-only (5) threat-space reconnaissance: one-shot, no search, no pondering.
      // `YXVCT`/`YXVCF <depth>` replies with `YXVCTLINE ...` or `YXVCTNONE ...`.
      c += "INFO VCT_RECON_NODES " + std::to_string(req.vctNodes ? req.vctNodes : 2000000ULL) + "\n";
      c += (req.mode == 5 ? "YXVCF " : "YXVCT ") +
           std::to_string(req.vctDepth > 0 ? req.vctDepth : 12) + "\n";
    } else if (req.mode == 3) {
      // Official balance: YXBALANCEONE / YXBALANCETWO <bias> (see rapfi command/gomocup.cpp balance()).
      c += "YXSEARCHDEFEND\n";
    } else if (req.mode == 0) {
      c += "YXNBEST " + std::to_string(topN) + "\n";
    } else {
      // The engine runs a balance search on the current YXBOARD and returns a standard INFO block + a bare move line (ONE=1 point, TWO=2 points).
      // TIMEOUT_TURN already bounds the budget => results are produced and it stops by itself (one-shot, no pondering).
      // Record 'which position the engine's board should now be' (baseline for the next incremental check)
      c += "YXBALANCE" + std::string(req.mode == 2 ? "TWO " : "ONE ") + std::to_string(req.bias) + "\n";
    }
  }
  // Defend scan changed the candidate range (the engine rebuilds the board) and balance changes the board => next round must replay fully.
  { char dbg[8]={0}; if (GetEnvironmentVariableA("GB_CMD_LOG", dbg, sizeof(dbg))>0) ELOG("[cmd]\n" + c); }
  if (incr) ELOG("增量下发 TURN " + std::to_string(ix) + "," + std::to_string(iy) +
                 "（保留 board 历史与置换表）");
  g_askIncr = incr;
  g_seqBl = bl; g_seqWh = wh;
  g_seqSide = (bl.size() > wh.size()) ? 2 : 1;
  g_seqValid = true;
  // Parser thread: parse line by line -> throttled tick pushes; **terminal acks are delivered only by the worker** (see end of DoAsk).
  g_seqNoIncr = !((req.mode == 0 && (topN == 1 || wantAnalysis)) || (req.mode == 3 && wantAnalysis));
  return c;
}

static void PostTo(bool fromLink, const std::string& json) {
  if (fromLink) host::PostLink(json);
  else          host::PostPage(json);
}

static void PostTick(bool fromLink, int id, const std::string& json) {
  PostTo(fromLink, "{\"type\":\"engineAsk\",\"id\":" + std::to_string(id) +
                   ",\"phase\":\"tick\",\"res\":" + json + "}");
}

static void TickThreadMain() {
  while (g_tickRun.load()) {
    Sleep(100);
    bool post = false, fromLink = false;
    int id = 0;
    std::string json;
    {
      std::lock_guard<std::mutex> lk(g_stMu);
      if (!g_cur.active || g_cur.done || g_cur.superseded || !g_cur.alive || g_cur.noTick) continue;
      DWORD now = NowMs();
      if (now - g_cur.lastTick < kTickMs) continue;
      g_cur.lastTick = now;
      g_cur.firstTick = true;
      post = true;
      fromLink = g_cur.fromLink;
      id = g_cur.id;
      json = ResJson(g_cur);
    }
    if (post) PostTick(fromLink, id, json);
  }
}

// The YXHASHCLEAR ack is `MESSAGE Transposition table cleared.`.
static void OnEngineLine(const std::string& line) {
  { static const bool dbg = getenv("GB_ENGINE_LINE") != nullptr; if (dbg) ELOG("<< " + line); }
  bool postTick = false, fromLink = false, justDone = false;
  int id = 0;
  DWORD tickBase = 0;
  std::string tickJson;
  // It must be intercepted before the 'discard if no in-flight ask' check below - TT clears normally happen between ask rounds.
  // No in-flight ask: stray acks (tails from last round's STOP/timeout) only settle the debt and never write into any state.
  if (line.compare(0, 8, "MESSAGE ") == 0) {
    if (line.find("Transposition table cleared") != std::string::npos) {
      std::lock_guard<std::mutex> lk(g_stMu);
      g_hashCleared = true;
      g_stCv.notify_all();
    }
    // Balance search: stream the `Depth | Eval | PV` line into the candidate slot (see ParseBalanceMessage).
    if (line.find("Depth ") != std::string::npos) {
      std::lock_guard<std::mutex> lk(g_stMu);
      if (g_cur.active && !g_cur.done && !g_cur.superseded && g_drain == 0 && g_cur.ps.balanceMode)
        ParseBalanceMessage(line, g_cur.ps);
    }
    return;
  }
  {
    std::lock_guard<std::mutex> lk(g_stMu);
    if (!g_cur.active) {
      // Debt not settled = the engine is still emitting the previous STOPped search (often hundreds of INFO PV lines).
      if (IsBareMove(line) || line == "SWAP") {
        if (g_drain > 0) { g_drain--; if (g_drain == 0) g_stCv.notify_all(); }
      }
      else if (line.compare(0, 6, "ERROR ") == 0) ELOG("engine ERROR(游离): " + line.substr(6));
      return;
    }
    // Those frames belong to the old board and must never enter the current ask (otherwise the new board starts with stale candidates
    // and defend scan would draw old points onto the new game); only consume terminal moves / incidentally record ERROR.
    // Debt cleared = the engine really stopped; wake the DoAsk waiting before the next ask and safely send the new board.
    // Instrumentation: command issued -> first INFO line latency (record only the first, to avoid being overwritten line by line).
    if (g_drain > 0) {
      if (IsBareMove(line) || line == "SWAP") {
        g_drain--;
        if (g_drain == 0) g_stCv.notify_all();
      }
      else if (line.compare(0, 6, "ERROR ") == 0) ELOG("engine ERROR(欠账): " + line.substr(6));
      return;
    }
    if (line.compare(0, 9, "YXVCTLINE") == 0 || line.compare(0, 9, "YXVCTNONE") == 0)
      ParseVctLine(line, g_cur.ps);
    else
      ParseLine(line, g_cur.ps);
    //!g_cur.done idempotence gate: the engine may emit the terminal move more than once (timeout + teardown);
    if (line.compare(0, 5, "INFO ") == 0 && g_cur.tWriteMs && !g_cur.firstInfoMs)
      g_cur.firstInfoMs = NowMs() - g_cur.tWriteMs;
    // without a one-shot check the terminal would be counted twice; the single ack delivery is at the end of DoAsk (here only set + wake).
    // The worker sends engineAck after waking
    if (g_cur.ps.finished && !g_cur.done) {
      if (g_cur.outstanding > 0) g_cur.outstanding--;
      if (g_cur.outstanding == 0) { g_cur.done = true; justDone = true; }
    }
    if (!g_cur.done && !g_cur.noTick) {
      DWORD now = NowMs();
      // First complete root round is pushed at once: waiting for the 333 ms grid was the
      // bulk of the visible delay right after a move (request -> nothing for up to a tick).
      const bool haveRound = !g_cur.ps.cands.empty();
      if (haveRound && (!g_cur.firstTick || now - g_cur.lastTick >= kTickMs)) {
        g_cur.lastTick = now;
        g_cur.firstTick = true;
        postTick = true;
        fromLink = g_cur.fromLink;
        id = g_cur.id;
        tickBase = now;
        tickJson = ResJson(g_cur);
      }
    }
  }
  if (justDone) g_stCv.notify_all();   // PV -> UI: parsed snapshot -> serialization -> PostPage return (excluding the 333 ms throttle wait)
  if (postTick) {
    PostTick(fromLink, id, tickJson);
    // PV -> UI: parsed snapshot -> serialization -> PostPage return (excluding the 333 ms throttle wait)
    DWORD dt = NowMs() - tickBase;
    std::lock_guard<std::mutex> lk(g_stMu);
    if (g_cur.active) {
      g_cur.tickCostSum += dt;
      if (dt > g_cur.tickCostMax) g_cur.tickCostMax = dt;
      g_cur.tickCostN++;
    }
  }
}

static void StartWorker() {
  if (g_workerRun) return;
  g_workerRun = true;
  g_worker = std::thread([] {
    for (;;) {
      Pending job;
      {
        std::unique_lock<std::mutex> lk(g_qMu);
        g_qCv.wait(lk, [] { return g_workerStop || !g_queue.empty(); });
        if (g_queue.empty()) break;
        job = g_queue.front();
        g_queue.pop_front();
      }
      try { DoAsk(job.req, job.id, job.fromLink); }
      catch (...) { ELOG("DoAsk 异常"); }
    }
  });
}

// otherwise the engine (which accepts only STOP while thinking) mixes the previous move into the new round's parse state.
// Hard bug fix for 'occasionally the engine does not analyze' (user report):
//
// Measured root cause was not 'slow computation' but **in-flight protocol state misalignment**, reachable by two paths:
// a) the last round's STOP terminal move arrives later than 200 ms; old code forced g_drain to zero
// a) the last round's STOP terminal move arrives later than 200 ms; old code forced g_drain to zero
// b) YXBOARD / YXNBEST received while the engine is still thinking are dropped wholesale by runProtocol
// => the new ask gets zero INFO lines, the page's button stays on 'searching', depth/nodes never move.
// The only deterministic fix: **hard restart within the process** (SpawnLocked terminates the old process + rebuilds pipes
// + waits for ABOUT). In-flight acks disappear with the old process - no misalignment and no board-history pollution.
// No INFO line for 1.5 s after an ask was sent (nodes == 0) => the command was swallowed or state is misaligned.
static bool RestartEngineClean() {
  ELOG("⇒ 硬重启引擎（自愈：在途回执随旧进程作废）");
  {
    std::lock_guard<std::mutex> lk(g_e.spawnMu);
    SpawnLocked();
  }
  {
    std::lock_guard<std::mutex> lk(g_stMu);
    bool sp = g_cur.ps.sortPv;
    bool bm = g_cur.ps.balanceMode;
    g_cur.ps = ParseState();
    g_cur.ps.sortPv = sp;
    g_cur.ps.balanceMode = bm;
    g_cur.ps.livePv = g_cur.scan;
    g_cur.done = false;
    g_cur.outstanding = 1;
    g_cur.firstInfoMs = 0;
    g_cur.tWriteMs = NowMs();
    g_cur.fail.clear();
    g_drain = 0;
  }
  g_seqValid = false;
  g_seqNoIncr = true;
  g_stCv.notify_all();
  return g_e.alive.load();
}

// false = engine completely unusable; true = recovered and full board replayed.
// STOP teardown measured 9 ms (even a 97-point defend scan); the old 2.5 s wait was pure waste.
static bool HealSilentAsk(const AskRequest& req, bool hardRestart) {
  g_yxTurnOk = false;
  WriteRaw("STOP\n");
  bool drained = false;
  {
    std::unique_lock<std::mutex> lk(g_stMu);
    drained = g_stCv.wait_for(lk, std::chrono::milliseconds(300),
                              [] { return g_drain == 0 || !g_cur.alive; });
  }
  bool ok = true;
  if (hardRestart || !drained) ok = RestartEngineClean();
  {
    std::lock_guard<std::mutex> lk(g_stMu);
    bool sp = g_cur.ps.sortPv;
    bool bm = g_cur.ps.balanceMode;
    g_cur.ps = ParseState();
    g_cur.ps.sortPv = sp;
    g_cur.ps.balanceMode = bm;
    g_cur.ps.livePv = g_cur.scan;
    g_cur.done = false;
    g_cur.outstanding = 1;
    g_cur.firstInfoMs = 0;
    g_cur.tWriteMs = NowMs();
    g_cur.fail.clear();
  }
  if (ok) {
    ELOG(std::string("⇒ 整盘重发（") + (hardRestart || !drained ? "重启后" : "STOP 收尾后") + "）");
    WriteRaw(BuildAskCmds(req, true));
  }
  return ok;
}

static void DoAsk(const AskRequest& req, int id, bool fromLink) {
  if (!EnsureAlive()) {
    std::string err = g_diag.empty() ? "engine unavailable" : g_diag;
    PostTo(fromLink, "{\"type\":\"engineAck\",\"id\":" + std::to_string(id) +
                     ",\"op\":\"ask\",\"ok\":false,\"err\":" + JsonQuote(err) + "}");
    return;
  }
  {
    std::unique_lock<std::mutex> lk(g_stMu);
    if (g_cur.active && !g_cur.done) {
      g_cur.superseded = true;
      int owe = g_cur.outstanding;
      lk.unlock();
      WriteRaw("STOP\n");
      lk.lock();
      // 18:30 (user relaying the Rapfi author: 'there is still 10% pure call-layer optimization'): all three 'wait for STOP teardown'
      // sites shortened from 500 ms to 200 ms - this is the worst path taken on every preemption (live <-> AI move);
      // under a 2 s budget 300 ms is 15% of thinking time. A 20x margin is still safe (measured 9 ms).
      // all shortened from 500 ms to 200 ms - this is the worst path taken on every preemption (live <-> AI move);
      // under a 2 s budget 300 ms is 15% of thinking time. A 20x margin is still safe (measured 9 ms).
      g_stCv.wait_for(lk, std::chrono::milliseconds(200), [] { return g_cur.done || !g_cur.alive; });
      if (!g_cur.drainBooked) { g_drain += g_cur.outstanding; g_cur.drainBooked = true; }
      (void)owe;
      g_cur.active = false;
    }
    g_cur = Cur();
    g_cur.active = true;
    g_cur.alive = true;
    g_cur.id = id;
    g_cur.key = req.key;
    g_cur.fromLink = fromLink;
    g_cur.opName = req.opName;
    g_cur.scan = (req.mode == 3);
    g_cur.noTick = req.noTick;
    g_cur.expectVct = (req.mode == 4 || req.mode == 5);
    // Fallback: reset on abnormal accumulation to avoid permanent misalignment
    // A previous STOPped search may not have really finished (terminal move not yet arrived); the engine is still thinking,
    g_cur.ps.sortPv = (req.mode == 0);
    g_cur.ps.balanceMode = (req.mode == 1 || req.mode == 2);
    g_cur.t0 = NowMs();
    g_cur.lastTick = g_cur.t0;
    int nb = 0, nw = 0;
    for (const auto& row : req.board)
      for (int v : row) { if (v == 1) nb++; else if (v == 2) nw++; }
    g_cur.side = (nb > nw) ? 2 : 1;
    if (req.side != 0 && req.side != g_cur.side)
      ELOG("盘面奇偶修正 side " + std::to_string(req.side) + " -> " + std::to_string(g_cur.side) +
           " (#B=" + std::to_string(nb) + " #W=" + std::to_string(nw) + ")");
    g_cur.outstanding = 1;
    if (g_drain > 8) g_drain = 0;   // and `runProtocol` drops all commands sent while thinking (YXBOARD / YXNBEST ...).
  }

  // On timeout do not 'invalidate first, throw one STOP and leave' - the terminal move triggered by STOP is the engine's
  // (= the STOP terminal move has arrived and the search thread has exited), then send the new board; if it never settles, clear the debt
  // and drop one tail rather than deadlock.
  // Idempotence: make sure the engine processes STOP before our board
  // No more 'forced clearing' (2026-11-06): clearing the counter does not make the engine exit thinking,
  bool drainPending = false;
  {
    std::lock_guard<std::mutex> lk(g_stMu);
    drainPending = (g_drain > 0 && g_cur.alive);
  }
  if (drainPending) {
    WriteRaw("STOP\n");   // it only misreads the late old terminal as the new ask's result => the page gets empty candidates ('clicked but no analysis').
    bool stuck = false;
    {
      std::unique_lock<std::mutex> lk(g_stMu);
      g_stCv.wait_for(lk, std::chrono::milliseconds(200), [] {
        return g_drain == 0 || !g_cur.alive;
      });
      stuck = (g_drain > 0 && g_cur.alive);
    }
    // Evaluate / live analysis and play share one engine process and one transposition table.
    // Evaluate deep-searches free-form boards, leaving TT entries for a 'setup position'; switching back to play or to another
    if (stuck) RestartEngineClean();
  }

  // evaluation position lets those priors take part in root convergence (especially with a 2 GB TT full of equal/shallow entries),
  // appearing as a drifting best move and erratic convergence. Clear once at the boundaries the page marks explicitly:
  // STOP (the protocol drops YXHASHCLEAR while thinking) -> wait for debt to clear -> YXHASHCLEAR -> wait for ack.
  // After the TT clear the engine's internal board history/sequence may have been changed by the verification search => full replay (see BuildAskCmds).
  // Teardown timeout no longer forces a counter clear (would misread a late terminal). A hard restart suffices:
  // a new process's TT is empty by definition, more thorough than YXHASHCLEAR.
  // Command-sequence evidence: one summary line per ask (set GB_CMD_LOG=1 for the full command text).
  // ★ 2026-12-06 (engine-link optimisation): clearing the table is only necessary for one thing -- the rule changed.
  // Renju / no-forbidden / overline-not-a-win define Black's legal points differently; mixing them gives root candidates priors
  // computed under another rule. So when the rule changes the host clears once here and the page need not care.
  // Conversely, when the rule is unchanged the page's request must no longer clear unconditionally: a review walks move by move,
  // so clearing 1.5 GB at the first move means cold starts for the first moves (measured: cold vs warm TT is about 2 plies),
  // while the entries already in the table are exactly this game's neighbouring positions -- the most reusable data there is.
  bool needClear = req.clearHash || (g_appliedRule >= 0 && req.rule != g_appliedRule);
  if (needClear) {
    WriteRaw("STOP\n");
    bool stuck = false;
    {
      std::unique_lock<std::mutex> lk(g_stMu);
      g_stCv.wait_for(lk, std::chrono::milliseconds(200), [] {
        return g_drain == 0 || !g_cur.alive;
      });
      stuck = (g_drain > 0 && g_cur.alive);
      g_hashCleared = false;
    }
    if (stuck) {
      // Live analysis: **no deadline**, wait until stop / a move preempts / the engine exits.
      // The engine's TIMEOUT_TURN is set to one hour so it will not finish on its own => search depth accumulates continuously,
      ELOG("hashclear 前 STOP 收尾超时 ⇒ 硬重启（新进程 TT 为空）");
      RestartEngineClean();
    } else {
      WriteRaw("YXHASHCLEAR\n");
      {
        std::unique_lock<std::mutex> lk(g_stMu);
        if (!g_stCv.wait_for(lk, std::chrono::milliseconds(400), [] {
              return g_hashCleared || !g_cur.alive;
            }))
          ELOG("YXHASHCLEAR 无回执（继续，TT 可能未清）");
      }
    }
    g_seqValid = false;
    g_seqBl.clear();
    g_seqWh.clear();
    g_seqNoIncr = true;
    ELOG(std::string("置换表已清空（") +
         (req.clearHash ? "页面请求" : "规则变化 " + std::to_string(g_appliedRule) + "→" +
                                         std::to_string(req.rule)) + "）");
  }

  {
    std::lock_guard<std::mutex> lk(g_stMu);
    g_cur.tWriteMs = NowMs();
    g_cur.firstInfoMs = 0;
    g_cur.writes0 = g_writeCalls.load(std::memory_order_relaxed);
    // Scan (mode 3) publishes PV by PV like the Yixin-Board GUI. Clear the
    // previous ask's table first, so the panel starts empty and fills in.
    g_cur.ps.livePv = g_cur.scan;
    if (g_cur.scan) {
      g_cur.ps.cands.clear();
      g_cur.ps.pend.clear();
      g_cur.ps.maxDepth = 0;
      g_cur.ps.pendNumPv = 0;
      g_cur.ps.roundNumPv = 0;
    }
  }
  WriteRaw(BuildAskCmds(req));
  // no more 'restart every round and repeatedly tear down a good candidate'.
  {
    int stones = 0;
    for (const auto& row : req.board) for (int v : row) if (v) ++stones;
    ELOG("→ ask id=" + std::to_string(id) + " stones=" + std::to_string(stones) +
         " mode=" + std::to_string(req.mode) + " topN=" + std::to_string(req.topN) +
         " live=" + std::to_string(req.live ? 1 : 0) + " incr=" + std::to_string(g_askIncr ? 1 : 0) +
         " budget=" + std::to_string(req.live ? 3600000 : req.budgetMs) +
         " clearHash=" + std::to_string(req.clearHash ? 1 : 0));
  }

  {
    std::unique_lock<std::mutex> lk(g_stMu);
    // General silence watchdog (no longer only for TURN increments): a full YXBOARD can also be swallowed wholesale by a thinking engine.
    // No INFO line for 1.5 s => replay the full board after teardown / restart.
    // no more 'restart every round, tearing down a good candidate again and again'.
    if (req.live) {
      int healed = 0;
      while (!g_cur.done && !g_cur.superseded && g_cur.alive) {
        // General silence watchdog (not just for TURN increment): a full YXBOARD can also be swallowed by a thinking engine.
        // No INFO line for 1.5 s => replay the full board after teardown / restart.
        if (g_cur.ps.cands.empty() && g_cur.ps.totalNodes == 0 && !g_cur.firstInfoMs &&
            NowMs() - g_cur.tWriteMs > 1500) {
          if (healed >= 2) { g_cur.fail = "engine silent"; break; }
          int n = ++healed;
          lk.unlock();
          ELOG("搜索静默 1.5s（live）⇒ 自愈 #" + std::to_string(n) +
               (n >= 2 ? "（硬重启）" : "（STOP 收尾后重发）"));
          bool ok = HealSilentAsk(req, n >= 2);
          lk.lock();
          if (!ok) { g_cur.fail = "engine silent"; break; }
          continue;
        }
        g_stCv.wait_for(lk, std::chrono::milliseconds(200));
      }
    } else {
      int budget = req.budgetMs < 200 ? 200 : (req.budgetMs > 100000 ? 100000 : req.budgetMs);
      auto deadline = std::chrono::steady_clock::now()
                      + std::chrono::milliseconds(budget + (g_cur.expectVct ? 12000 : 1500));
      int healed = 0;
      while (!g_cur.done && !g_cur.superseded && g_cur.alive) {
        // The same watchdog (non-live): if not a single INFO line arrives within budget, self-heal instead of waiting for timeout.
        // VCT asks are exempt: their only reply is YXVCTLINE/NONE, so silence is expected until the solve ends.
        if (!g_cur.expectVct && g_cur.ps.cands.empty() && g_cur.ps.totalNodes == 0 && !g_cur.firstInfoMs &&
            NowMs() - g_cur.tWriteMs > 1500) {
          if (healed >= 2) { g_cur.fail = "engine silent"; break; }
          int n = ++healed;
          lk.unlock();
          ELOG("搜索静默 1.5s ⇒ 自愈 #" + std::to_string(n) +
               (n >= 2 ? "（硬重启）" : "（STOP 收尾后重发）"));
          bool ok = HealSilentAsk(req, n >= 2);
          lk.lock();
          if (!ok) { g_cur.fail = "engine silent"; break; }
          deadline += std::chrono::milliseconds(3500);
          continue;
        }
        if (g_stCv.wait_for(lk, std::chrono::milliseconds(100)) == std::cv_status::timeout) {
          if (std::chrono::steady_clock::now() >= deadline) break;
        }
      }
    }
    // On timeout do not 'invalidate first, throw one STOP and leave' - the terminal move triggered by STOP is the engine's
    // **current best move**; dropping it burns the whole round's budget. Worse, the next ask sends a board while the engine is still
    // thinking and runProtocol discards it wholesale (cascading timeouts / AI frozen).
    // Send STOP first and wait for the terminal move: if it arrives, return as a normal finished result.
    // Safety valve for incremental TURN: if this round got no terminal ack normally (timeout / preemption /
    if (!g_cur.done && !g_cur.superseded && g_cur.alive) {
      lk.unlock();
      WriteRaw("STOP\n");
      lk.lock();
      g_stCv.wait_for(lk, std::chrono::milliseconds(200), [] {
        return g_cur.done || !g_cur.alive;
      });
    }
    g_cur.active = false;
    if (!g_cur.done) {
      if (!g_cur.drainBooked) { g_drain += g_cur.outstanding; g_cur.drainBooked = true; }
      std::string why = !g_cur.alive ? std::string("engine down")
                                     : (g_cur.superseded ? std::string() : std::string("search timeout"));
      if (!why.empty()) g_cur.ps.finished = false;
      if (!why.empty()) ELOG("ask 未收终局回执：" + why);
    }
  }

  // the engine was thinking and swallowed the YXBOARD), we cannot confirm its internal board matches ours
  // => always replay fully next time, so TURN cannot stack stones on the wrong board.
  // Non-play searches (live / balance / defend scan) invalidate the sequence when they finish:
  if (!g_cur.done) g_seqValid = false;

  // the engine has already dropped its current best move into **its own** internal board in sendActionAndUpdateBoard(),
  // but this round we only record g_seq* for opName=="ask". If g_seqValid is still true and the page adds one move,
  // incremental TURN stacks that stone on the wrong board ('evaluation position + engine's own move') - after evaluation
  // switches back to play, the AI is actually calculating on a phantom board with an extra stone: drifting best move, erratic convergence.
  // Invalidate the sequence as soon as a non-play search ends -> full replay next round (and clear the TT, see clearHash).
  // Fold the engine's move into g_seq*: in gomocup.cpp's sendActionAndUpdateBoard() the engine has already placed
  // Live analysis in analysis mode keeps the engine board at the asked position (the
  // terminal move is printed but not played), so the sequence stays valid and the next
  // step of the analysis can use YXTURN. Every other live / non-play ask invalidates it.
  if ((req.live && !g_analysisMode) || (req.mode != 0 && req.mode != 3)) g_seqValid = false;

  // **its chosen move** on its internal board, so after the opponent's next move that board differs from g_seq* by exactly one move
  // => the TURN path genuinely applies (preserves board history / lastMove / TT, +1 ply at the same budget; previously g_seq*
  // stopped at 'sent' time and the next round usually had two extra moves, so incremental detection never held).
  // Color mismatch (should not happen) -> full replay next time
  // Used as a set only, order irrelevant (see BuildAskCmds set membership)
  if (g_cur.done && !g_cur.superseded && g_cur.alive && g_cur.opName == "ask" && req.mode == 0 &&
      req.rule != 5 && req.rule != 6 && !g_analysisMode) {
    int bx = g_cur.ps.bestX, by = g_cur.ps.bestY;
    bool legal = bx >= 0 && by >= 0 && by < (int)req.board.size() && bx < (int)req.board[by].size() &&
                 req.board[by][bx] == 0;
    if (legal) {
      std::vector<std::pair<int, int>>& dst = (g_cur.side == 1) ? g_seqBl : g_seqWh;
      std::vector<std::pair<int, int>>& oth = (g_cur.side == 1) ? g_seqWh : g_seqBl;
      auto mv = std::make_pair(bx, by);
      if (std::find(dst.begin(), dst.end(), mv) == dst.end()) {
        if (std::find(oth.begin(), oth.end(), mv) != oth.end())
          g_seqValid = false;   // Call-layer metrics: command -> first INFO, parsed snapshot -> PostPage, WriteFile count per round, ring-full spins
        else
          dst.push_back(mv);    // ============================================================ 8) Public APIs
      }
    }
  }

  std::string res = ResJson(g_cur);
  bool ackOk = g_cur.done && g_cur.fail.empty();
  std::string ack = "{\"type\":\"engineAck\",\"id\":" + std::to_string(id) + ",\"op\":" + JsonQuote(g_cur.opName) +
                    ",\"ok\":" + std::string(ackOk ? "true" : "false");
  if (!ackOk) ack += ",\"err\":" + JsonQuote(
      !g_cur.fail.empty() ? g_cur.fail :
      (g_cur.superseded ? "superseded" : (!g_cur.alive ? "engine down" : "search timeout")));
  ack += ",\"res\":" + res + "}";
  PostTo(fromLink, ack);
  ELOG(std::string("ack id=") + std::to_string(id) + " ok=" + (ackOk ? "1" : "0") +
       " side=" + std::to_string(g_cur.side) +
       " best=" + std::to_string(g_cur.ps.bestX) + "," + std::to_string(g_cur.ps.bestY) +
       " eval=" + (g_cur.ps.cands.empty() || g_cur.ps.cands[0].eval.empty()
                     ? std::string("-") : g_cur.ps.cands[0].eval) +
       " depth=" + std::to_string(g_cur.ps.maxDepth) + "/" + std::to_string(g_cur.ps.selDepth) +
       " " + std::to_string(NowMs() - g_cur.t0) + "ms nodes=" + std::to_string(g_cur.ps.totalNodes) +
       " speed=" + std::to_string(g_cur.ps.speed) +
       " ttime=" + std::to_string(g_cur.ps.timeMs) +
       " cands=" + std::to_string(g_cur.ps.cands.size()) + " numPv=" + std::to_string(g_cur.ps.numPv) +
       " timectl=" + (req.live ? std::string("analysis")
                               : (req.dynTime ? ("match/" + std::to_string(g_lastMatchMs))
                                              : std::string("turn-only"))) +
       (g_cur.opName == "balance" ? (" pts=" + std::to_string(g_cur.ps.movePts.size())) : std::string()) +
       // Start the tick heartbeat thread (Init is idempotent; Shutdown joins it cleanly)
       " firstInfo=" + std::to_string(g_cur.firstInfoMs) + "ms" +
       " pv2ui=" + std::to_string(g_cur.tickCostN ? (g_cur.tickCostSum / g_cur.tickCostN) : 0) +
       "/" + std::to_string(g_cur.tickCostMax) + "ms(n=" + std::to_string(g_cur.tickCostN) + ")" +
       " ioWrites=" + std::to_string(g_writeCalls.load(std::memory_order_relaxed) >= g_cur.writes0
                                            ? g_writeCalls.load(std::memory_order_relaxed) - g_cur.writes0 : 0) +
       " ioLines=" + std::to_string(g_linesParsed.load(std::memory_order_relaxed)) +
       " ringFull=" + std::to_string(g_ringFullWaits.load(std::memory_order_relaxed)) +
       (g_cur.superseded ? " [superseded]" : ""));
}

// No user choice and no measured cache yet: run a short bench in the background (~10 s, does not block startup or first move);
static std::thread g_benchThread;

bool Init() {
  StartWorker();
  // the winner is written to .variant-bench and hot-swapped when idle. E2E (GB_TEST_OPEN_LINK) skips it: a bench spawns extra engine
  if (!g_tickRun.load()) {
    g_tickRun = true;
    if (g_tickThread.joinable()) g_tickThread.join();
    g_tickThread = std::thread(TickThreadMain);
  }
  LoadPrefs();
  bool ok = Probe();
  ELOG(std::string("Init: ") + (ok ? "ok" : "failed") + " variant=" +
       (g_variant.empty() ? "(none)" : g_variant));
  // processes and would trip the 'single-instance peak' assertion.
  // **Disabled by default** (incident: users reported a strength drop after a rebuild): the root cause was this bench -
  // a 1 s single-position TOTALNODES is dominated by early forced wins / differing reached depths / thermal noise; it once
  //
  // misjudged avx2 as fastest and cached it into the live path (interleaved 6-position x 3-round measurement:
  // avx512vnni 27.1 ply / 2972k nps vs avx2 25.9 ply / 2554k nps - avx2 really is slower).
  // Same-tier variants differ by only a few percent; burning 10 s of CPU at startup and risking a wrong pick for that noise
  // Interleaved measurement: avx512vnni 27.1 ply / 2972k nps, avx2 25.9 ply / 2554k nps - avx2 really is slower).
  // Cross-tier guards (VariantTier/TopTier) remain: a cached variant can never be below this machine's highest tier.
  // Stop the background variant bench (if running; its child engine is in the Job and is cleaned with the host)
  // Stop the tick heartbeat first, then tear down engine state, so the heartbeat thread cannot read g_cur after reset
  char tbEnv[8] = {0};
  bool e2eMode = GetEnvironmentVariableA("GB_TEST_OPEN_LINK", tbEnv, sizeof(tbEnv)) > 0;
  char bmEnv[8] = {0};
  bool benchOptIn = GetEnvironmentVariableA("GB_VARIANT_BENCH", bmEnv, sizeof(bmEnv)) > 0;
  if (ok && !e2eMode && benchOptIn && g_variantOverride.empty() && ReadBenchCache().empty()) {
    g_benchRun = true;
    std::thread([] { BenchThreadMain(); }).detach();
  }
  return ok;
}

bool Available() { return Probe(); }
const std::string& Diag() { return g_diag; }

void Shutdown() {
  g_benchRun = false;      // Must be set, otherwise the worker waits forever on g_qCv and join hangs
  // The worker is a global joinable std::thread: if still unjoined at static destruction it calls std::terminate() (0xC0000409).
  g_tickRun = false;
  if (g_tickThread.joinable()) g_tickThread.join();
  if (g_e.hProcess) {
    WriteRaw("STOP\nEND\n");
    if (WaitForSingleObject(g_e.hProcess, 900) != WAIT_OBJECT_0)
      TerminateProcess(g_e.hProcess, 0);
    CloseHandle(g_e.hProcess);
    g_e.hProcess = nullptr;
  }
  { std::lock_guard<std::mutex> lk(g_writeMu); if (g_e.hStdin) { CloseHandle(g_e.hStdin); g_e.hStdin = nullptr; } }
  if (g_e.alive.exchange(false)) ELOG("Shutdown: 引擎已停止");
  {
    std::lock_guard<std::mutex> lk(g_stMu);
    g_cur = Cur();
    g_drain = 0;
  }
  g_stCv.notify_all();
  {
    std::lock_guard<std::mutex> lk(g_qMu);
    g_workerStop = true;   // The exit path must join it cleanly; reset the flag after join so a later StartWorker can run again.
    g_queue.clear();
  }
  g_qCv.notify_all();
  // The worker is a global joinable std::thread: if still unjoined at static destruction it calls std::terminate() (0xC0000409).
  // Tiers: 1,2,4,8,16,32 (<= physical cores) U {floor(physical cores/2)} U {physical cores-1} U {host cap}
  if (g_worker.joinable()) g_worker.join();
  g_workerRun  = false;
  g_workerStop = false;
}

Caps GetCaps() {
  Caps c;
  Probe();
  c.available   = g_avail;
  c.variant     = g_variant;
  c.benchVariant = ReadBenchCache();     // Whole-game time limit (official INFO TIMEOUT_MATCH). The page sends 600000 (10 minutes);
  c.engineSource = g_variant.empty() ? std::string() : ReadEngineSourceTag(g_variant);
  CpuCaps k = CpuIdCaps();
  c.hasSSE = k.sse; c.hasAVX2 = k.avx2; c.hasAVX512 = k.avx512f;
  c.hasAVX512VNNI = k.avx512vnni; c.hasAVXVNNI = k.avxvnni;
  c.hasVNNI = k.avx512vnni || k.avxvnni;
  c.physCores  = host::PhysCores();
  c.logicCores = host::LogicCores();
  c.ramMB      = (int)(host::TotalPhysKB() / 1024);
  c.threads    = EffectiveThreads();
  c.hashMB     = EffectiveHashKB() / 1024;
  c.userThreads = g_usrThreads;
  c.userHashMB  = g_usrHashMB;
  c.diag        = g_diag;

  // the default is also 600000 (= use the full per-move time, see BuildAskCmds).
  std::vector<int> o;
  int phys = c.physCores > 0 ? c.physCores : 2;
  for (int v : {1, 2, 4, 8, 16, 32}) if (v <= phys) o.push_back(v);
  o.push_back(std::max(1, phys / 2));
  o.push_back(std::max(1, phys - 1));
  if (host::ThreadsMaxHost() >= 2) o.push_back(host::ThreadsMaxHost());
  std::sort(o.begin(), o.end());
  o.erase(std::unique(o.begin(), o.end()), o.end());
  c.threadOptions = o;
  return c;
}

void HandleOp(const std::string& op, int id, const std::string& q, bool fromLink) {
  if (op == "ask" || op == "balance" || op == "live") {
    AskRequest req;
    // Sanitize everything that goes onto the engine's stdin: a malformed/hostile page
    // message must never be able to wedge the engine with an out-of-range board/rule/mode.
    {
      auto raw = QInt2D(q, "board");
      req.board.assign(15, std::vector<int>(15, 0));
      for (size_t y = 0; y < raw.size() && y < 15; ++y)
        for (size_t x = 0; x < raw[y].size() && x < 15; ++x) {
          int v = raw[y][x];
          req.board[y][x] = (v == 1 || v == 2) ? v : 0;
        }
    }
    req.side      = QInt(q, "side");
    if (req.side != 1 && req.side != 2) req.side = 0;
    req.rule      = QInt(q, "rule");
    if (req.rule != 0 && req.rule != 1 && req.rule != 2 && req.rule != 5) req.rule = 0;
    req.budgetMs  = QInt(q, "budgetMs");
    if (req.budgetMs < 0) req.budgetMs = 0;
    if (req.budgetMs > 3600000) req.budgetMs = 3600000;
    if (QHas(q, "dyn")) req.dynTime = QInt(q, "dyn") != 0;
    // Whole-game time limit (official INFO TIMEOUT_MATCH). The page sends 600000 (10 minutes);
    // the default is also 600000 (= use the full per-move time, see BuildAskCmds).
    if (QHas(q, "matchMs")) req.matchMs = QI64(q, "matchMs");
    req.topN      = QInt(q, "topN");
    if (req.topN < 1) req.topN = 1;
    if (req.topN > 32) req.topN = 32;
    req.pondering = QBool(q, "pondering");
    req.live      = (op == "live") || QBool(q, "live");
    // the host then runs the engine-native YXSEARCHDEFEND (full-point multi-PV, same algorithm as the Rapfi bundle).
    req.clearHash = QBool(q, "clearHash");
    req.noTick    = QBool(q, "noTick");
    req.deep      = QBool(q, "deep");
    req.key       = (uint64_t)QI64(q, "key");
    if (QHas(q, "depth")) req.vctDepth = QInt(q, "depth");
    if (req.vctDepth < 2) req.vctDepth = 2;
    if (req.vctDepth > 32) req.vctDepth = 32;
    if (QHas(q, "nodes")) req.vctNodes = (uint64_t)QI64(q, "nodes");
    if (req.vctNodes < 10000ULL) req.vctNodes = 10000ULL;
    if (req.vctNodes > 500000000ULL) req.vctNodes = 500000000ULL;
    // Official balance (YXBALANCEONE / YXBALANCETWO): one-shot, stops when done, no pondering.
    // Restore the 4.46 engine logic: back to the original semantics - **a new ask immediately preempts the in-flight search
    if (op != "balance") { req.mode = QInt(q, "mode"); if (req.mode < 0 || req.mode > 5) req.mode = 0; }
    if (op == "live") { req.opName = "live"; req.pondering = false; }
    if (op == "balance") {
      // and clears the whole queue**.
      req.opName    = "balance";
      req.mode      = (QStr(q, "mode") == "two") ? 2 : 1;
      req.bias      = QInt(q, "bias");
      req.topN      = 1;
      req.pondering = false;
    }
    StartWorker();
    ELOG(op + " id=" + std::to_string(id) + (fromLink ? " [link]" : " [page]") +
         " side=" + std::to_string(req.side) + " rule=" + std::to_string(req.rule) +
         " budget=" + std::to_string(req.budgetMs) + "ms topN=" + std::to_string(req.topN) +
         " ponder=" + std::to_string(req.pondering ? 1 : 0) +
         (req.clearHash ? " clearHash=1" : "") +
         (req.mode ? (" balMode=" + std::to_string(req.mode) + " bias=" + std::to_string(req.bias)) : std::string()) +
         " key=" + std::to_string((long long)req.key));
    // No priority / queueing / mutex policy: run one request at a time; an old request is simply invalidated.
    // Book the debt before the terminal move of the STOP-interrupted old search arrives,
    // otherwise that tail is mistaken for the new ask's terminal ack (drainBooked records it only once).
    bool preempted = false;
    {
      std::lock_guard<std::mutex> lk(g_stMu);
      if (g_cur.active && !g_cur.done) {
        g_cur.superseded = true;
        // The page cares only about the newest position; queued older items are invalidated
        // Record the debt once (see DoAsk teardown); drainBooked prevents double counting, which would swallow
        if (!g_cur.drainBooked) { g_drain += g_cur.outstanding; g_cur.drainBooked = true; }
        preempted = true;
      }
    }
    if (preempted) { g_stCv.notify_all(); WriteRaw("STOP\n"); }
    {
      std::lock_guard<std::mutex> lk(g_qMu);
      g_queue.clear();                     // the terminal moves of the next rounds.
      Pending p;
      p.req = req; p.id = id; p.fromLink = fromLink;
      g_queue.push_back(p);
    }
    g_qCv.notify_all();
    return;
  }
  if (op == "stop") {
    std::lock_guard<std::mutex> lk(g_stMu);
    if (g_cur.active && !g_cur.done) {
      // Actually interrupt the search: the engine accepts only STOP while thinking
      // Candidate range / max depth / max nodes (0 or missing = use the engine config default)
      g_cur.superseded = true;
      if (!g_cur.drainBooked) { g_drain += g_cur.outstanding; g_cur.drainBooked = true; }
      ELOG("stop id=" + std::to_string(id) + " (当前 ask id=" + std::to_string(g_cur.id) + ")");
    }
    g_stCv.notify_all();
    // style (CAUTION_FACTOR) **does not need a process restart** - our engine source
    WriteRaw("STOP\n");
    PostTo(fromLink, "{\"type\":\"engineAck\",\"id\":" + std::to_string(id) +
                     ",\"op\":\"stop\",\"ok\":true}");
    return;
  }
  if (op == "caps") {
    Caps c = GetCaps();
    char h[128];
    std::string r = "{\"available\":" + std::string(c.available ? "true" : "false");
    r += ",\"variant\":" + JsonQuote(c.variant);
    r += ",\"engineSource\":" + JsonQuote(c.engineSource);
    snprintf(h, sizeof(h), ",\"physCores\":%d,\"logicCores\":%d,\"ramMB\":%d", c.physCores, c.logicCores, c.ramMB);
    r += h;
    snprintf(h, sizeof(h), ",\"threads\":%d,\"hashMB\":%d,\"userThreads\":%d,\"userHashMB\":%d",
             c.threads, c.hashMB, c.userThreads, c.userHashMB);
    r += h;
    r += ",\"hasSSE\":" + std::string(c.hasSSE ? "true" : "false");
    r += ",\"hasAVX2\":" + std::string(c.hasAVX2 ? "true" : "false");
    r += ",\"hasAVX512\":" + std::string(c.hasAVX512 ? "true" : "false");
    r += ",\"hasAVX512VNNI\":" + std::string(c.hasAVX512VNNI ? "true" : "false");
    r += ",\"hasAVXVNNI\":" + std::string(c.hasAVXVNNI ? "true" : "false");
    r += ",\"hasVNNI\":" + std::string(c.hasVNNI ? "true" : "false");
    r += ",\"diag\":" + JsonQuote(c.diag);
    r += ",\"threadOptions\":[";
    for (size_t i = 0; i < c.threadOptions.size(); ++i) {
      if (i) r += ",";
      r += std::to_string(c.threadOptions[i]);
    }
    r += "]}";
    PostTo(fromLink, "{\"type\":\"engineAck\",\"id\":" + std::to_string(id) +
                     ",\"op\":\"caps\",\"ok\":true,\"res\":" + r + "}");
    return;
  }
  if (op == "config") {
    int t = QInt(q, "threads");
    int h = QInt(q, "hashMB");
    std::string w = QStr(q, "weights");
    if (w != "nnue" && w != "classic") w = "nnue";
    bool wChanged = (w != g_weightsMode);
    g_weightsMode = w;
    // (desktop-connect/rapfi/command/gomocup.cpp:293) saves history, rebuilds the Board with the new range, replays and clears the TT
    int cr = QInt(q, "caution");
    int md = QInt(q, "maxDepth");
    long long mn = (long long)QI64(q, "maxNodes");
    // when CAUTION_FACTOR changes, so it takes effect immediately.
    // (desktop-connect/rapfi/command/gomocup.cpp:293) receives CAUTION_FACTOR and, when the value changes,
    // cChanged is only for logging, not part of the restart decision.
    // Engine variant ("" = auto). A change restarts the engine; the next EnsureAlive re-probes.
    // Weight tier / variant changed: stop the old process, the next ask starts it with the new config
    g_candRange = (cr >= 0 && cr <= 5) ? cr : -1;
    g_maxDepth  = (md >= 2) ? md : -1;
    g_maxNodes  = (mn >= 1) ? mn : -1;
    // 棋风 (0 不检查 / 1 检查VCF / 2 检查VCT). Only touched when the page sends the key, so the
    // other `op:config` call sites (threads/hash only) never reset it. Next ask picks it up.
    if (QHas(q, "style")) {
      int st = QInt(q, "style");
      int nv = (st == 1 || st == 2) ? st : 0;
      if (nv != g_styleMode) ELOG("棋风切换 -> " + std::to_string(nv) + "（下次 ask 生效）");
      g_styleMode = nv;
    }
    // (SpawnLocked sends RELOADCONFIG / CAUTION_FACTOR).
    std::string var = QStr(q, "variant");
    bool vChanged = (var != g_variantOverride);
    if (vChanged) {
      g_variantOverride = var;
      g_probed = false;
      g_avail  = false;
      g_variant.clear();
      DeleteFileW(Join(g_dir, L".variant-ok").c_str());
      ELOG("引擎变体切换 -> " + (var.empty() ? "自动" : var) + "（下次 ask 重新探测）");
    }
    SetUserPrefs(t, h);
    if ((wChanged || vChanged) && g_e.alive) {
      // engine_host.h - Rapfi "fast edition" engine-call layer (the single authority on the host side)
      // Design notes (see .trae/documents/rapfi-engine-call-layer-rebuild.md):
      std::lock_guard<std::mutex> lk(g_e.spawnMu);
      if (g_e.hProcess) { TerminateProcess(g_e.hProcess, 0); CloseHandle(g_e.hProcess); g_e.hProcess = nullptr; }
      { std::lock_guard<std::mutex> lw(g_writeMu); if (g_e.hStdin) { CloseHandle(g_e.hStdin); g_e.hStdin = nullptr; } }
      g_e.alive = false;
      { std::lock_guard<std::mutex> ls(g_stMu);
        g_cur.active = false; g_cur.alive = false; g_cur.done = true; g_drain = 0; }
      g_stCv.notify_all();
      ELOG("引擎权重切换 -> " + g_weightsMode + "（进程重启，下次 ask 生效）");
    }
    Caps c = GetCaps();
    PostTo(fromLink, "{\"type\":\"engineAck\",\"id\":" + std::to_string(id) +
                     ",\"op\":\"config\",\"ok\":true,\"res\":{\"threads\":" + std::to_string(c.threads) +
                     ",\"hashMB\":" + std::to_string(c.hashMB) +
                     ",\"weights\":" + JsonQuote(g_weightsMode) + "}}");
    return;
  }
  ELOG("未知 op: " + op);
}

}  // namespace eng
