// - single instance, all cores: **one** Rapfi process + one large hash, serving all requests serially with STOP preemption.
//
// - protocol parsing / orchestration 100% in this module: the page sends one `ask` and gets a structured result; the host is the only parser.
// - trust only `INFO` blocks (INFO PV <n> ... INFO PV DONE); all `MESSAGE` human text is ignored,
// - protocol parsing / orchestration 100% in this module: the page sends one `ask` and gets a structured result; the host is the only parser.
// - zero coordinate conversion: config.toml's coord_conversion_mode="X_flipY" already round-trips
// page coordinates (y down) <-> engine coordinates (y up) inside the engine; the host just passes them through.
// - a bare move (e.g. `7,7`) marks the terminal ack of that ask.
// host.cpp only needs to: (1) implement the few callbacks in namespace host{} below; (2) forward the page's four ops verbatim to
// HandleOp(). Everything else (process, parsing, resources, pushes) lives in this module.
//
// Windows handle types (avoid dragging windows.h into this header)
// ---------------------------------------------------------------- Host callback surface

#ifndef GB_ENGINE_HOST_H
#define GB_ENGINE_HOST_H

#include <string>
#include <vector>
#include <cstdint>

// Implemented by host.cpp: the **only** reverse dependency between this module and the host (kept small and auditable).
#ifndef _WINDEF_
typedef void* HANDLE;
#endif

namespace eng {

// Shared Job object (KILL_ON_JOB_CLOSE, prevents orphan processes)
// Main page outbox (PostToPageSoon)
namespace host {
HANDLE       Job();            // Link page push (PostToLinkPageSoon)
void         PostPage(const std::string& json);   // Settings page outbox (PostToSetPageSoon)
void         PostLink(const std::string& json);   // GomokuTrainer.log (LogMsg)
void         PostSet(const std::string& json);    // Register a child PID (cleaned when the host exits)
void         Log(const std::string& s);           // Engine core-set affinity (CpuSplit)
std::wstring EngineDir();                         // <ExeDir>/rapfi-native
void         ChildTracked(HANDLE hProcess);       // Host yields engine cores
bool         ApplyAffinity(HANDLE hProcess);      // Release yielded cores
void         PinHostAway();                       // Push sysInfo after a variant change (ISA card updates dynamically)
void         UnpinHost();                         // Physical core count
void         OnVariantChanged();                  // Logical processor count
int          PhysCores();                         // Host-recommended tier (auto tier: physical core count)
int          LogicCores();                        // Physical memory in KB
int          ThreadsMaxHost();                    // ---------------------------------------------------------------- Data contract
long long    TotalPhysKB();                       // Engine's raw eval (relative to side to move): "+M1" / "-M3" / "12"
}  // namespace host

// Win rate in ten-thousandths (0..10000), -1 = unknown
struct Candidate {
  int         x = -1, y = -1;
  std::string eval;            // Page coordinate
  int         winrateBp = -1;  // Win rate in ten-thousandths (0..10000), -1 = unknown
  int         depth = 0, selDepth = 0;
  long long   nodes = 0;
  std::vector<std::pair<int, int>> pv;   // Engine side to move (1=Black, 2=White) - the evaluation viewpoint anchor
};

struct AskRequest {
  std::vector<std::vector<int>> board;   // 0 freestyle / 1 standard / 2 Renju / 5 swap1
  int      side = 0;                     // Live analysis: budgetMs is ignored; an ultra-long TIMEOUT_TURN makes the engine **deepen continuously**
  int      rule = 0;                     // instead of STOP -> YXBOARD restarts each round; STOP only on user move / analysis stop / new ask preemption.
  int      budgetMs = 2000;
  int      topN = 1;
  bool     pondering = false;
  // Evaluate polluted the TT and did not clear it in time:
  // evaluate / live analysis and play share one engine process and one TT. Evaluate often produces deep-search entries
  bool     live = false;
  // on free-form boards; switching back to play lets those entries take part in convergence with wrong priors. This flag means:
  // before sending this round's board, STOP -> wait for debt to clear -> YXHASHCLEAR -> wait for ack, and force a full replay.
  // Time semantics use only the two official piskvork limits; the host **invents no coefficients**:
  // - dynTime=true -> `INFO TIMEOUT_MATCH matchMs` (game total limit, see below), leaving sharing to
  bool     clearHash = false;
  // Review batch: only the final reply is needed, no progress ticks. The host skips the 333 ms snapshot pushes,
  // avoiding serialising the whole candidate JSON and posting it across WebView on every search.
  bool     noTick = false;
  // Review / batch analysis: an offline, accuracy-first search that should skip the multi-PN
  // MAX_DEPTH / MAX_NODE match caps (see BuildAskCmds). The match path never carries this flag.
  bool     deep = false;
  // search/timecontrol.cpp's official split (ample when time is plentiful => each move uses
  // `advanced_stop_ratio * (turn - turnTimeReserved)`; when tight => non-ample branch, wrapping up by
  // moveImportance / move stability / eval drop).
  // - dynTime=false -> `INFO TIMEOUT_MATCH 0` (official 'Turn time only', no game limit).
  // Whole-game time limit (ms), official semantics = `INFO TIMEOUT_MATCH` (remaining time for the game).
  // The page sends it from settings (main window / link page both 600000 = 10 minutes total).
  // Conversion (search/timecontrol.cpp:60-70): ample <=> turnTime * min(movesLeft, moveHorizon=64) < matchTimeLeft.
  bool     dynTime = true;
  // Bare-move terminal ack / result JSON
  // The page sends it from settings (main window / link page both 600000 = 10 minutes total).
  // Structured candidate: raw eval / win rate / coordinate list
  // 2000 ms x 64 = 128000 < 600000 => ample => optimum = 0.9*(2000-30) = 1773 ms (uses the full per-move time).
  // Do not silently change this to 100000: 100000 < 128000 drops into the non-ample split and each move gets only ~1249 ms
  // (measured average depth -3.2 ply). 100000 is the reference bundle's 'whole-game time limit' in settings.txt, not a per-move limit.
  int64_t  matchMs = 600000;
  uint64_t key = 0;                      // Board fingerprint (echoed in the ack so the page can detect staleness)
  // -- Balance (official YXBALANCEONE/TWO, one-shot) --
  int      mode = 0;                     // 0 = normal ask (YXNBEST) / 1 = BALANCE_ONE / 2 = BALANCE_TWO
                                         // 3 = defend scan (YXSEARCHDEFEND, full-point multi-PV)
  int      bias = 0;                     // balanceBias passed to YXBALANCE* (in TWO mode the engine negates it internally)
  // -- VCT / VCF threat-space reconnaissance (mode 4 = VCT, mode 5 = VCF-only) --
  int      vctDepth = 12;                // `YXVCT <depth>`: attacker moves in the deepest line
  uint64_t vctNodes = 2000000;           // `INFO VCT_RECON_NODES`: attack-node cap
  std::string opName = "ask";            // Ack op name ("ask" / "balance")
};

struct AskResult {
  bool        ok = false;
  bool        superseded = false;
  bool        swap = false;
  bool        finished = false;
  std::string error;
  int         bestX = -1, bestY = -1;
  std::string bestEval;
  int         depth = 0, selDepth = 0, timeMs = 0;
  long long   nodes = 0, totalNodes = 0, speed = 0;
  uint64_t    key = 0;
  std::vector<Candidate> candidates;
  std::vector<std::pair<int, int>> pts;   // Balance: BALANCE_ONE=1 point / BALANCE_TWO=2 points
  std::vector<std::pair<int, int>> forbid;
};

struct Caps {
  bool        available = false;
  std::string variant;                  // sse / avx2 / avxvnni / avx512 / avx512vnni
  std::string benchVariant;             // Fastest variant measured on this machine (.variant-bench, empty = not measured)
  std::string engineSource;             // built | prebuilt (read from engines.json)
  bool        hasSSE = true, hasAVX2 = false, hasAVX512 = false;
  bool        hasAVX512VNNI = false, hasAVXVNNI = false;
  bool        hasVNNI = false;   // = hasAVX512VNNI || hasAVXVNNI
  int         physCores = 0, logicCores = 0;
  int         ramMB = 0;
  int         threads = 0, hashMB = 0;  // Effective value
  int         userThreads = 0, userHashMB = 0;   // 0 = auto
  std::vector<int> threadOptions;
  std::string diag;
};

// ---------------------------------------------------------------- Lifecycle
bool Init();                  // Probe the variant (including .variant-ok cache and smoke-test fallback); idempotent
void Shutdown();              // STOP -> wait -> Terminate -> Close + release the borrowed Job
bool Available();             // Whether a usable engine already exists (non-blocking, triggers one probe)
const std::string& Diag();    // Reason for the most recent unavailability (for the page hint)

// ---------------------------------------------------------------- IPC (4 ops)
// page -> host: {"engine":1,"op":"ask|stop|caps|config","id":N,"q":{...}}
// All pushes are done in this module (acks via host::PostPage/PostLink, ticks through the same channel).
void HandleOp(const std::string& op, int id, const std::string& qJson, bool fromLink);

// ---------------------------------------------------------------- YixinBoard book attach
// Mirrors Rapfi's setDatabase(): mutates DatabaseCfg.url and attaches the storage
// to the *search* engine, so database moves take part in every search. The path
// must be pure ASCII on Windows (Rapfi reads YXSETDATABASE through a narrow path).
// Empty path = INFO USEDATABASE 0 (detach). Call only when no ask owns the engine;
// Rapfi's INFO/YXSETDATABASE dispatch stops an in-flight search.
void BookAttach(const std::string& asciiPathUtf8, int rule, bool readonly);

// ---------------------------------------------------------------- Config / preferences
Caps GetCaps();
void SetUserPrefs(int threads, int hashMB);   // 0 = auto; persist immediately and apply
void LoadPrefs();                             // Read back at startup (including clamped write-back)

// ---------------------------------------------------------------- Unit-test entry (no process)
struct ParseState {
  bool        inPv = false;
  int         pvIdx = -1;
  Candidate   cur;
  std::vector<Candidate> cands;   // Stored by pvIdx; the index is the PV number
  // Candidates are double-buffered by round (user: 'still a little jitter causing eval mistakes'):
  // Rapfi emits one `INFO PV <i>` block per rank in multiPV each iteration (same DEPTH within a block), but ranks arrive
  // the panel always sees one complete candidate table at a single depth and round.
  // **one by one** - taking a snapshot before the round finishes yields a mix like 'candidate 0 is d18, candidate 1 still d17':
  // their EVALs are at different depths, hence incomparable, and the panel's scores/ranks jump back and forth (the user's 'jitter').
  // Now accumulate into pend and commit a whole round to cands only when the next `INFO PV 0` arrives (= previous round done);
  // the panel always sees one complete candidate table at a single depth and round.
  std::vector<Candidate> pend;    // Slots being filled in the current round
  // Analysis points: route list must map 1:1 to markers, ranks and scores monotonic (user request):
  // same convention as sortPvs in the web worker.js - after each PV Rapfi re-sorts
  // the searched prefix by score (search/ab/search.cpp sortRootMoves); the printed rank is the index **before** re-sorting.
  // Without re-sorting slots at PV DONE, a move promoted to rank 1 stays in its old slot and UI ranks/scores are wrong.
  // Balance (YXBALANCE*) PVs are not root candidates and must never be sorted (same as worker.js `if (!bal)`).
  bool        sortPv = false;
  int         pendNumPv = 0;
  int         numPv = 0;
  // Scan mode (YXSEARCHDEFEND) mirrors the Yixin-Board GUI instead of double
  // buffering: the GUI writes a tag as soon as each `INFO PV DONE` arrives, and
  // only drops tags older than the completed round (`boarddepth < curdepth`).
  // That is what makes the scan fill in progressively and refine while it
  // searches. livePv is set by DoAsk only for mode 3.
  bool        livePv = false;
  // YXBALANCEONE / YXBALANCETWO: the engine reports this search through compact `MESSAGE Depth .. | Eval .. | .. | PV`
  // lines instead of (before depth 25) INFO blocks, and the lines carry the *balanced pair* as the first two PV points.
  // Set by DoAsk from req.mode; while it is on, those MESSAGE lines are published as the single balance candidate so the
  // page can stream/deepen continuously instead of waiting for a node-capped final line.
  bool        balanceMode = false;
  int         roundNumPv = 0;   // NUMPV of the round currently being published
  int         maxDepth = 0, selDepth = 0, timeMs = 0;
  long long   totalNodes = 0, speed = 0;
  int         lastEvalSide = 0;   // PV to which the most recent INFO EVAL belongs
  bool        finished = false;   // Bare move / SWAP seen
  bool        swap = false;
  int         bestX = -1, bestY = -1;
  std::vector<std::pair<int, int>> movePts;   // All coordinates on the terminal bare-move line (BALANCE_TWO has two)
  std::vector<std::pair<int, int>> forbid;
};
void ParseLine(const std::string& line, ParseState& st);
/// Parse a `YXVCTLINE <depth> <x,y> ...` / `YXVCTNONE <depth> <aborted>` reconnaissance reply
/// into a single-candidate terminal state (finished = true).
void ParseVctLine(const std::string& line, ParseState& st);

}  // namespace eng

#endif  // GB_ENGINE_HOST_H
