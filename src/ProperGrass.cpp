// GTA IV Proper Grass - GPU instanced procedural vegetation.
// https://github.com/paulopatine/GTAIV.ProperGrass  (MIT License)
// Target: GTAIV.exe 1.2.0.59 (Complete Edition). Loaded as an .asi plugin (FusionFix / Ultimate ASI Loader).
// Build: i686-w64-mingw32-g++ -std=c++17 -O2 -mstackrealign -shared -static -s src/ProperGrass.cpp -o GTAIV.ProperGrass.asi (see build.sh)
#define PROPERGRASS_VERSION "1.3.0"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <vector>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <algorithm>
#include <malloc.h>
#include <new>

static constexpr int kMaxModels = 4096;      // size of the game's model table: every per-model array below is indexed by model id

// ---------------------------------------------------------------- config / log
static struct {
    int enabled = 1, triCapacity = 16384, maxInstances = 60000, debug = 0, grassTag = 0, profile = 0, toggleKey = 0, frustumCull = 1, cullKey = 0, grassMaterialFix = 1, dumpProcedural = 0, instanceProps = 1;
    float drawDistance = 0.f;      // 0 = use the game's plant radius
    float densityMul = 1.f, radiusMul = 1.5f, plantScale = 1.f, slopeAlign = 1.f;
    float normalTilt = 0.f; float edgeMargin = 0.5f, edgeSoft = 1.0f, fadeWidth = 12.f; int fadeMode = 0;
    std::string testRoute;      // route file for tests/smoke-test.ps1 (empty = off)
    int testRun = 0, testRecordKey = 0, testHour = 12, testWeather = 0; float testSettle = 10.f;
    std::string grassMaterials = "GRASS@EXT_GRASS_DRYPLANTS_SHORT,SHORT_GRASS@EXT_GRASS_DRYPLANTS_SHORT,GRASS_PATCHY@EXT_GRASS_DRYPLANTS_SHORT,GRASS_LONG@EXT_GRASS_DRYPLANTS_LONG";
} cfg;
static FILE* g_log;
static std::mutex g_logMx;
static void Log(const char* fmt, ...)
{
    if (!g_log) return;
    std::lock_guard<std::mutex> l(g_logMx);
    static DWORD t0 = GetTickCount(); DWORD ms = GetTickCount() - t0;      // seconds since the plugin started: shows how long models take to switch to instancing
    fprintf(g_log, "[%7.2f] ", ms / 1000.0);
    va_list a; va_start(a, fmt); vfprintf(g_log, fmt, a); va_end(a);
    fputc('\n', g_log); fflush(g_log);
}
#define DBG(...) do { if (cfg.debug) Log(__VA_ARGS__); } while (0)

// ---------------------------------------------------------------- runtime mode (performance comparisons) + profiler counters
// 0 = mod on; 1 = vanilla plant system (no extra grass, no instancing); 2 = extra grass generated but drawn as ordinary game entities
static volatile int g_mode = 0, g_modeReq = 0;
static const char* kModeName[3] = { "MOD", "VANILLA", "NO-INSTANCING" };
static LARGE_INTEGER g_qpf;
static inline LONGLONG Qpc() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static inline double Ms(LONGLONG t) { return g_qpf.QuadPart ? t * 1000.0 / (double)g_qpf.QuadPart : 0.0; }
static volatile LONGLONG g_tCand = 0, g_tGameList = 0, g_tPacket = 0;
static volatile LONG g_nCand = 0, g_nEnt = 0, g_nUpd = 0;
static volatile float g_aspect = 16.f / 9.f;
static LONG g_renderFrame = 0;
static LONGLONG g_tRun = 0; static LONG g_dipAll = 0, g_dipOurs = 0, g_dipProp = 0; static LONGLONG g_instDrawn = 0, g_instProp = 0;      // draws and instances: total, and the share that belongs to litter/props
static uint8_t g_isProp[kMaxModels];      // model -> 1 when it comes from a litter/prop item (not a plant)

// ---------------------------------------------------------------- game addresses (1.2.0.59)
// Game addresses per executable version. Filled by DetectVersion() once; all are virtual addresses for image base 0x400000.
struct GameAddrs {
    const char* name = "";
    bool v1080 = false;          // x87 builds (1.0.8.0, 1.0.7.0) vs the Complete Edition (SSE build)
    uintptr_t CandidateAdd, TriRelease, TriNew, TriBuild, TriCapImm, GBufferBuild, BoundGate, Reset, ResetAll, EntDraw;
    uintptr_t DcAppend, DcAlloc, DcEntityCtor, DcIdCounter;
    uintptr_t ItemTable, ItemCount, PlantMgr, ModelInfoTable, CamPos, D3DDevicePtr, DetailDist, AddRef;
    uintptr_t BoundAttach;       // 1.0.8.0: where the per-polygon plant bits are built
    uintptr_t Cave;              // 1.2.0.59: patch point in the polygon scan
    uint8_t   bgByte, tbByte, tnByte;    // first bytes of BoundGate / TriBuild / TriNew (sanity check)
    int lenCand, lenRel, lenNew, lenGate, lenBuild, lenReset, lenGBuild, lenEnt, lenAttach;
    uintptr_t CamRows() const { return CamPos - 0x30; }     // 4x4 camera matrix: right, forward, up, position
} G;
static const GameAddrs kCE = { "1.2.0.59 Complete Edition", false,
    0xC093A0, 0xC87010, 0xC86540, 0xC87F40, 0xC86C31, 0xD685F0, 0xC86C80, 0xC87450, 0xC874C0, 0x8DCBF0,
    0x5C08F0, 0x8DC3A0, 0x8DACA0, 0x10327A0,
    0x16C8FB8, 0x16C8FB4, 0x16FB6A0, 0x1295CD8, 0x128E340, 0x17ED8D8, 0x103F714, 0xB59F20,
    0, 0xC87E27,
    0x53, 0x55, 0x55,
    8, 7, 9, 8, 12, 5, 11, 6, 0 };
// Byte patterns ('?' = any byte) that find the same code and data in every build of the Complete Edition (the executable is
// rebuilt between 1.2.0.x patches, so addresses move but the code does not). kind 0: function start = match + off,
// 1: absolute address stored at match + off, 2: address of the byte at match + off. Patterns skip the first bytes of a
// function on purpose, so a plugin that already hooked a function entry (FusionFix, ...) does not break the search.
struct Sig { const char* name; uintptr_t GameAddrs::* field; int kind; const char* pat; int off; };
#define SIG(Name, kind, pat, off) { #Name, &GameAddrs::Name, kind, pat, off }      // every pattern must match exactly one place
static const Sig kCESigs[] = {
    SIG(CandidateAdd, 0, "83 EC 20 0F B7 82 28 52 00 00 3B 82 20 52 00 00 7D 7D 8B 45 08 F3 0F 10", -8),
    SIG(TriRelease, 0, "46 48 00 00 00 00 74 0B 56 B9 ? ? ? ? E8 ? ? ? ? 8A 46 55 A8 02", -8),
    SIG(TriNew, 0, "18 8B 55 10 56 8B 75 0C 57 8B 7D 08 89 4C 24 0C F3 0F 10 47 04 F3 0F 10", -8),
    SIG(TriBuild, 0, "E8 00 00 00 A1 ? ? ? ? 33 C4 89 84 24 E4 00 00 00 8B 45 08 8B 55 10", -8),
    SIG(GBufferBuild, 0, "? ? ? 83 C4 04 8D 8E B0 00 00 00 E8 ? ? ? ? 84 C0 74 05 0F 57 C0 EB 08 F3 0F 10 05 ? ? ? ? 6A 00 6A 18 F3 0F 11 44 24 0C E8 ? ? ? ? 83 C4 08 85 C0 74 1F F3 0F 10 44 24 04 6A 00 6A 01 51 8B C8 F3 0F 11 04 24 6A 01 6A 00 6A 01", -24),
    SIG(BoundGate, 0, "8B 45 00 FF 50 54 8B D8 85 DB 7F 07 5D 32 C0 5B C2 04 00 56 33 F6 57 85", -8),
    SIG(Reset, 0, "? ? A1 ? ? ? ? 85 C0 74 16 83 C0 F0 50 E8 ? ? ? ? 83 C4 04 C7", -8),
    SIG(ResetAll, 0, "85 F6 74 20 8D 64 24 00 8D 04 76 C1 E0 05 0F B7 B0 ? ? ? ? 8D 88 ?", -8),
    SIG(EntDraw, 0, "44 53 56 8B F1 57 0F B7 46 30 8B 04 85 ? ? ? ? 85 C0 0F 84 ? ? ?", -8),
    SIG(DcAppend, 0, "56 57 8B F9 8B 07 FF 50 08 25 0F 00 00 80 79 05 48 83 C8 F0", 0),
    SIG(DcAlloc, 0, "74 24 14 8B F7 F7 DE 83 E6 0F B9 ? ? ? ? 8D 04 3E 50 E8 ? ? ? ?", -8),
    SIG(DcEntityCtor, 0, "8B 4C 24 1C 8B 47 04 C7 07 ? ? ? ? 33 05 ? ? ? ? 25 FF 3F 00 00", -8),
    SIG(DcIdCounter, 1, "33 05 ? ? ? ? 57 25 FF 3F 00 00", 2),
    SIG(ItemCount, 1, "8B 1C C5 ? ? ? ? 56 8B F3 C1 E6 04 03 F3 C1 E6 02 89 4C 24 0C 89 5C 24 08 39 86 ? ? ? ? 75 60 55 8B 6C 24 18 57 3B 1D ? ? ? ?", 42),
    SIG(PlantMgr, 1, "B9 ? ? ? ? E9 ? ? ? ? CC CC CC CC CC CC CC CC 56 E8 ? ? ? ?", 1),
    SIG(ModelInfoTable, 1, "8B 34 85 ? ? ? ? 8B 46 08 85 C0", 3),
    SIG(CamPos, 1, "89 06 A0 ? ? ? ? 88 46 04 F3 0F 10 05 ? ? ? ?", 14),
    SIG(D3DDevicePtr, 1, "85 FF 75 16 A1 ? ? ? ? 57 8B 10", 5),
    SIG(DetailDist, 1, "8B 54 24 08 85 D2 74 07 F3 0F 10 62 0C EB 05 F3 0F 10 66 0C F3 0F 10 5E 10 F3 0F 10 0D ? ? ? ?", 29),
    SIG(TriCapImm, 2, "CC CC CC CC CC CC C7 41 10 00 00 A0 41 C7 41 14 00 00 34 42", 23),
    SIG(Cave, 2, "56 57 8B 7D 08 8B F1 8B 47 44 89 74 24 1C 85 C0 0F 84 ? ? ? ? 8B 40 38 85 C0 0F 84 ? ? ? ? 8B 40 04 8B 48 0C 89 4C 24 2C 85 C9 0F 84 ? ? ? ? 0F B7 47 54 89 44 24 14 D1 E8 39 81 CC 00 00 00 0F 85 ? ? ? ? 8B 4C 24 14 8B C1 99 83 E2 07 03 D0 C1 FA 03 85 D2 74 22 81 7D 10 7A 7A 7A 7A 74 19 8B C2 0F AF 45 10 83 7D 10 07 89 44 24 18 74 13 8B 4D 10 41 0F AF CA EB 06 33 C0 89 44 24 18 89 4C 24 14 3B C1 0F 8D ? ? ? ? 8B 54 24 18 8D 49 00 8B 47 50 0F B7 04 50 66 85 C0 74 47 8D 0C 40 8B 86 30 0F 00 00 C1 E1 05 83 C0 A0 03 C1 89 44 24 24 8A 48 55 F6 C1 02 74 26 F6 C1 04 75 21 50 B9 ? ? ? ? E8 ? ? ? ? 8B 54 24 18 8B 4C 24 14 85 C0 74 0E 8B 44 24 24 80 48 55 04 EB 04 8B 4C 24 14 8B 47 50 0F B7 04 50 66 85 C0 0F 84 ? ? ? ? 8D 0C 40 8B 86 30 0F 00 00 83 C0 A0 C1 E1 05 03 C8 8B 45 0C F3 0F 10 58 04 F3 0F 10 28 0F 28 E3 F3 0F 5C 61 14 0F 28 F3 F3 0F 5C 71 24 0F 28 C3 F3 0F 5C 59 34 F3 0F 5C 41 04 F3 0F 11 64 24 24 0F 28 FD F3 0F 5C 79 20 F3 0F 11 5C 24 50 F3 0F 10 5C 24 24 F3 0F 58 D8 0F 28 D5 F3 0F 5C 51 10 0F 28 CD F3 0F 5C 09 F3 0F 59 1D ? ? ? ? 0F 28 E2 F3 0F 11 54 24 30 F3 0F 11 5C 24 54 F3 0F 5C 69 30 0F 28 DF F3 0F 58 DA 0F 28 D6 F3 0F 58 54 24 24 F3 0F 11 74 24 4C F3 0F 58 F0 F3 0F 59 1D ? ? ? ? F3 0F 59 15 ? ? ? ? F3 0F 59 35 ? ? ? ? F3 0F 11 54 24 58 F3 0F 58 E1 0F 28 D7 F3 0F 58 D1 F3 0F 59 C9 F3 0F 59 25 ? ? ? ? F3 0F 59 15 ? ? ? ? F3 0F 59 C0 F3 0F 11 74 24 5C F3 0F 10 76 20 F3 0F 58 C8 0F 2F CE 0F 82 ? ? ? ? F3 0F 10 44 24 30 F3 0F 10 4C 24 24 F3 0F 59 C0 F3 0F 59 C9 F3 0F 58 C1 0F 2F C6 0F 82 ? ? ? ? F3 0F 10 44 24 4C F3 0F 59 FF F3 0F 59 C0 F3 0F 58 F8 0F 2F FE 0F 82 ? ? ? ? F3 0F 10 44 24 50 F3 0F 59 ED F3 0F 59 C0 F3 0F 58 E8 0F 2F EE 0F 82 ? ? ? ? F3 0F 10 44 24 54 F3 0F 59 E4 F3 0F 59 C0 F3 0F 58 E0 0F 2F E6 0F 82 ? ? ? ? F3 0F 10 44 24 58 F3 0F 59 DB F3 0F 59 C0 F3 0F 58 D8 0F 2F DE 0F 82 ? ? ? ? F3 0F 10 44 24 5C F3 0F 59 D2 F3 0F 59 C0 F3 0F 58 D0 0F 2F D6 0F 82 ? ? ? ? E8 ? ? ? ? 8B 47 50 8B 54 24 18 33 C9 66 89 0C 50 E9 ? ? ? ? F6 C2 01 0F 85 ? ? ? ? 0F B7 46 04 66 85 C0 0F 84 ? ? ? ? 8D 0C 40 8B 86 30 0F 00 00 C1 E1 05 66 83 7C 01 F6 00 0F 84 ? ? ? ? 8B 44 24 18 8B 7F 48 D1 F8 89 44 24 5C 8D 34 00 8B CE 83 E1 1F BA 01 00 00 00 D3 E2 8B C6 C1 F8 05 85 14 87 8D 56 01 0F 95 44 24 20 8B CA 83 E1 1F B8 01 00 00 00 D3 E0 C1 FA 05 85 04 97 0F 95 C0 80 7C 24 20 00", 798),
};
static const GameAddrs k1080 = { "1.0.8.0", true,
    0x9F91D0, 0xC16660, 0xC169F0, 0xC16CB0, 0xC17DCC, 0xCA3290, 0xC16170, 0xC173C0, 0xC16C50, 0x860170,
    0x475920, 0x85E390, 0x8600D0, 0xF35058,
    0x1420EB0, 0x1420EAC, 0x16ABCD0, 0x122C168, 0x11CAEF0, 0x1745630, 0xF42920, 0xA3C360,
    0xC16770, 0,
    0x53, 0x55, 0x55,
    6, 6, 6, 5, 6, 5, 11, 6, 7 };
// 1.0.7.0: same code as 1.0.8.0 at other addresses (found by matching the 1.0.8.0 functions byte for byte, addresses masked out).
static const GameAddrs k1070 = { "1.0.7.0", true,
    0x91DC60, 0x923460, 0x9237F0, 0x923AB0, 0x924BCC, 0xC2BF00, 0x922F40, 0x9241C0, 0x923A50, 0x7BFB40,
    0x404E90, 0x7BDD80, 0x7BFAA0, 0xF1023C,
    0x13D3638, 0x13D3634, 0x153FA80, 0x15F73B0, 0x11DC4E0, 0x188AB48, 0xF12F28, 0x98E460,
    0x923570, 0,
    0x53, 0x55, 0x55,
    6, 6, 6, 5, 6, 5, 11, 6, 7 };
static uintptr_t g_base;
static inline uintptr_t A(uintptr_t va) { return va - 0x400000 + g_base; }


// ---------------------------------------------------------------- pattern scanner (Complete Edition builds)
static bool ParsePattern(const char* s, std::vector<uint8_t>& b, std::vector<uint8_t>& m)
{
    b.clear(); m.clear();
    while (*s) {
        while (*s == ' ') s++;
        if (!*s) break;
        if (*s == '?') { b.push_back(0); m.push_back(0); s++; continue; }
        unsigned v; if (sscanf(s, "%2x", &v) != 1) return false;
        b.push_back((uint8_t)v); m.push_back(1); s += 2;
    }
    return !b.empty();
}
// all matches of `pat` in the executable sections of the main module
static std::vector<uintptr_t> ScanModule(const char* pat, size_t maxHits = 4)
{
    std::vector<uint8_t> b, m; std::vector<uintptr_t> hits;
    if (!ParsePattern(pat, b, m)) return hits;
    size_t f0 = 0; while (f0 < b.size() && !m[f0]) f0++;       // first byte that is not a wildcard (the search key)
    if (f0 == b.size()) return hits;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)g_base;
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(g_base + dos->e_lfanew);
    const IMAGE_SECTION_HEADER* sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) {
        if (!(sec[i].Characteristics & (IMAGE_SCN_CNT_CODE | IMAGE_SCN_MEM_EXECUTE))) continue;
        const uint8_t* lo = (const uint8_t*)(g_base + sec[i].VirtualAddress); size_t len = sec[i].Misc.VirtualSize;
        if (len < b.size() || IsBadReadPtr(lo, len)) continue;
        for (size_t p = 0; p + b.size() <= len; p++) {
            const uint8_t* q = (const uint8_t*)memchr(lo + p + f0, b[f0], len - p - f0);
            if (!q) break;
            p = (size_t)(q - lo) - f0;
            bool ok = true; for (size_t k = 0; k < b.size(); k++) if (m[k] && lo[p + k] != b[k]) { ok = false; break; }
            if (ok) { hits.push_back((uintptr_t)(lo + p)); if (hits.size() >= maxHits) return hits; }
        }
    }
    return hits;
}
// Resolve every address of the Complete Edition from the patterns. Fills `g` (addresses as virtual addresses for base 0x400000).
static bool ResolveCEPatterns(GameAddrs& g)
{
    g = kCE;                      // hook lengths and prologue bytes: same build, same compiler
    int fails = 0;
    for (const Sig& sg : kCESigs) {
        std::vector<uintptr_t> h = ScanModule(sg.pat);
        if (h.empty()) { Log("pattern %-14s NOT FOUND", sg.name); fails++; continue; }
        if (h.size() != 1) { Log("pattern %-14s ambiguous (%zu matches)", sg.name, h.size()); fails++; continue; }
        uintptr_t val = sg.kind == 1 ? *(uintptr_t*)(h[0] + sg.off) : h[0] + sg.off;
        g.*sg.field = val - g_base + 0x400000;
    }
    g.ItemTable = g.ItemCount + 4;      // the table starts right after its element count
    return fails == 0;
}
// Sanity check for a build found by patterns. The patterns already identify the code (they are long and must match exactly one place),
// so what is left to verify is that the first bytes of every function we detour are the ones we copy into the trampoline.
// A function that another plugin already detoured (starts with E9) is fine: MakeHook chains through it.
static bool PatternBuildOk(const GameAddrs& g)
{
    struct P { const char* n; uintptr_t va; int len; const char* bytes; };
    const P ps[] = {
        { "CandidateAdd", g.CandidateAdd, g.lenCand,  "55 8B EC 83 E4 F0 8B D1" },
        { "TriRelease",   g.TriRelease,   g.lenRel,   "56 8B F1 F6 46 55 04" },
        { "TriNew",       g.TriNew,       g.lenNew,   "55 8B EC 83 E4 F0 83 EC 18" },
        { "TriBuild",     g.TriBuild,     g.lenBuild, "55 8B EC 83 E4 F0 81 EC E8 00 00 00" },
        { "BoundGate",    g.BoundGate,    g.lenGate,  "53 55 8B 6C 24 0C 8B CD" },
        { "GBufferBuild", g.GBufferBuild, g.lenGBuild,"51 56 8B F1 83 BE 38 09 00 00 FF" },
        { "EntDraw",      g.EntDraw,      g.lenEnt,   "55 8B EC 83 E4 F0" },
    };
    bool ok = true;
    for (const P& p : ps) {
        const BYTE* t = (const BYTE*)A(p.va);
        if (IsBadReadPtr(t, 16)) { Log("  %-12s not readable", p.n); ok = false; continue; }
        if (t[0] == 0xE9) continue;                       // already detoured by another plugin
        std::vector<uint8_t> b, m; ParsePattern(p.bytes, b, m);
        if ((int)b.size() != p.len || memcmp(t, b.data(), b.size()) != 0) { Log("  %-12s starts with different bytes than the supported builds (%02x %02x %02x %02x)", p.n, t[0], t[1], t[2], t[3]); ok = false; }
    }
    const BYTE* r = (const BYTE*)A(g.Reset);
    if (IsBadReadPtr(r, 8)) { Log("  Reset not readable"); ok = false; }
    else if (r[0] != 0xE9 && !(r[0] == 0xB9 && *(const uint32_t*)(r + 1) == A(g.PlantMgr))) { Log("  Reset starts with different bytes than the supported builds (%02x %02x %02x %02x %02x)", r[0], r[1], r[2], r[3], r[4]); ok = false; }
    if (IsBadReadPtr((void*)A(g.TriCapImm), 4) || *(const uint32_t*)A(g.TriCapImm) != 0x200) { Log("  triangle capacity immediate is not 0x200"); ok = false; }
    return ok;
}
// fields that must agree between the pattern result and the known 1.2.0.59 table
static int CompareToTable(const GameAddrs& a, const GameAddrs& t)
{
    int bad = 0;
#define CMP(f) if (a.f != t.f) { Log("  pattern result differs from the table: %-14s %08x (table %08x)", #f, (unsigned)a.f, (unsigned)t.f); bad++; }
    CMP(CandidateAdd) CMP(TriRelease) CMP(TriNew) CMP(TriBuild) CMP(TriCapImm) CMP(GBufferBuild) CMP(BoundGate) CMP(Reset) CMP(ResetAll) CMP(EntDraw)
    CMP(DcAlloc) CMP(DcEntityCtor) CMP(DcIdCounter) CMP(ItemTable) CMP(ItemCount) CMP(PlantMgr) CMP(ModelInfoTable) CMP(CamPos) CMP(D3DDevicePtr) CMP(DetailDist) CMP(Cave)
#undef CMP
    return bad;
}

// ---------------------------------------------------------------- tiny inline hook
static void* MakeHook(uintptr_t target, size_t len, void* detour)
{
    BYTE* t = (BYTE*)target;
    if (t[0] == 0xE9) {      // already hooked by another plugin (e.g. FusionFix): chain through it
        uintptr_t dest = target + 5 + *(int32_t*)(t + 1);
        BYTE* tr = (BYTE*)VirtualAlloc(NULL, 16, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        tr[0] = 0xE9; *(int32_t*)(tr + 1) = (int32_t)(dest - ((uintptr_t)tr + 5));
        DWORD old2; VirtualProtect(t, 5, PAGE_EXECUTE_READWRITE, &old2);
        *(int32_t*)(t + 1) = (int32_t)((uintptr_t)detour - (target + 5));
        VirtualProtect(t, 5, old2, &old2); FlushInstructionCache(GetCurrentProcess(), t, 5);
        Log("  chained existing jmp at %p -> %p", t, (void*)dest);
        return tr;
    }
    BYTE* tramp = (BYTE*)VirtualAlloc(NULL, 32, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!tramp) return nullptr;
    memcpy(tramp, t, len);
    tramp[len] = 0xE9; *(int32_t*)(tramp + len + 1) = (int32_t)((uintptr_t)t + len - ((uintptr_t)tramp + len + 5));
    DWORD old; VirtualProtect(t, len, PAGE_EXECUTE_READWRITE, &old);
    t[0] = 0xE9; *(int32_t*)(t + 1) = (int32_t)((uintptr_t)detour - (target + 5));
    for (size_t i = 5; i < len; i++) t[i] = 0x90;
    VirtualProtect(t, len, old, &old);
    FlushInstructionCache(GetCurrentProcess(), t, len);
    return tramp;
}

// ---------------------------------------------------------------- vegetation item classification
static char g_mname[kMaxModels][48];
struct ItemInfo { bool veg = false; bool inst = false; char name[48] = {}; char tag[48] = {}; };
static std::vector<ItemInfo> g_items;       // by table index
static bool g_itemsValid = false;

static bool IsVegetationModel(const char* n)
{
    return !_strnicmp(n, "CJ_PROC_PLANT", 13) || !_strnicmp(n, "SM_WEED", 7) || !_strnicmp(n, "SM_BUSH", 7) ||
           !_strnicmp(n, "SM_PLANT", 8) || !_strnicmp(n, "CJ_DAISY", 8) ||
           !_strnicmp(n, "PROC_GRASS", 10) || !_strnicmp(n, "CJ_PROC_WEED", 12);      // ground grass and weeds of sand/dirt areas
}

static void ParseProcedural(const char* path)
{
    FILE* f = fopen(path, "r");
    if (!f) { Log("procedural.dat not found at %s", path); return; }
    char line[512]; bool in = false; std::vector<std::string> tagOrder; std::unordered_map<std::string, std::vector<ItemInfo>> byTag;
    while (fgets(line, sizeof line, f)) {
        char* p = line; while (*p == ' ' || *p == '\t') p++;
        if (!strncmp(p, "PROCOBJ_DATA_START", 18)) { in = true; continue; }
        if (!strncmp(p, "PROCOBJ_DATA_END", 16)) break;
        if (!in || *p == '#' || *p == '\r' || *p == '\n' || !*p) continue;
        char tag[96], model[96];
        if (sscanf(p, "%95s %95s", tag, model) != 2) continue;
        if (!byTag.count(tag)) tagOrder.push_back(tag);
        ItemInfo it; strncpy(it.name, model, 47); strncpy(it.tag, tag, 47); it.veg = IsVegetationModel(model); it.inst = it.veg;
        byTag[tag].push_back(it);
    }
    fclose(f);
    g_items.clear();
    for (auto& t : tagOrder) for (auto& it : byTag[t]) g_items.push_back(it);
    uint32_t cnt = *(uint32_t*)A(G.ItemCount);
    int veg = 0; for (auto& i : g_items) veg += i.veg;
    Log("procedural.dat: %zu items parsed (table has %u), %d vegetation items", g_items.size(), cnt, veg);
    g_itemsValid = true;
}

static constexpr intptr_t kItemStride = 0x44;      // bytes per procedural.dat row in the game's item table
static inline uint8_t* ItemRow(size_t i) { return (uint8_t*)A(G.ItemTable) + i * kItemStride; }
static inline int ItemIndex(const void* item)
{
    intptr_t d = (intptr_t)item - (intptr_t)A(G.ItemTable);
    if (d < 0 || d % kItemStride) return -1;
    return (int)(d / kItemStride);
}

// ---------------------------------------------------------------- instance store
struct Inst {                 // compact; world matrix is built at frame time
    float pos[3];
    float cs, sn;             // cos/sin of rotation
    float sxy, sz, zoff;
    float nrm[3];
    uint16_t model; uint8_t align; uint8_t cov;      // cov: the spot lies under another surface (see TriCover)
    float base[9];            // X, Y, Z rows of the world matrix at full size (scaled per frame by fade * edge factor)
    float t0z;                // pos.z + zoff
    float es;                 // cached edge factor (<0: removed by the edge margin)
};
// rows of the instance matrix at scale 1 (they are linear in the per-frame scale factor)
static void ComputeBase(Inst& in)
{
    const float sxy = in.sxy, szz = in.sz;
    float X[3] = { in.cs * sxy, in.sn * sxy, 0 };
    float Y[3] = { -in.sn * sxy, in.cs * sxy, 0 };
    float Z[3] = { 0, 0, szz };
    // up-axis: straight up (vanilla game), the surface normal, or a blend of both (SlopeAlign; items with ALIGN=1 always follow the normal)
    const float a = in.align ? 1.f : cfg.slopeAlign;
    if (a > 0.001f && in.nrm[2] > 0.05f) {
        float n[3] = { in.nrm[0] * a, in.nrm[1] * a, in.nrm[2] * a + (1.f - a) };
        { float l = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]); n[0] /= l; n[1] /= l; n[2] /= l; }
        float yd[3] = { Y[0], Y[1], 0 };
        float cx = yd[1] * n[2] - yd[2] * n[1], cy = yd[2] * n[0] - yd[0] * n[2], cz = yd[0] * n[1] - yd[1] * n[0];
        float l = sqrtf(cx * cx + cy * cy + cz * cz); if (l > 1e-5f) { float s = sxy / l; X[0] = cx * s; X[1] = cy * s; X[2] = cz * s; }
        float yx = n[1] * X[2] - n[2] * X[1], yy = n[2] * X[0] - n[0] * X[2], yz = n[0] * X[1] - n[1] * X[0];
        l = sqrtf(yx * yx + yy * yy + yz * yz); if (l > 1e-5f) { float s = sxy / l; Y[0] = yx * s; Y[1] = yy * s; Y[2] = yz * s; }
        Z[0] = n[0] * szz; Z[1] = n[1] * szz; Z[2] = n[2] * szz;
    }
    memcpy(in.base, X, 12); memcpy(in.base + 3, Y, 12); memcpy(in.base + 6, Z, 12);
    in.t0z = in.pos[2] + in.zoff; in.es = 1.f;
}
struct TriData { std::vector<Inst> v; int sig = -1; bool covDirty = true; float bmin[3] = { 1e30f, 1e30f, 1e30f }, bmax[3] = { -1e30f, -1e30f, -1e30f }; };      // sig: which edges were boundary edges when es was cached
static std::mutex g_instMx;
static std::unordered_map<uintptr_t, TriData> g_byTri;     // tri ptr -> instances
static std::unordered_set<int> g_badModels;                          // models we could not instance (fall back to game entities)
static std::unordered_set<int> g_seenModels;
static volatile LONG g_candCount = 0, g_candSuppressed = 0;
static std::mutex g_badMx;
static bool g_vegSeen[kMaxModels];
static bool Rd(uintptr_t p, uintptr_t* o) { if (!p || IsBadReadPtr((void*)p, 4)) return false; *o = *(uintptr_t*)p; return true; }
static bool ModelResident(int m) {
    uintptr_t mi, a, p;
    if (!Rd(A(G.ModelInfoTable) + m * 4, &mi) || !mi) return false;
    if (!Rd(mi + 8, &a)) return false;
    if (a == 0) { uintptr_t q; if (!Rd(mi + 0xC, &q) || !q) return false; return Rd(q, &p) && p != 0; }
    return Rd(a + 0xB4, &p) && p != 0;
}
static int GrassTagFor(int mat);
static std::unordered_map<std::string, int> g_tagNum;
static LONG g_failFrame[kMaxModels];
static uint8_t g_mstate[kMaxModels];   // 0 unknown (game entities + probing), 1 instancing OK (candidates suppressed), 2 gave up
static int g_mtries[kMaxModels];
static uint8_t g_failCount[kMaxModels];      // failed probe rounds with the model loaded
static int g_tableChecked = 0;   // 0 unknown, 1 ok, -1 mismatch
static volatile LONG g_itemSeen[256], g_itemSupp[256];   // per procedural.dat item: candidates seen / suppressed (DumpProcedural)
static void MaybeDumpProcedural();

static inline uint32_t Hash32(uint32_t x) { x ^= x >> 16; x *= 0x7feb352d; x ^= x >> 15; x *= 0x846ca68b; x ^= x >> 16; return x; }
static inline float Rnd(uint32_t& s) { s = Hash32(s + 0x9e3779b9u); return (s & 0xFFFFFF) / 16777216.f; }

typedef void(__fastcall* CandAddFn)(void* mgr, void*, const float* pos, const float* nrm, const void* item, const void* tri);
static CandAddFn oCandAdd;

static void hCandAddImpl(void* mgr, void* edx, const float* pos, const float* nrm, const void* item, const void* tri);
static bool SpotCovered(uintptr_t tri, const float* p);
static void MarkTriEntity(uintptr_t tri, const float* p);
static void __fastcall hCandAdd(void* mgr, void* edx, const float* pos, const float* nrm, const void* item, const void* tri)
{
    if (!cfg.profile) { hCandAddImpl(mgr, edx, pos, nrm, item, tri); return; }
    LONGLONG t0 = Qpc();
    hCandAddImpl(mgr, edx, pos, nrm, item, tri);
    InterlockedExchangeAdd64(&g_tCand, Qpc() - t0); InterlockedIncrement(&g_nCand);
}
static inline void Bump(volatile LONG (&counters)[256], int idx) { if (idx >= 0 && idx < 256) InterlockedIncrement(&counters[idx]); }
template <class Fn> static int ForEachVegetationItem(Fn apply)
{
    int cnt = 0;
    for (size_t i = 0; i < g_items.size(); i++) if (g_items[i].veg) { apply(ItemRow(i)); cnt++; }
    return cnt;
}
// First candidate of the session: the game has loaded procedural.dat by now. Compare its table with the file we parsed (instancing
// only works when they agree) and apply the options that change the table itself.
static void CheckItemTable()
{
    const uint32_t n = *(uint32_t*)A(G.ItemCount);
    if (!n) return;      // not loaded yet: check again on the next candidate
    g_tableChecked = (n == g_items.size()) ? 1 : -1;
    if (g_tableChecked == 1) {
        std::string lst;
        for (size_t i = 0; i < g_items.size(); i++) {
            int tn = (int)*(uint32_t*)ItemRow(i);
            if (!g_tagNum.count(g_items[i].tag)) { g_tagNum[g_items[i].tag] = tn; lst += " " + std::to_string(tn) + "=" + g_items[i].tag; }
        }
        Log("tag numbers:%s", lst.c_str());
    }
    Log("item table check: game=%u file=%zu -> %s", n, g_items.size(), g_tableChecked == 1 ? "OK" : "MISMATCH, instancing disabled");
    if (g_tableChecked != 1) return;
    if (cfg.instanceProps) {      // litter, rocks and other props use the same path; items that float on water stay game entities
        int cnt = 0;
        for (size_t i = 0; i < g_items.size(); i++) if (!g_items[i].veg && ItemRow(i)[0x37] == 0) { g_items[i].inst = true; cnt++; }
        Log("InstanceProps=1: %d litter/prop items will be instanced too", cnt);
    }
    if (cfg.densityMul != 1.f) {
        int cnt = ForEachVegetationItem([](uint8_t* row) { *(float*)(row + 0xC) *= cfg.densityMul; });
        Log("density x%.2f applied to %d vegetation items", cfg.densityMul, cnt);
    }
    // plant size: scale the item table itself (min/max of width and height), so instanced plants and the few plants
    // that stay ordinary game objects grow or shrink together
    if (cfg.plantScale != 1.f) {
        int cnt = ForEachVegetationItem([](uint8_t* row) { float* f = (float*)(row + 0x1C); for (int k = 0; k < 4; k++) f[k] *= cfg.plantScale; });
        Log("plant scale x%.2f applied to %d vegetation items", cfg.plantScale, cnt);
    }
}
// The game ignores the item's scale for models flagged "dynamic" (bit 4 of modelinfo+0x40; see the header of procedural.dat), so they grow at full size.
static bool ModelIsDynamic(int model)
{
    uintptr_t mi, flags;
    return Rd(A(G.ModelInfoTable) + model * 4, &mi) && mi && Rd(mi + 0x40, &flags) && (flags & 4);
}
// One instance from the item's size/rotation/offset ranges. The random numbers come from the spot itself, so the same spot always
// grows the same plant (no flicker when the game regenerates a triangle).
static Inst MakeInstance(const uint8_t* it, int idx, int model, const float* pos, const float* nrm)
{
    const float rotMin = *(const float*)(it + 0x14), rotMax = *(const float*)(it + 0x18);
    const float sclMin = *(const float*)(it + 0x1C), sclMax = *(const float*)(it + 0x20);
    const float szMin  = *(const float*)(it + 0x24), szMax  = *(const float*)(it + 0x28);
    const float zoMin  = *(const float*)(it + 0x2C), zoMax  = *(const float*)(it + 0x30);
    uint32_t s = Hash32(*(const uint32_t*)&pos[0]) ^ Hash32(*(const uint32_t*)&pos[1] + 17u) ^ Hash32(*(const uint32_t*)&pos[2] + 91u) ^ (uint32_t)idx * 2654435761u;
    Inst in;
    float rot = rotMin + Rnd(s) * (rotMax - rotMin);
    in.cs = cosf(rot); in.sn = sinf(rot);
    in.sxy = sclMin + Rnd(s) * (sclMax - sclMin);
    in.sz  = szMin + Rnd(s) * (szMax - szMin);
    in.zoff = zoMin + Rnd(s) * (zoMax - zoMin);
    if (ModelIsDynamic(model)) in.sxy = in.sz = g_isProp[model] ? 1.f : cfg.plantScale;
    memcpy(in.pos, pos, 12); memcpy(in.nrm, nrm, 12);
    in.model = (uint16_t)model; in.align = it[0x34]; in.cov = 0;
    ComputeBase(in);
    return in;
}
static void StoreInstance(const void* tri, const Inst& in)
{
    std::lock_guard<std::mutex> l(g_instMx);
    TriData& td = g_byTri[(uintptr_t)tri]; td.v.push_back(in); td.sig = -1; td.covDirty = true;
    for (int k = 0; k < 3; k++) { if (in.pos[k] < td.bmin[k]) td.bmin[k] = in.pos[k]; if (in.pos[k] > td.bmax[k]) td.bmax[k] = in.pos[k]; }
    g_seenModels.insert(in.model);
}
// Nothing near the camera asks the game to load this plant's model, so the plant would stay invisible: it has to be a game object.
static const float kAskRange = 30.f;
static uint8_t g_askWait[kMaxModels];      // seconds a model with a plant near the camera has not been loaded; at kAskWait its plants near the camera become game objects
static const uint8_t kAskWait = 3;
static bool NearCamera(const float* p) { const float* c = (const float*)A(G.CamPos); const float x = p[0] - c[0], y = p[1] - c[1], z = p[2] - c[2]; return x * x + y * y + z * z < kAskRange * kAskRange; }
static bool HoldsUnloadedModel(const TriData& td) { for (const Inst& in : td.v) if (g_mstate[in.model] != 2 && g_askWait[in.model] >= kAskWait && NearCamera(in.pos) && !ModelResident(in.model)) return true; return false; }
static bool HoldsFailedModel(const TriData& td) { for (const Inst& in : td.v) if (g_mstate[in.model] == 2) return true; return false; }
static void hCandAddImpl(void* mgr, void* edx, const float* pos, const float* nrm, const void* item, const void* tri)
{
    InterlockedIncrement(&g_candCount);
    int idx = ItemIndex(item);
    if (cfg.dumpProcedural) { Bump(g_itemSeen, idx); MaybeDumpProcedural(); }
    if (g_tableChecked == 0) CheckItemTable();
    if (g_tableChecked == 1 && g_itemsValid && idx >= 0 && idx < (int)g_items.size() && g_items[idx].inst) {
        const uint8_t* it = (const uint8_t*)item;
        const int model = *(const int*)(it + 4);
        const bool modelOk = model >= 0 && model < kMaxModels;
        if (modelOk) { g_vegSeen[model] = true; g_isProp[model] = g_items[idx].veg ? 0 : 1; if (!g_mname[model][0]) strncpy(g_mname[model], g_items[idx].name, 47); }
        if (modelOk && g_mstate[model] != 1) { std::lock_guard<std::mutex> l(g_instMx); g_seenModels.insert(model); }
        static LONG s_pass[kMaxModels]; static DWORD s_asked[kMaxModels];
        if (cfg.grassMaterialFix && g_mode != 1 && SpotCovered((uintptr_t)tri, pos)) { Bump(g_itemSupp, idx); return; }      // under a road: neither an instance nor a game entity
        bool doSupp = false;
        if (g_mode == 0 && modelOk && g_mstate[model] != 2) {
            doSupp = (g_mstate[model] == 1 || !g_failCount[model]) && (InterlockedIncrement(&s_pass[model]) & 31) != 0;      // 1 in 32 stays a real game entity: keeps the model referenced/streamed in
            if (doSupp && !ModelResident(model)) {      // not streamed in yet: a game entity asks for it, the other plants appear once it is there
                const DWORD now = GetTickCount();
                if (now - s_asked[model] > 1000 || (g_askWait[model] >= kAskWait && NearCamera(pos))) { s_asked[model] = now; doSupp = false; }
            }
        }
        if (doSupp) {
            Bump(g_itemSupp, idx);
            StoreInstance(tri, MakeInstance(it, idx, model, pos, nrm));
            InterlockedIncrement(&g_candSuppressed);
            return;               // do not create a game entity
        }
    }
    InterlockedIncrement(&g_nEnt);
    if (cfg.grassMaterialFix) MarkTriEntity((uintptr_t)tri, pos);
    oCandAdd(mgr, edx, pos, nrm, item, tri);
}

// edge bookkeeping for grass-material triangles: an edge used by only one grass triangle borders some other surface
struct TriEdges { uint64_t key[3]; float p[3][4]; };
static std::unordered_map<uint64_t, uint8_t> g_edgeCnt;
static std::unordered_map<uintptr_t, TriEdges> g_triEdges;
static inline uint64_t QPt(float x, float y) { int32_t a = (int32_t)lrintf(x * 20.f), b = (int32_t)lrintf(y * 20.f); return ((uint64_t)(uint32_t)a << 32) | (uint32_t)b; }
static inline uint64_t EdgeKey(uint64_t a, uint64_t b) { if (a > b) std::swap(a, b); uint64_t h = a * 0x9E3779B97F4A7C15ull; h ^= (h >> 29); h += b * 0xC2B2AE3D27D4EB4Full; h ^= (h >> 31); return h; }
static void EdgesRemove(uintptr_t tri)   // caller holds g_instMx
{
    auto it = g_triEdges.find(tri); if (it == g_triEdges.end()) return;
    for (int e = 0; e < 3; e++) { auto c = g_edgeCnt.find(it->second.key[e]); if (c != g_edgeCnt.end() && --c->second == 0) g_edgeCnt.erase(c); }
    g_triEdges.erase(it);
}
// GrassMaterialFix=1: grass polygons the game left untagged often lie under a road or pavement (terrain kept below the
// street). The mod tags them, so their plants would poke through the asphalt. Every live plant triangle is kept here with
// its corners; a plant of a grass triangle is hidden when a road, pavement or another plant triangle covers its spot from above.
static bool g_grassMat[256];      // materials listed in GrassMaterials
struct TriGeom { float v[9]; bool inj; uint8_t mat; int x0, y0, x1, y1; uintptr_t rec; uint32_t slot; std::vector<float> ents; };      // rec/slot: the scan record and slot that own the triangle; ents: spots (x,y,z) of game objects made for it
static std::unordered_map<uintptr_t, TriGeom> g_geom;                    // under g_instMx
static std::unordered_map<uint64_t, std::vector<uintptr_t>> g_geomCell;  // 4 m cells -> triangles touching them
static thread_local bool t_injecting = false;                             // the game is building a triangle the mod gave a grass tag
static thread_local uintptr_t t_rec = 0; static thread_local uint32_t t_slot = 0;      // ... for this scan record and slot
static std::unordered_set<uintptr_t> g_releaseQ;      // triangles to check and maybe regenerate: game objects near a surface that just came, or instances of a model that failed its probe
static const float kCell = 4.f;
// The plant manager keeps its triangles in one array; a pointer is a triangle that is still spawned when it lies inside the array and
// bit 2 of its state byte is set (the game clears it when the slot is released).
struct TriArray {
    uintptr_t base, end;
    TriArray() : base(*(uint32_t*)(A(G.PlantMgr) + 0xF30)), end(base + (uintptr_t)(*(uint32_t*)(A(G.PlantMgr) + 0x18)) * 0x60) {}
    bool Spawned(uintptr_t t) const { return t >= base && t < end && (((const uint8_t*)t)[0x55] & 4); }
};
static inline uint64_t CellKey(int x, int y) { return ((uint64_t)(uint32_t)x << 32) | (uint32_t)y; }
static volatile float g_coverRange = 120.f;      // covers are kept within this distance of the camera (plant radius + margin)
// cell index: 4 m cell -> ids of the triangles / polygons touching it
template <class Cells, class Id> static void CellsInsert(Cells& cells, int x0, int y0, int x1, int y1, Id id)
{
    for (int x = x0; x <= x1; x++) for (int y = y0; y <= y1; y++) cells[CellKey(x, y)].push_back(id);
}
template <class Cells, class Id> static void CellsErase(Cells& cells, int x0, int y0, int x1, int y1, Id id)
{
    for (int x = x0; x <= x1; x++) for (int y = y0; y <= y1; y++) {
        auto c = cells.find(CellKey(x, y)); if (c == cells.end()) continue;
        auto& v = c->second; for (size_t i = 0; i < v.size(); i++) if (v[i] == id) { v[i] = v.back(); v.pop_back(); break; }
        if (v.empty()) cells.erase(c);
    }
}
static void GeomRemove(uintptr_t tri)      // caller holds g_instMx
{
    auto it = g_geom.find(tri); if (it == g_geom.end()) return;
    CellsErase(g_geomCell, it->second.x0, it->second.y0, it->second.x1, it->second.y1, tri);
    g_geom.erase(it);
}
static void GeomMarkDirty(int x0, int y0, int x1, int y1, uintptr_t self)      // a surface came or went: plants of mod-tagged triangles around it are checked again
{
    for (int x = x0; x <= x1; x++) for (int y = y0; y <= y1; y++) {
        auto c = g_geomCell.find(CellKey(x, y)); if (c == g_geomCell.end()) continue;
        for (uintptr_t t : c->second) { if (t == self) continue; auto gi = g_geom.find(t); if (gi == g_geom.end() || !gi->second.inj) continue; auto b = g_byTri.find(t); if (b != g_byTri.end()) b->second.covDirty = true; if (!gi->second.ents.empty()) g_releaseQ.insert(t); }
    }
    if (self) { auto b = g_byTri.find(self); if (b != g_byTri.end()) b->second.covDirty = true; }
}
static bool TriZAt(const float* v, float x, float y, float* z)
{
    const float *a = v, *b = v + 3, *c = v + 6;
    float d = (b[1] - c[1]) * (a[0] - c[0]) + (c[0] - b[0]) * (a[1] - c[1]); if (fabsf(d) < 1e-6f) return false;
    float l1 = ((b[1] - c[1]) * (x - c[0]) + (c[0] - b[0]) * (y - c[1])) / d, l2 = ((c[1] - a[1]) * (x - c[0]) + (a[0] - c[0]) * (y - c[1])) / d, l3 = 1.f - l1 - l2;
    if (l1 < 0.f || l2 < 0.f || l3 < 0.f) return false;
    *z = l1 * a[2] + l2 * b[2] + l3 * c[2]; return true;
}
static void GeomAdd(uintptr_t tri, const float* t4, bool inj, uint32_t word, uintptr_t rec, uint32_t slot)      // t4: the game's triangle, corners 16 bytes apart; caller holds g_instMx
{
    GeomRemove(tri);
    TriGeom g; for (int k = 0; k < 3; k++) { g.v[k * 3] = t4[k * 4]; g.v[k * 3 + 1] = t4[k * 4 + 1]; g.v[k * 3 + 2] = t4[k * 4 + 2]; }
    g.mat = (uint8_t)(word & 0xff); g.inj = inj || g_grassMat[g.mat]; g.rec = rec; g.slot = slot;      // every grass triangle (tagged by the mod or by the game) is checked against covers: the game's own grass reaches under pavements too
    float mnx = std::min(g.v[0], std::min(g.v[3], g.v[6])), mxx = std::max(g.v[0], std::max(g.v[3], g.v[6]));
    float mny = std::min(g.v[1], std::min(g.v[4], g.v[7])), mxy = std::max(g.v[1], std::max(g.v[4], g.v[7]));
    g.x0 = (int)floorf(mnx / kCell); g.x1 = (int)floorf(mxx / kCell); g.y0 = (int)floorf(mny / kCell); g.y1 = (int)floorf(mxy / kCell);
    if (g.x1 - g.x0 > 64 || g.y1 - g.y0 > 64) return;      // implausibly large: ignore
    CellsInsert(g_geomCell, g.x0, g.y0, g.x1, g.y1, tri);
    g_geom[tri] = g;
    GeomMarkDirty(g.x0, g.y0, g.x1, g.y1, tri);
}
// Collision polygons without any plant tag (most roads and pavements) never become plant triangles, so the polygon scan
// hands them to CapturePoly instead: their world-space triangles are kept as "cover" surfaces too.
struct PolyGeom { float v[2][9]; int nt; int x0, y0, x1, y1; };
static std::unordered_map<uint64_t, PolyGeom> g_poly;                    // (bound, polygon) -> triangles; under g_instMx
static std::unordered_map<uint64_t, std::vector<uint64_t>> g_polyCell;   // 4 m cells -> polygons touching them
static void PolyRemove(uint64_t key)      // caller holds g_instMx
{
    auto it = g_poly.find(key); if (it == g_poly.end()) return;
    CellsErase(g_polyCell, it->second.x0, it->second.y0, it->second.x1, it->second.y1, key);
    g_poly.erase(it);
}
// world-space corners of polygon `idx` of a collision bound, the way the game's triangle builder computes them
// (bound: +0x8C polygons of 32 bytes with vertex indices at +0x10, +0xB0 int16 vertices, +0x90 scale, +0xA0 offset;
// entity: rows of its matrix at +0x00/+0x10/+0x20/+0x30, used unless the byte at +0x40 is set)
static int PolyWorld(const uint8_t* bound, const uint8_t* ent, uint32_t idx, float w[4][3])      // number of corners, 0 if unusable
{
    if (!bound) return 0;
    const uint8_t* polys = *(const uint8_t* const*)(bound + 0x8C); const int16_t* vtx = *(const int16_t* const*)(bound + 0xB0);
    if (!polys || !vtx || idx >= *(const uint32_t*)(bound + 0xCC)) return 0;
    const uint8_t* pr = polys + idx * 32; const uint16_t* ind = (const uint16_t*)(pr + 0x10);
    const float* sc = (const float*)(bound + 0x90); const float* of = (const float*)(bound + 0xA0);
    bool xf = false; const float* m = (const float*)ent;
    if (ent && !ent[0x40]) { uintptr_t q = *(const uintptr_t*)(ent + 0x44); if (q) { q = *(const uintptr_t*)(q + 0x38); xf = q != 0; } }
    const int nv = ind[3] ? 4 : 3;
    for (int k = 0; k < nv; k++) {
        const int16_t* qv = vtx + ind[k] * 3; float l[3] = { qv[0] * sc[0] + of[0], qv[1] * sc[1] + of[1], qv[2] * sc[2] + of[2] };
        if (xf) for (int r = 0; r < 3; r++) w[k][r] = m[r] * l[0] + m[4 + r] * l[1] + m[8 + r] * l[2] + m[12 + r]; else memcpy(w[k], l, 12);
    }
    return nv;
}
static void CapturePoly(const uint8_t* bound, uint32_t idx, float w[4][3], int nv)      // caller holds g_instMx
{
    PolyGeom g; g.nt = 0; static const int tri[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
    for (int t = 0; t < (nv == 4 ? 2 : 1); t++) {
        const float *a = w[tri[t][0]], *b = w[tri[t][1]], *c = w[tri[t][2]];
        float ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2], vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx, nl = sqrtf(nx * nx + ny * ny + nz * nz);
        if (nl < 1e-4f || fabsf(nz) < 0.3f * nl) continue;      // walls and slivers cannot cover the ground
        memcpy(g.v[g.nt], a, 12); memcpy(g.v[g.nt] + 3, b, 12); memcpy(g.v[g.nt] + 6, c, 12); g.nt++;
    }
    const uint64_t key = ((uint64_t)(uintptr_t)bound << 32) | idx;
    auto old = g_poly.find(key);
    if (old != g_poly.end()) { if (old->second.nt == g.nt && (!g.nt || !memcmp(old->second.v, g.v, sizeof(float) * 9 * g.nt))) return; PolyRemove(key); }
    if (!g.nt) return;
    float mnx = 1e30f, mny = 1e30f, mxx = -1e30f, mxy = -1e30f;
    for (int t = 0; t < g.nt; t++) for (int k = 0; k < 3; k++) { mnx = std::min(mnx, g.v[t][k * 3]); mxx = std::max(mxx, g.v[t][k * 3]); mny = std::min(mny, g.v[t][k * 3 + 1]); mxy = std::max(mxy, g.v[t][k * 3 + 1]); }
    g.x0 = (int)floorf(mnx / kCell); g.x1 = (int)floorf(mxx / kCell); g.y0 = (int)floorf(mny / kCell); g.y1 = (int)floorf(mxy / kCell);
    if (g.x1 - g.x0 > 32 || g.y1 - g.y0 > 32) return;
    CellsInsert(g_polyCell, g.x0, g.y0, g.x1, g.y1, key);
    g_poly[key] = g;
    GeomMarkDirty(g.x0, g.y0, g.x1, g.y1, 0);
}
// The polygon scan visits an untagged non-grass polygon (road, pavement): keep it as a possible cover while it is near
// the camera. The scan reaches it before the plants around it are made (it starts outside the plant radius), so their
// spots are checked against it from the start. Caller holds g_instMx.
static void OfferCover(const uint8_t* bound, const uint8_t* ent, uint32_t idx)
{
    if (g_poly.size() > 150000 || g_poly.count(((uint64_t)(uintptr_t)bound << 32) | idx)) return;
    float w[4][3]; const int nv = PolyWorld(bound, ent, idx, w); if (!nv) return;
    const float* cam = (const float*)A(G.CamPos); const float r = g_coverRange;
    bool nearCam = false; for (int k = 0; k < nv && !nearCam; k++) nearCam = fabsf(w[k][0] - cam[0]) < r && fabsf(w[k][1] - cam[1]) < r;
    if (nearCam) CapturePoly(bound, idx, w, nv);
}
// Is the spot of a plant of a mod-tagged triangle under another surface? Non-grass surfaces (roads, pavements) count when
// they are level with the plant or up to 3 m above it, also 25 cm around it (the plant's leaves); another grass triangle
// counts when it is 5 cm - 3 m above. Caller holds g_instMx.
static bool CoveredAt(uintptr_t self, const float* p)
{
    const TriArray arr;
    static const float off[5][2] = { { 0, 0 }, { 0.25f, 0 }, { -0.25f, 0 }, { 0, 0.25f }, { 0, -0.25f } };
    for (int sI = 0; sI < 5; sI++) {
        const float x = p[0] + off[sI][0], y = p[1] + off[sI][1]; const uint64_t ck = CellKey((int)floorf(x / kCell), (int)floorf(y / kCell)); float z;
        auto c = g_geomCell.find(ck);
        if (c != g_geomCell.end()) for (uintptr_t u : c->second) {
            if (u == self || !arr.Spawned(u)) continue;      // only triangles still spawned
            auto ug = g_geom.find(u); if (ug == g_geom.end()) continue;
            const bool grass = g_grassMat[ug->second.mat]; if (grass && sI) continue;
            if (TriZAt(ug->second.v, x, y, &z) && z - p[2] > (grass ? 0.05f : -0.03f) && z - p[2] < 3.f) return true;
        }
        auto pc = g_polyCell.find(ck);
        if (pc != g_polyCell.end()) for (uint64_t k : pc->second) {
            auto pg = g_poly.find(k); if (pg == g_poly.end()) continue;
            for (int t = 0; t < pg->second.nt; t++) if (TriZAt(pg->second.v[t], x, y, &z) && z - p[2] > -0.03f && z - p[2] < 3.f) return true;
        }
    }
    return false;
}
static void MarkTriEntity(uintptr_t tri, const float* p) { std::lock_guard<std::mutex> l(g_instMx); auto g = g_geom.find(tri); if (g != g_geom.end() && g->second.inj && g->second.ents.size() < 300) g->second.ents.insert(g->second.ents.end(), p, p + 3); }
static bool SpotCovered(uintptr_t tri, const float* p)
{
    std::lock_guard<std::mutex> l(g_instMx);
    auto g = g_geom.find(tri); return g != g_geom.end() && g->second.inj && CoveredAt(tri, p);
}
// the game released all plant triangles (teleport, mode switch): drop everything the mod tracks about them
static void ForgetAllTriangles()
{
    std::lock_guard<std::mutex> l(g_instMx);
    g_byTri.clear(); g_edgeCnt.clear(); g_triEdges.clear(); g_geom.clear(); g_geomCell.clear(); g_poly.clear(); g_polyCell.clear(); g_releaseQ.clear();
}
typedef void(__fastcall* TriReleaseFn)(void* tri);
static TriReleaseFn oTriRelease;
static void __fastcall hTriRelease(void* tri)
{
    { std::lock_guard<std::mutex> l(g_instMx); g_byTri.erase((uintptr_t)tri); EdgesRemove((uintptr_t)tri); auto g = g_geom.find((uintptr_t)tri); if (g != g_geom.end()) { TriGeom c = g->second; GeomRemove((uintptr_t)tri); GeomMarkDirty(c.x0, c.y0, c.x1, c.y1, 0); } }
    oTriRelease(tri);
}
typedef void(__cdecl* ResetFn)();
static ResetFn oReset;
static void __cdecl hReset2() { ForgetAllTriangles(); oReset(); }

// ---------------------------------------------------------------- D3DX (runtime-loaded) and VS patching
struct ID3DXBufferLite : IUnknown { virtual void* STDMETHODCALLTYPE GetBufferPointer() = 0; virtual DWORD STDMETHODCALLTYPE GetBufferSize() = 0; };
typedef HRESULT(WINAPI* PFN_Assemble)(const char*, UINT, const void*, void*, DWORD, ID3DXBufferLite**, ID3DXBufferLite**);
typedef HRESULT(WINAPI* PFN_Disasm)(const DWORD*, BOOL, const char*, ID3DXBufferLite**);
static PFN_Assemble pAssemble; static PFN_Disasm pDisasm; static HMODULE g_d3dx;
static bool LoadD3DX()
{
    if (pAssemble) return true;
    for (int v = 43; v >= 24; --v) {
        char n[32]; sprintf(n, "d3dx9_%d.dll", v);
        HMODULE m = GetModuleHandleA(n); if (!m) m = LoadLibraryA(n);
        if (m) { g_d3dx = m; pAssemble = (PFN_Assemble)GetProcAddress(m, "D3DXAssembleShader"); pDisasm = (PFN_Disasm)GetProcAddress(m, "D3DXDisassembleShader"); if (pAssemble && pDisasm) { Log("using %s", n); return true; } }
    }
    Log("d3dx9 not available"); return false;
}

// Reads at most one constant register per instruction: Direct3D 9 demands it. DXVK does not check, Microsoft's d3d9.dll refuses the shader.
static const char* kPrologue =
    "    dcl_texcoord6 v12\n    dcl_texcoord7 v13\n    dcl_texcoord8 v14\n    dcl_texcoord9 v15\n"
    "    mov r28, v12\n    mov r29, v13\n    mov r30, v14\n    mov r31, v15\n"
    "    add r24, r31, c250\n    mul r27, r24.x, c8\n    mad r27, r24.y, c9, r27\n    mad r27, r24.z, c10, r27\n    add r27, r27, c11\n"
    "    mul r24, r28.x, c8\n    mad r24, r28.y, c9, r24\n    mad r24, r28.z, c10, r24\n"
    "    mul r25, r29.x, c8\n    mad r25, r29.y, c9, r25\n    mad r25, r29.z, c10, r25\n"
    "    mul r26, r30.x, c8\n    mad r26, r30.y, c9, r26\n    mad r26, r30.z, c10, r26\n";

// the constant registers whose values the instance matrix replaces: c0..c3 and c8..c11
static bool IsVirtualisedConst(int n) { return (n >= 0 && n <= 3) || (n >= 8 && n <= 11); }
static bool PatchVsText(const std::string& src, std::string& out)
{
    // reject if shader defines constants we will virtualise, or uses r24+ temps
    // constants the shader defines itself in c0..c3 / c8..c11 are renamed (c240+N), so the registers can be virtualised for the instance matrices
    bool renamed[16] = {};
    { size_t p2 = 0; while (p2 < src.size()) { size_t e2 = src.find('\n', p2); if (e2 == std::string::npos) e2 = src.size(); std::string ln = src.substr(p2, e2 - p2); p2 = e2 + 1;
        size_t f2 = ln.find_first_not_of(" \t\r"); if (f2 == std::string::npos) continue; int n2 = -1; if (sscanf(ln.c_str() + f2, "def c%d", &n2) == 1 && IsVirtualisedConst(n2)) renamed[n2] = true; } }
    std::string res; size_t pos = 0; bool prologueDone = false; bool usesWorld = false;
    while (pos < src.size()) {
        size_t e = src.find('\n', pos); if (e == std::string::npos) e = src.size();
        std::string line = src.substr(pos, e - pos); pos = e + 1;
        size_t f = line.find_first_not_of(" \t\r");
        std::string t = f == std::string::npos ? "" : line.substr(f);
        bool isDcl = t.rfind("dcl_", 0) == 0;
        bool isDef = t.rfind("def ", 0) == 0 || t.rfind("defi ", 0) == 0 || t.rfind("defb ", 0) == 0;
        if (t.rfind("//", 0) == 0 || t.empty() || t.rfind("vs_", 0) == 0) { res += line + "\n"; continue; }
        if (isDef) {
            // def cN
            int n = -1;
            if (sscanf(t.c_str(), "def c%d", &n) == 1 && IsVirtualisedConst(n)) { size_t cpos = t.find("c" + std::to_string(n)); res += "    def c" + std::to_string(240 + n) + t.substr(cpos + 1 + std::to_string(n).size()) + "\n"; continue; }
            res += line + "\n"; continue;
        }
        if (!isDcl && !prologueDone) { res += kPrologue; prologueDone = true; }
        if (isDcl) { res += line + "\n"; continue; }
        // temp usage check
        for (size_t i = 0; i + 2 < t.size(); i++)
            if (t[i] == 'r' && isdigit((unsigned char)t[i + 1]) && (i == 0 || !isalnum((unsigned char)t[i - 1]))) { int r = atoi(t.c_str() + i + 1); if (r >= 24) return false; }
        // replace operands c0..c3 -> r28..r31, c8..c11 -> r24..r27 (not followed by digit; not 'cN[' relative)
        std::string o; size_t i = 0;
        while (i < t.size()) {
            if (t[i] == 'c' && (i == 0 || !(isalnum((unsigned char)t[i - 1]) || t[i - 1] == '_' || t[i - 1] == '.'))) {
                size_t j = i + 1; while (j < t.size() && isdigit((unsigned char)t[j])) j++;
                if (j > i + 1 && !(j < t.size() && isalnum((unsigned char)t[j]))) {
                    int n = atoi(t.c_str() + i + 1);
                    if (j < t.size() && t[j] == '[') return false;
                    if (IsVirtualisedConst(n) && renamed[n]) { o += "c" + std::to_string(240 + n); i = j; continue; }
                    if (n >= 0 && n <= 3) { o += "r" + std::to_string(28 + n); i = j; usesWorld = true; continue; }
                    if (n >= 8 && n <= 11) { o += "r" + std::to_string(24 + n - 8); i = j; usesWorld = true; continue; }
                }
            }
            o += t[i++];
        }
        res += "    " + o + "\n";
    }
    if (!prologueDone || !usesWorld) return false;
    if (cfg.normalTilt > 0.f) {   // grass blades: tilt the lighting normal towards the sky so headlights/low sun do not make them glow
        const std::string key = "    mul o2.xyz, r0, r0.w\n";
        size_t kp = res.find(key);
        bool r1used = false; for (size_t i = 0; i + 1 < res.size(); i++) if (res[i] == 'r' && res[i + 1] == '1' && (i + 2 >= res.size() || !isdigit((unsigned char)res[i + 2])) && (i == 0 || !isalnum((unsigned char)res[i - 1]))) { r1used = true; break; }
        if (kp != std::string::npos && !r1used && res.find("c231") == std::string::npos) {
            char rep[256]; snprintf(rep, sizeof rep, "    mad r1.xyz, r0, r0.w, c231.xyz\n    dp3 r1.w, r1, r1\n    rsq r1.w, r1.w\n    mul o2.xyz, r1, r1.w\n");
            res.replace(kp, key.size(), rep);
            size_t vp = res.find("vs_3_0"); size_t le = res.find('\n', vp);
            char df[96]; snprintf(df, sizeof df, "    def c231, 0, 0, %.3f, 0\n", cfg.normalTilt);
            res.insert(le + 1, df);
        }
    }
    out = res; return true;
}

// ---------------------------------------------------------------- D3D device hooks
static IDirect3DDevice9* g_dev;
static void* g_vtblOrig[120];
static IDirect3DVertexBuffer9* g_instVB; static UINT g_instVBCap;
struct VsPatch { IDirect3DVertexShader9* vs = nullptr; bool failed = false; };
static std::unordered_map<IDirect3DVertexShader9*, VsPatch> g_vsCache;
static std::unordered_map<IDirect3DVertexDeclaration9*, IDirect3DVertexDeclaration9*> g_declCache;

struct Batch { int bucket = -1; float dist = 0; float negT[4] = {0,0,0,0}; int failedDips = 0; int anyDip = 0; bool on = false; UINT count = 0; UINT byteOffset = 0; int model = -1; int draws = 0; bool failed = false; uint8_t alpha = 255; } g_batch;

static IDirect3DVertexShader9* GetPatchedVS(IDirect3DVertexShader9* vs)
{
    auto it = g_vsCache.find(vs);
    if (it != g_vsCache.end()) return it->second.vs;
    VsPatch p; p.failed = true;
    UINT size = 0;
    if (LoadD3DX() && SUCCEEDED(vs->GetFunction(nullptr, &size)) && size) {
        std::vector<DWORD> code(size / 4 + 1);
        vs->GetFunction(code.data(), &size);
        ID3DXBufferLite* dis = nullptr;
        if (SUCCEEDED(pDisasm(code.data(), FALSE, nullptr, &dis)) && dis) {
            std::string src((const char*)dis->GetBufferPointer(), dis->GetBufferSize()), patched;
            dis->Release();
            if (PatchVsText(src, patched)) {
                ID3DXBufferLite* bin = nullptr; ID3DXBufferLite* err = nullptr;
                HRESULT hr = pAssemble(patched.c_str(), (UINT)patched.size(), nullptr, nullptr, 0, &bin, &err);
                if (SUCCEEDED(hr) && bin) {
                    IDirect3DVertexShader9* nvs = nullptr;
                    if (SUCCEEDED(g_dev->CreateVertexShader((const DWORD*)bin->GetBufferPointer(), &nvs))) { p.vs = nvs; p.failed = false; }
                    bin->Release();
                } else Log("assemble failed hr=%08x: %s", (unsigned)hr, err ? (const char*)err->GetBufferPointer() : "?");
                if (err) err->Release();
            } else { DBG("VS %p not patchable", vs); static int dumped = 0; if (cfg.debug && dumped < 6) { dumped++; FILE* f = fopen("ProperGrass.vs.txt", "a"); if (f) { fprintf(f, "==== %p\n%s\n", vs, src.c_str()); fclose(f); } } }
        }
    }
    g_vsCache[vs] = p; DBG("VS %p -> patched %p (%s)", vs, p.vs, p.failed ? "FAILED" : "ok");
    return p.vs;
}

static IDirect3DVertexDeclaration9* GetInstDecl(IDirect3DVertexDeclaration9* d)
{
    auto it = g_declCache.find(d); if (it != g_declCache.end()) return it->second;
    UINT n = 0; d->GetDeclaration(nullptr, &n);
    std::vector<D3DVERTEXELEMENT9> el(n);
    d->GetDeclaration(el.data(), &n);
    // drop END, add 4 instance elements on stream 1
    while (!el.empty() && el.back().Stream == 0xFF) el.pop_back();
    for (int i = 0; i < 4; i++) { D3DVERTEXELEMENT9 e = { 1, (WORD)(i * 16), D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, (BYTE)(6 + i) }; el.push_back(e); }
    D3DVERTEXELEMENT9 endE = D3DDECL_END(); el.push_back(endE);
    IDirect3DVertexDeclaration9* nd = nullptr;
    if (FAILED(g_dev->CreateVertexDeclaration(el.data(), &nd))) nd = nullptr;
    g_declCache[d] = nd; return nd;
}

typedef HRESULT(STDMETHODCALLTYPE* DIP_t)(IDirect3DDevice9*, D3DPRIMITIVETYPE, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(STDMETHODCALLTYPE* Reset_t)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);

// DrawIndexedPrimitive: while our batch is active, turn the game's single draw into a hardware-instanced one
// FNV-1a of a shader's byte code (debug log only: tells the sample draw's shaders apart)
template <class Shader> static uint32_t ShaderHash(Shader* sh)
{
    uint32_t h = 2166136261u; UINT size = 0;
    if (sh && SUCCEEDED(sh->GetFunction(nullptr, &size)) && size) {
        std::vector<uint8_t> code(size); sh->GetFunction(code.data(), &size);
        for (UINT i = 0; i < size; i++) { h ^= code[i]; h *= 16777619u; }
    }
    return h;
}
static HRESULT STDMETHODCALLTYPE hDIP(IDirect3DDevice9* d, D3DPRIMITIVETYPE pt, INT bv, UINT mi, UINT nv, UINT si, UINT pc)
{
    DIP_t orig = (DIP_t)g_vtblOrig[82];
    if (g_batch.on) g_batch.anyDip++;
    if (!g_batch.on) { g_dipAll++; return orig(d, pt, bv, mi, nv, si, pc); }
    if (g_batch.failed || !g_instVB) {      // our sample draw must never reach the screen un-instanced (it sits right in front of the camera)
        static LONG leaks = 0; if (cfg.debug && leaks++ < 20) Log("sample draw swallowed (failed=%d vb=%p model=%d)", (int)g_batch.failed, (void*)g_instVB, g_batch.model);
        return S_OK;
    }
    IDirect3DVertexShader9* vs = nullptr; IDirect3DVertexDeclaration9* decl = nullptr;
    d->GetVertexShader(&vs); d->GetVertexDeclaration(&decl);
    IDirect3DVertexShader9* pvs = vs ? GetPatchedVS(vs) : nullptr;
    IDirect3DVertexDeclaration9* pdecl = decl ? GetInstDecl(decl) : nullptr;
    if (cfg.debug) {      // which meshes/shaders does the sample draw issue, and how does that depend on the view?
        static int nl = 0; const float* rr = (const float*)A(G.CamRows());
        bool steep = rr[6] < -0.5f; static bool lastSteep = false; if (steep != lastSteep) { lastSteep = steep; nl = 0; }
        if (nl < 40) { nl++; const uint32_t h = ShaderHash(vs);
            IDirect3DPixelShader9* ps = nullptr; d->GetPixelShader(&ps); const uint32_t ph = ShaderHash(ps); if (ps) ps->Release();
            Log("[dip] %s model=%d bucket=%d dist=%.1f vs=%08x ps=%08x prims=%u verts=%u patched=%d", steep ? "STEEP" : "level", g_batch.model, g_batch.bucket, g_batch.dist, h, ph, pc, nv, pvs && pdecl ? 1 : 0); }
    }
    HRESULT hr;
    if (!pvs || !pdecl) {
        g_batch.failedDips++;      // this mesh cannot be instanced: skip only it, the other meshes of the model still draw
        hr = S_OK;
    } else {
        d->SetVertexShaderConstantF(250, g_batch.negT, 1);
        d->SetVertexShader(pvs); d->SetVertexDeclaration(pdecl);
        d->SetStreamSourceFreq(0, D3DSTREAMSOURCE_INDEXEDDATA | g_batch.count);
        d->SetStreamSource(1, g_instVB, g_batch.byteOffset, 64);
        d->SetStreamSourceFreq(1, D3DSTREAMSOURCE_INSTANCEDATA | 1u);
        float c207[4] = { 0, 0, 0, 0 }; const bool faded = g_batch.alpha != 255;      // FadeMode=1: FusionFix's shaders squeeze the fade into its last quarter (a pop) unless c207.x is set; the game's own shaders do not use it
        if (faded) { d->GetPixelShaderConstantF(207, c207, 1); const float linear[4] = { 1.f, c207[1], c207[2], c207[3] }; d->SetPixelShaderConstantF(207, linear, 1); }
        hr = orig(d, pt, bv, mi, nv, si, pc);
        if (faded) d->SetPixelShaderConstantF(207, c207, 1);
        d->SetStreamSourceFreq(0, 1); d->SetStreamSourceFreq(1, 1);
        d->SetStreamSource(1, nullptr, 0, 0);
        d->SetVertexShader(vs); d->SetVertexDeclaration(decl);
        g_batch.draws++; g_dipOurs++; g_instDrawn += g_batch.count;
        if (g_batch.model >= 0 && g_batch.model < kMaxModels && g_isProp[g_batch.model]) { g_dipProp++; g_instProp += g_batch.count; }
    }
    if (vs) vs->Release(); if (decl) decl->Release();
    return hr;
}

// GPU time of the grass draws: timestamp pairs around each run, read back 3 frames later
struct GpuSlot { IDirect3DQuery9* q[8] = {}; int n = 0; };
static GpuSlot g_gs[4]; static IDirect3DQuery9* g_freqQ; static UINT64 g_gpuFreq; static double g_gpuMs = 0; static int g_gpuFrames = 0;
static void GpuReleaseAll() { for (auto& s : g_gs) { for (auto*& q : s.q) if (q) { q->Release(); q = nullptr; } s.n = 0; } if (g_freqQ) { g_freqQ->Release(); g_freqQ = nullptr; } g_gpuFreq = 0; }
static HRESULT STDMETHODCALLTYPE hReset(IDirect3DDevice9* d, D3DPRESENT_PARAMETERS* pp)
{
    GpuReleaseAll();
    if (g_instVB) { g_instVB->Release(); g_instVB = nullptr; }
    for (auto& v : g_vsCache) if (v.second.vs) v.second.vs->Release();
    g_vsCache.clear();
    for (auto& v : g_declCache) if (v.second) v.second->Release();
    g_declCache.clear();
    HRESULT hr = ((Reset_t)g_vtblOrig[16])(d, pp);
    if (SUCCEEDED(hr) && pp && pp->BackBufferHeight) g_aspect = (float)pp->BackBufferWidth / pp->BackBufferHeight;
    return hr;
}

static bool PatchVtable(void* obj, int idx, void* fn, void*& orig)
{
    void** vt = *(void***)obj;
    DWORD old; if (!VirtualProtect(&vt[idx], 4, PAGE_READWRITE, &old)) return false;
    orig = vt[idx]; vt[idx] = fn; VirtualProtect(&vt[idx], 4, old, &old);
    return true;
}

static std::string g_routePath;
static HRESULT STDMETHODCALLTYPE hEndScene(IDirect3DDevice9*);
static bool EnsureDevice()
{
    if (g_dev) return true;
    IDirect3DDevice9* d = *(IDirect3DDevice9**)A(G.D3DDevicePtr);
    if (!d || IsBadReadPtr(d, 4)) return false;
    g_dev = d;
    { IDirect3DSurface9* bb = nullptr; D3DSURFACE_DESC bd = {}; if (SUCCEEDED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) && bb) { bb->GetDesc(&bd); bb->Release(); if (bd.Height) g_aspect = (float)bd.Width / bd.Height; } }
    bool ok = PatchVtable(d, 82, (void*)&hDIP, g_vtblOrig[82]) && PatchVtable(d, 16, (void*)&hReset, g_vtblOrig[16]) && (g_routePath.empty() || PatchVtable(d, 42, (void*)&hEndScene, g_vtblOrig[42]));
    Log("device %p hooks %s", d, ok ? "ok" : "FAILED");
    return ok;
}

// ---------------------------------------------------------------- frame packets
struct Group { int model; uint32_t first; uint32_t count; uint8_t alpha; };
static int g_preCnt[kMaxModels]; static float g_fSum[kMaxModels];
struct Packet { float samplePos[3] = {0,0,0}; std::vector<Group> groups; std::vector<float> data; std::vector<int> probe; };       // data: 16 floats / instance; probe: models still in the unknown state
static Packet g_packets[4];
static volatile int g_goodDirPub = -1;
static volatile LONG g_frameNo = 0;
static int g_logFrames = 0;
static volatile LONG g_edAll = 0;

struct BItem { const Inst* in; float f; uint8_t alpha; };
static const int kFadeSteps = 8;      // FadeMode=1: levels of the game's dithered LOD fade; every level of a model is a draw of its own
static inline float Clamp01(float u) { return u < 0.f ? 0.f : (u > 1.f ? 1.f : u); }
static inline float Smooth01(float u) { return u * u * (3.f - 2.f * u); }      // smoothstep of a value already in 0..1
static inline uint8_t FadeAlpha(float fade) { return (uint8_t)((int)ceilf(fade * kFadeSteps) * 255 / kFadeSteps); }      // 0 = nothing to draw, 255 = opaque
// View cone: a circular cone around the camera's forward axis that contains the whole screen (vertical FOV up to 70 deg,
// current aspect ratio) with 15% spare for the one-frame lag; plants within `margin` of the cone are kept.
struct ViewCone {
    const float* fwd; float tanC, margin;
    // true when a sphere of radius rad, at offset (dx,dy,dz) from the camera (d2 = dx*dx + dy*dy), lies outside the cone
    bool Excludes(float dx, float dy, float dz, float d2, float rad) const
    {
        const float z = dx * fwd[0] + dy * fwd[1] + dz * fwd[2];
        const float lim = z * tanC + margin + rad * (1.f + tanC);
        return lim <= 0.f || d2 + dz * dz - z * z > lim * lim;
    }
};
// How much of a plant is kept near the edge of its grass triangle: -1 = removed (inside EdgeMargin), 0.25..1 = shrunk, 1 = untouched.
// bnd: the triangle's boundary edges as (x1, y1, x2, y2).
static float EdgeFactor(const float* pos, const float (*bnd)[4], int nb)
{
    if (!nb) return 1.f;
    float dmin2 = 1e30f;
    for (int e = 0; e < nb; e++) {
        float ax = bnd[e][0], ay = bnd[e][1], ex = bnd[e][2] - ax, ey = bnd[e][3] - ay;
        float px = pos[0] - ax, py = pos[1] - ay, L = ex * ex + ey * ey;
        float t = L > 1e-8f ? (px * ex + py * ey) / L : 0.f; t = Clamp01(t);
        float qx = px - ex * t, qy = py - ey * t;
        float q2 = qx * qx + qy * qy; if (q2 < dmin2) dmin2 = q2;
    }
    const float dm = sqrtf(dmin2);
    if (dm < cfg.edgeMargin) return -1.f;
    if (dm < cfg.edgeMargin + cfg.edgeSoft && cfg.edgeSoft > 0.01f) return 0.25f + 0.75f * Smooth01((dm - cfg.edgeMargin) / cfg.edgeSoft);
    return 1.f;
}
static void BuildPacket(Packet& pk)
{
    pk.groups.clear(); pk.data.clear(); pk.probe.clear();
    memset(g_preCnt, 0, sizeof g_preCnt); memset(g_fSum, 0, sizeof g_fSum);
    const float* cam = (const float*)A(G.CamPos);
    const float* fwd = (const float*)A(G.CamRows() + 0x10);
    for (int i = 0; i < 3; i++) pk.samplePos[i] = cam[i] + fwd[i] * 4.0f;
    float R = cfg.drawDistance > 0 ? cfg.drawDistance : *(float*)(A(G.PlantMgr) + 0x14);
    if (R < 10.f) R = 10.f;
    float R2 = R * R;
    g_coverRange = R + 25.f;
    float fw = cfg.fadeWidth; if (fw > R * 0.6f) fw = R * 0.6f;
    const bool cull = cfg.frustumCull != 0;
    const float tv = 0.70f, th = tv * g_aspect;
    const ViewCone cone = { fwd, sqrtf(th * th + tv * tv) * 1.15f, 2.5f };
    static std::vector<BItem> bucket[kMaxModels];
    static std::vector<int> used;
    used.clear();
    std::lock_guard<std::mutex> l(g_instMx);
    for (int m : g_seenModels) if (g_mstate[m] == 0) pk.probe.push_back(m);
    size_t total = 0;
    const TriArray arr;
    for (auto it = g_byTri.begin(); it != g_byTri.end();) {
        if (!arr.base || !arr.Spawned(it->first)) { it = g_byTri.erase(it); continue; }      // slot no longer in "spawned" state
        TriData& td0 = it->second;
        if (!td0.v.empty()) {      // whole triangle out of range / out of view: skip all its plants at once
            float c[3], ext2 = 0.f; for (int k = 0; k < 3; k++) { c[k] = 0.5f * (td0.bmin[k] + td0.bmax[k]); float e = td0.bmax[k] - td0.bmin[k]; ext2 += e * e; }
            const float rad = 0.5f * sqrtf(ext2);
            float dx = c[0] - cam[0], dy = c[1] - cam[1], d2 = dx * dx + dy * dy;
            if (d2 > (R + rad) * (R + rad)) { if (cfg.debug) for (const Inst& in : td0.v) if (in.model < kMaxModels) g_preCnt[in.model]++; ++it; continue; }
            if (cull && cone.Excludes(dx, dy, c[2] - cam[2], d2, rad)) { if (cfg.debug) for (const Inst& in : td0.v) if (in.model < kMaxModels) g_preCnt[in.model]++; ++it; continue; }
        }
        // boundary edges of this triangle (edges not shared with another grass triangle)
        float bnd[3][4]; int nb = 0, sig = 0;
        if (cfg.edgeMargin > 0.f) { auto te = g_triEdges.find(it->first); if (te != g_triEdges.end()) for (int e = 0; e < 3; e++) { auto c = g_edgeCnt.find(te->second.key[e]); if (c != g_edgeCnt.end() && c->second == 1) { memcpy(bnd[nb++], te->second.p[e], 16); sig |= 1 << e; } } }
        TriData& td = it->second;
        if (td.covDirty) {      // plants of a mod-tagged grass triangle under another surface (a road over the terrain): hide them
            td.covDirty = false;
            auto gi = cfg.grassMaterialFix ? g_geom.find(it->first) : g_geom.end();
            const bool inj = gi != g_geom.end() && gi->second.inj;
            for (Inst& in : td.v) in.cov = inj && CoveredAt(it->first, in.pos) ? 1 : 0;
        }
        if (td.sig != sig) {      // the edge situation changed (or new plants): recompute the cached edge factors of this triangle
            td.sig = sig;
            for (Inst& in : td.v) in.es = EdgeFactor(in.pos, bnd, nb);
        }
        for (const Inst& in : td.v) {
            if (cfg.debug && in.model < kMaxModels) g_preCnt[in.model]++;
            if (in.es < 0.f || in.cov) continue;
            float dx = in.pos[0] - cam[0], dy = in.pos[1] - cam[1];
            float d2 = dx * dx + dy * dy;
            if (d2 > R2) continue;
            if (cull && cone.Excludes(dx, dy, in.pos[2] - cam[2], d2, 0.f)) continue;
            if (total >= (size_t)cfg.maxInstances) break;
            float f = in.es; uint8_t alpha = 255;
            if (fw > 0.5f) {
                const float fade = Smooth01(Clamp01((R - sqrtf(d2)) / fw));
                if (cfg.fadeMode == 1) alpha = FadeAlpha(fade); else f *= fade;
            }
            if (f <= 0.02f || !alpha) continue;
            if (bucket[in.model].empty()) used.push_back(in.model);
            g_fSum[in.model] += f;
            bucket[in.model].push_back({ &in, f, alpha }); total++;
        }
        ++it;
    }
    for (int m : used) {
        auto& b = bucket[m];
        const uint8_t* mi = *(const uint8_t**)A(G.ModelInfoTable + 4 * m);
        float minZ = mi ? *(const float*)(mi + 0x28) : 0.f;
        if (cfg.debug && g_logFrames < 3) Log("model %d: modelinfo=%p minZ=%.3f count=%zu", m, mi, minZ, b.size());
        if (cfg.fadeMode == 1) std::sort(b.begin(), b.end(), [](const BItem& x, const BItem& y) { return x.alpha > y.alpha; });
        size_t o = pk.data.size(); pk.data.resize(o + b.size() * 16);
        for (size_t i = 0; i < b.size(); i++) {      // one group per model, or per model and fade level
            if (i == 0 || b[i].alpha != b[i - 1].alpha) pk.groups.push_back({ m, (uint32_t)(o / 16 + i), 0, b[i].alpha });
            pk.groups.back().count++;
        }
        float* dst = &pk.data[o];
        for (const BItem& bi : b) {
            const Inst* in = bi.in; const float f = bi.f; const float* B = in->base;
            dst[0] = B[0] * f; dst[1] = B[1] * f; dst[2] = B[2] * f; dst[3] = 0.f;
            dst[4] = B[3] * f; dst[5] = B[4] * f; dst[6] = B[5] * f; dst[7] = 0.f;
            dst[8] = B[6] * f; dst[9] = B[7] * f; dst[10] = B[8] * f; dst[11] = 0.f;
            const float lift = -minZ * f;      // the model's lowest point sits on the spot: moved along its own up axis, which leans on slopes
            dst[12] = in->pos[0] + B[6] * lift; dst[13] = in->pos[1] + B[7] * lift; dst[14] = in->t0z + B[8] * lift; dst[15] = 1.f;
            dst += 16;
        }
        b.clear();
    }
}

// ---------------------------------------------------------------- draw commands
// Strategy: we do not insert our own entity commands into the draw list (they were culled / ran with the wrong state).
// Instead, right after the game executes a *real* entity command inside the deferred G-buffer pass (so all render
// state, viewport and technique are valid), we run our own sample entity draw for each vegetation model and turn its
// DrawIndexedPrimitive into a single instanced draw.
typedef void*(__cdecl* DcAlloc_t)(size_t, int);
typedef void(__fastcall* DcAppend_t)(void*, void*);
typedef void*(__fastcall* DcEntityCtor_t)(void* self, void*, int model, int b32, int b33, int b34, const void* mtx, int b35, int b36);
typedef void(__fastcall* EntDraw_t)(void*);
static EntDraw_t oEntDraw;

struct CbDc { void** vt; uint32_t id; int kind; Packet* pk; int group; };
static void* g_cbVt[3];
static void __fastcall CbDtor(void* self, void*, unsigned) {}
static int __fastcall CbSize(void*, void*) { return 0x18; }
static void __fastcall CbDraw(CbDc* dc, void*);

static void AppendMarker(Packet* pk)
{
    CbDc* dc = (CbDc*)((DcAlloc_t)A(G.DcAlloc))(0x18, 0);
    if (!dc) return;
    uint32_t* idc = (uint32_t*)A(G.DcIdCounter);
    dc->vt = g_cbVt; dc->id = dc->id ^ ((dc->id ^ *idc) & 0x3fff); (*idc)++;
    dc->kind = 2; dc->pk = pk; dc->group = 0;
    ((DcAppend_t)A(G.DcAppend))(dc, nullptr);
}

alignas(16) static const float kIdentity[16] = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };      // 16-aligned: read with movaps by the game and by hooks of other plugins
// The game's entity draw command only uses 0x38 bytes, but ZMenu detours its constructor and writes a matrix up to +0x70:
// keep a wide margin or that overflows the heap block.
struct SampleDc { alignas(16) uint8_t mem[0x100] = {}; };
static SampleDc* g_samples[kMaxModels];      // made by HoldModel before the first packet with the model is drawn
// mingw's operator new only guarantees 8-byte alignment, ignoring alignas(16); the game's entity code (and plugins hooking it, e.g. ZMenu) copy matrices with movaps
static SampleDc* NewSampleDc() { return new (_aligned_malloc(sizeof(SampleDc), 16)) SampleDc(); }
// The game may unload a model that nothing references, even while we draw it. The constructor of its entity draw command references the
// model until the frame being built has been drawn, so every frame constructs one per model. Main thread only: the list of references has no lock.
static void HoldModel(int model)
{
    if (!*(uintptr_t*)A(G.ModelInfoTable + 4 * model)) return;
    static SampleDc spare;
    SampleDc*& sd = g_samples[model]; const bool first = !sd;
    if (first) sd = NewSampleDc();
    ((DcEntityCtor_t)A(G.DcEntityCtor))(first ? sd->mem : spare.mem, nullptr, model, 255, 254, 0, kIdentity, 0, 0);      // the render thread may be using the model's own command
}
static void HoldModels(const Packet& pk)
{
    int last = -1;
    for (const Group& g : pk.groups) if (g.model != last) HoldModel(last = g.model);      // the fade levels of a model are neighbours
    for (int m : pk.probe) HoldModel(m);
}

static Packet* g_curPacket;               // set by the marker command (render thread)
static LONG g_fbRuns = 0, g_fbSkip = 0;
static unsigned g_ranMask = 0;
static bool g_inRun = false;


static int g_goodDir = -1;               // (mirrored to g_goodDirPub) calibrated sample direction (axis*2+sign) in camera basis
static float g_zeroInst[16] = {0};

// Draws the sample entity of `model` (one attempt) with the instance buffer already uploaded; returns number of instanced draws.
// b32 = entity alpha (LOD fade, sent to the shader as globalScalars.x, which draws it dithered): opaque except for FadeMode=1.
// b33 = second globalScalars component, copied from fully visible real vegetation commands.
static uint8_t g_ambB33 = 254;
static float g_goodDist = 4.0f; static long g_dbgAttempts = 0, g_dbgAnyDip = 0, g_dbgFailed = 0, g_dbgUploadFail = 0;
// The game's drawable draw (vtable +0x20; one small wrapper per build, see the byte signatures below) walks the mesh list at drawable+0x40. A drawable
// without that list (some props have no detail-level mesh list) makes the game read a null pointer. Returns false if the model would do that.
static bool DrawableDrawable(int model)
{
    uintptr_t mi, a, d = 0, vt, fn, lst;
    if (!Rd(A(G.ModelInfoTable) + model * 4, &mi) || !mi || !Rd(mi + 8, &a)) return false;
    if (a) { if (!Rd(a + 0xB4, &d)) return false; }
    else { uintptr_t q; if (!Rd(mi + 0xC, &q) || !q || !Rd(q, &d)) return false; }
    if (!d || !Rd(d, &vt) || !vt || !Rd(vt + 0x20, &fn) || !fn || IsBadReadPtr((void*)fn, 7)) return false;
    // the same wrapper as the compiler emitted it in each build: 1.2.0.59 / Complete Edition and 1.0.8.0
    static const BYTE wrapCE[7] = { 0xFF, 0x74, 0x24, 0x10, 0x83, 0xC1, 0x10 };
    static const BYTE wrap1080[13] = { 0x8B, 0x44, 0x24, 0x10, 0x8B, 0x54, 0x24, 0x08, 0x56, 0x8B, 0x74, 0x24, 0x10 };
    if (IsBadReadPtr((void*)fn, 13)) return true;
    if (memcmp((void*)fn, wrapCE, sizeof wrapCE) == 0 || memcmp((void*)fn, wrap1080, sizeof wrap1080) == 0) return Rd(d + 0x40, &lst) && lst != 0;
    return true;      // another drawable class: nothing known to check
}
static const float kSampleDists[5] = { 4.0f, 2.5f, 1.5f, 7.0f, 10.0f };
static int SampleAttempt(int model, int dirChoice, int bucket, float dist = 4.0f)
{
    if (model < 0 || model >= kMaxModels) return 0;
    SampleDc* sd = g_samples[model];
    if (!sd || !DrawableDrawable(model)) return -2;
    const float* camp = (const float*)A(G.CamPos);
    const float* rows = (const float*)A(G.CamRows());
    int axis = dirChoice >> 1; float sg = (dirChoice & 1) ? 1.f : -1.f;
    float p[3]; for (int k = 0; k < 3; k++) p[k] = camp[k] + sg * dist * rows[axis * 4 + k];
    for (int k = 0; k < 3; k++) g_batch.negT[k] = -p[k];
    g_batch.failed = false; g_batch.draws = 0; g_batch.anyDip = 0; g_batch.failedDips = 0; g_batch.on = true; g_batch.model = model; g_batch.bucket = bucket; g_batch.dist = dist;
    memcpy(sd->mem + 0x20, p, 12);
    sd->mem[0x35] = (uint8_t)bucket; sd->mem[0x32] = g_batch.alpha; sd->mem[0x33] = g_ambB33;
    oEntDraw(sd->mem);
    g_batch.on = false;
    g_dbgAttempts++; g_dbgAnyDip += g_batch.anyDip; if (g_batch.failedDips) g_dbgFailed++;
    return g_batch.draws;
}

static bool UploadInstances(const float* data, UINT count)
{
    UINT need = count * 64;
    if (!g_instVB) {
        g_instVBCap = (UINT)cfg.maxInstances * 64 * 2;
        if (FAILED(g_dev->CreateVertexBuffer(g_instVBCap, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &g_instVB, nullptr))) { g_instVB = nullptr; return false; }
    }
    static UINT cursor = 0;
    DWORD flags = D3DLOCK_NOOVERWRITE;
    if (cursor + need > g_instVBCap) { cursor = 0; flags = D3DLOCK_DISCARD; }
    void* p = nullptr;
    if (FAILED(g_instVB->Lock(cursor, need, &p, flags)) || !p) return false;
    memcpy(p, data, need);
    g_instVB->Unlock();
    g_batch.count = count; g_batch.byteOffset = cursor; g_batch.alpha = 255;
    cursor += need;
    return true;
}

static uint8_t g_bucketMask[kMaxModels];      // buckets in which a model has drawn
static uint8_t g_emptyMask[kMaxModels];       // buckets tried that drew nothing (re-checked every 64 frames)
// Note: models with meshes in two buckets (e.g. leaves cutout + flower opaque) must draw in BOTH every frame. The old
// scheme cleared the masks every 600 frames and then throttled the second bucket, so one part of such plants blinked.
static int g_frameDraws[kMaxModels]; static volatile LONG g_totalDraws[kMaxModels]; static volatile LONG g_lastDraws = 0, g_lastDrawFrames = 0;
// a model drew `draws` instanced meshes in `bit`'s bucket this frame
static void NoteDraws(int model, uint8_t bit, int draws)
{
    const int m = model & (kMaxModels - 1);
    g_frameDraws[m] += draws; g_bucketMask[m] |= bit; g_emptyMask[m] &= (uint8_t)~bit;
}
// A model turned out not to be instanceable: the triangles that hold instances of it are made again, now with game objects.
static void ReleaseFailedInstances()
{
    std::lock_guard<std::mutex> l(g_instMx);
    for (const auto& t : g_byTri) if (HoldsFailedModel(t.second)) g_releaseQ.insert(t.first);
}
static void RunGroups(Packet* pk, int bucket)
{
    if (!EnsureDevice()) return;
    static int logged = 0;
    // 1) models already confirmed: draw all their instances
    for (size_t gi = 0; gi < pk->groups.size(); gi++) {
        const Group& g = pk->groups[gi];
        if (g_mstate[g.model & (kMaxModels - 1)] != 1) continue;
        const uint8_t bit = (uint8_t)(1u << bucket); const bool lite = (g_emptyMask[g.model & (kMaxModels - 1)] & bit) && !(g_bucketMask[g.model & (kMaxModels - 1)] & bit);      // bucket known to hold no mesh of this model: cheap re-check only
        if (lite && g_goodDir >= 0) {      // only every 64th frame: uploading and drawing for a bucket the model has no meshes in is wasted work
            if (((g_renderFrame + g.model) & 63) != 0) continue;
            if (!UploadInstances(&pk->data[(size_t)g.first * 16], g.count)) { g_dbgUploadFail++; return; }
            g_batch.alpha = g.alpha;
            int dr = SampleAttempt(g.model, g_goodDir, bucket, g_goodDist);
            if (dr > 0) NoteDraws(g.model, bit, dr);
            continue;
        }
        if (!UploadInstances(&pk->data[(size_t)g.first * 16], g.count)) { g_dbgUploadFail++; return; }
        g_batch.alpha = g.alpha;
        int order[6], n = 0; if (g_goodDir >= 0) order[n++] = g_goodDir; for (int c = 0; c < 6; c++) if (c != g_goodDir) order[n++] = c;
        int draws = 0;
        {   // the sample must sit where the game does not cull it: first try other distances along the calibrated direction (steep downward views cull the usual 4 m)
            float gd = g_goodDist;
            for (int k = 0; k < 5 && draws <= 0; k++) { float d = k == 0 ? gd : kSampleDists[k - 1 < 0 ? 0 : k - 1]; if (k > 0 && d == gd) continue; draws = SampleAttempt(g.model, order[0], bucket, d); if (draws > 0) g_goodDist = d; }
        }
        for (int a = 0; a < n && draws <= 0; a++) { draws = SampleAttempt(g.model, order[a], bucket); if (draws > 0 && g_goodDir != order[a]) { g_goodDir = order[a]; g_goodDirPub = g_goodDir; Log("sample direction re-calibrated to %d", g_goodDir); } }
        if (draws > 0) NoteDraws(g.model, bit, draws);
        else if (draws == 0 && !(g_bucketMask[g.model & (kMaxModels - 1)] & bit)) g_emptyMask[g.model & (kMaxModels - 1)] |= bit;      // draws < 0: the model is not streamed in (any more), it comes back
        if (logged < 30 && draws > 0) { logged++; Log("run: bucket=%d model=%d count=%u draws=%d goodDir=%d", bucket, g.model, g.count, draws, g_goodDir); }
    }
    // 2) probe models still in the unknown state (a few per frame)
    static size_t turns[8]; std::vector<int> unknown;      // one count per bucket: with a shared one, a model could be tried only in the buckets where it has no mesh
    for (int m : pk->probe) if (g_mstate[m] == 0) unknown.push_back(m);
    if (!unknown.empty()) {
        if (!UploadInstances(g_zeroInst, 1)) return;
        for (int k = 0; k < 4 && k < (int)unknown.size(); k++) {
            const size_t turn = turns[bucket & 7]++; const int m = unknown[turn % unknown.size()];
            const int n = (int)(turn / unknown.size()); const bool calibrated = g_goodDir >= 0 && !(n & 1);      // every other try looks for another spot: the calibrated one is culled in some views
            int dir = calibrated ? g_goodDir : (n >> 1) % 6;
            int draws = SampleAttempt(m, dir, bucket, calibrated ? g_goodDist : kSampleDists[(n / 12) % 5]);
            if (draws == -2) {
                if (!ModelResident(m)) continue;      // not streamed in yet
                g_mtries[m] = 6000; g_failCount[m] = 2; draws = 0;      // loaded, but without a mesh list: it can never be instanced
            }
            if (g_batch.failedDips && draws > 0) draws = 0;      // a model is only confirmed when ALL its meshes instance cleanly
            if (draws > 0) { g_mstate[m] = 1; g_mtries[m] = 0; if (g_goodDir < 0) { g_goodDir = dir; g_goodDirPub = dir; } Log("model %d (%s): probe OK (bucket %d, dir %d) -> instancing enabled", m, g_mname[m], bucket, dir); }
            else if (++g_mtries[m] > (g_goodDir >= 0 && !g_failCount[m] ? 600 : 6000)) {      // its plants are hidden during the first round: keep that one short
                uint8_t& failed = g_failCount[m]; if (ModelResident(m) && failed < 255) failed++; g_mstate[m] = 2; ReleaseFailedInstances(); g_failFrame[m] = failed >= 3 ? 0x7fffffff : (LONG)g_renderFrame;      // a loaded model that never draws in 3 full rounds stays on game entities for good
                Log("model %d (%s): probe failed (draws=%d, tries=%d, resident=%d) -> staying on game entities%s", m, g_mname[m], draws, g_mtries[m], (int)ModelResident(m), failed >= 3 ? " for good" : ""); }
        }
    }
}

static void GpuStamp(GpuSlot& s)
{
    if (s.n >= 8) return;
    if (!s.q[s.n] && FAILED(g_dev->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &s.q[s.n]))) { s.q[s.n] = nullptr; return; }
    s.q[s.n]->Issue(D3DISSUE_END); s.n++;
}
static void TimedRun(Packet* pk, int B)
{
    if (!cfg.profile) { g_inRun = true; RunGroups(pk, B); g_inRun = false; return; }
    GpuSlot& s = g_gs[g_renderFrame & 3];
    bool gpu = s.n <= 6; if (gpu) GpuStamp(s);
    if (gpu && (s.n & 1) == 0) gpu = false;      // begin stamp failed
    LONGLONG t0 = Qpc();
    g_inRun = true; RunGroups(pk, B); g_inRun = false;
    g_tRun += Qpc() - t0;
    if (gpu) { GpuStamp(s); if (s.n & 1) s.n--; }
}
// once per rendered frame (render thread): frame time, GPU readback, periodic report
static void PerfFrame()
{
    static LONGLONG last = 0, winStart = 0; static std::vector<float> ft; static int dipFrames = 0; static int lastMode = -1;
    LONGLONG now = Qpc();
    static int lastCull = -1; if (cfg.frustumCull != lastCull) { lastCull = cfg.frustumCull; lastMode = -1; }
    if (g_mode != lastMode) {      // new mode: drop the partial window so modes never mix
        lastMode = g_mode; ft.clear(); winStart = now; dipFrames = 0; g_tRun = 0; g_dipAll = g_dipOurs = g_dipProp = 0; g_instDrawn = g_instProp = 0; g_gpuMs = 0; g_gpuFrames = 0;
        InterlockedExchange(&g_nUpd, 0); InterlockedExchange64(&g_tGameList, 0); InterlockedExchange64(&g_tPacket, 0); InterlockedExchange64(&g_tCand, 0); InterlockedExchange(&g_nCand, 0); InterlockedExchange(&g_nEnt, 0);
    }
    if (last) ft.push_back((float)Ms(now - last));
    last = now; if (!winStart) winStart = now;
    dipFrames++;
    if (!g_freqQ) { if (SUCCEEDED(g_dev->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &g_freqQ))) g_freqQ->Issue(D3DISSUE_END); }
    else if (!g_gpuFreq) { UINT64 f = 0; if (g_freqQ->GetData(&f, sizeof f, 0) == S_OK) g_gpuFreq = f; }
    GpuSlot& rs = g_gs[(g_renderFrame + 1) & 3];      // the slot the next frame reuses (written 3 frames ago)
    if (rs.n >= 2 && g_gpuFreq) {
        UINT64 acc = 0; bool ok = true;
        for (int i = 0; i + 1 < rs.n && ok; i += 2) { UINT64 a = 0, b = 0; ok = rs.q[i]->GetData(&a, sizeof a, 0) == S_OK && rs.q[i + 1]->GetData(&b, sizeof b, 0) == S_OK; if (ok && b > a) acc += b - a; }
        if (ok) { g_gpuMs += acc * 1000.0 / (double)g_gpuFreq; g_gpuFrames++; }
    }
    rs.n = 0;
    if (Ms(now - winStart) < 2000.0 || ft.size() < 10) return;
    std::vector<float> v = ft; std::sort(v.begin(), v.end());
    double sum = 0; for (float x : v) sum += x;
    double avg = sum / v.size(), p99 = v[(size_t)(v.size() * 0.99)], mx = v.back();
    LONG nU = InterlockedExchange(&g_nUpd, 0); if (!nU) nU = 1;
    double tl = Ms(InterlockedExchange64(&g_tGameList, 0)) / nU, tp = Ms(InterlockedExchange64(&g_tPacket, 0)) / nU, tc = Ms(InterlockedExchange64(&g_tCand, 0)) / nU;
    LONG nc = InterlockedExchange(&g_nCand, 0), ne = InterlockedExchange(&g_nEnt, 0);
    double secs = Ms(now - winStart) / 1000.0; int nf = dipFrames;
    Log("[perf] %s cull=%d | frames=%d fps=%.1f frametime avg=%.2f p99=%.2f max=%.2f ms | render: instanced plants+props cpu=%.3f ms gpu=%s%.3f ms, draws/frame=%.0f (instanced %.1f of which props %.1f; %.0f instances, props %.0f) | update: game render list=%.3f ms, instance packet=%.3f ms, candidates=%.3f ms (%.0f/s, %.0f new game entities/s)",
        kModeName[g_mode], cfg.frustumCull, nf, v.size() / (sum / 1000.0), avg, p99, mx, Ms(g_tRun) / nf, g_gpuFrames ? "" : "n/a ", g_gpuFrames ? g_gpuMs / g_gpuFrames : 0.0, (double)g_dipAll / nf, (double)g_dipOurs / nf, (double)g_dipProp / nf, (double)g_instDrawn / nf, (double)g_instProp / nf, tl, tp, tc, nc / secs, ne / secs);
    ft.clear(); winStart = now; dipFrames = 0; g_tRun = 0; g_dipAll = g_dipOurs = g_dipProp = 0; g_instDrawn = g_instProp = 0; g_gpuMs = 0; g_gpuFrames = 0;
}

static void __fastcall hEntDraw(void* dc)
{
    const uint8_t* b = (const uint8_t*)dc;
    {   // b33 of fully visible real vegetation commands (b32 is the entity's fade alpha and is never copied)
        unsigned model = *(uint16_t*)(b + 0x30);
        if (model < kMaxModels && g_vegSeen[model] && b[0x32] == 255) {
            static uint8_t ring[64]; static unsigned rn = 0;
            ring[rn++ & 63] = b[0x33];
            if (rn >= 64 && (rn & 63) == 0) {
                int cnt[256] = {0}; int bi = g_ambB33;
                for (unsigned i = 0; i < 64; i++) cnt[ring[i]]++;
                for (int k = 0; k < 256; k++) if (cnt[k] > cnt[bi]) bi = k;
                if (cnt[bi] >= 40) g_ambB33 = (uint8_t)bi;   // clear majority only: no flicker between values
            }
        }
    }
    oEntDraw(dc);
    if (g_inRun || !g_curPacket || g_mode != 0) return;
    // Draw all grass at the first real entity command of the deferred G-buffer pass. The end-of-list marker is too
    // late: by then the depth used by lighting / upscalers is already final, and grass drawn there looks smeared and
    // translucent (that happened whenever the camera looked down and few entities were on screen).
    if ((g_ranMask & 0x9u) == 0x9u) return;
    if (!EnsureDevice()) return;
    IDirect3DSurface9* rt1 = nullptr; g_dev->GetRenderTarget(1, &rt1);
    if (!rt1) return;                       // not the deferred G-buffer pass
    rt1->Release();
    static const int order[2] = { 0, 3 };
    for (int k = 0; k < 2; k++) {
        int B = order[k]; if (g_ranMask & (1u << B)) continue;
        g_ranMask |= (1u << B);
        TimedRun(g_curPacket, B);
    }
}

static void __fastcall CbDraw(CbDc* dc, void*)
{
    if (dc->kind == 2) {
        // fallback: buckets that had no entity command of their own this frame still need their instances drawn
        if (g_curPacket && cfg.enabled && g_mode == 0 && !g_inRun && EnsureDevice()) {
            IDirect3DSurface9* rt1 = nullptr; g_dev->GetRenderTarget(1, &rt1);
            if (!rt1) g_fbSkip++;
            if (rt1) {
                rt1->Release();
                static const int fb[2] = { 0, 3 };
                for (int k = 0; k < 2; k++) if (!(g_ranMask & (1u << fb[k]))) { g_ranMask |= (1u << fb[k]); TimedRun(g_curPacket, fb[k]); g_fbRuns++; }
            }
        }
        // evaluate the previous frame: confirmed models that never drew are counted as failures
        if (g_curPacket && (g_ranMask != 0)) {
            int last = -1;
            for (const Group& g : g_curPacket->groups) {
                int m = g.model & (kMaxModels - 1); if (m == last) continue;      // another fade level of the same model
                last = m;
                if (g_mstate[m] == 1) { if (g_frameDraws[m] > 0) g_mtries[m] = 0; else if (++g_mtries[m] > 600) { g_mstate[m] = 0; g_mtries[m] = 0; Log("model %d: lost (no draws for 600 frames) -> back to probing", m); } }
            }
        }
        if (cfg.debug && g_curPacket) {      // frames that had instanced plants to draw but drew nothing
            bool have = false; long total = 0;
            for (const Group& g : g_curPacket->groups) if (g_mstate[g.model & (kMaxModels - 1)] == 1 && g.count > 0) { have = true; total += g_frameDraws[g.model & (kMaxModels - 1)]; }
            static DWORD lastMiss = 0; static int missCount = 0; DWORD now = GetTickCount();
            if (have && total == 0) { missCount++; if (now - lastMiss > 700 && missCount < 400) { lastMiss = now; const float* c = (const float*)A(G.CamPos); const float* r = (const float*)A(G.CamRows());
                Log("[no-draw frame] attempts=%ld anyDip=%ld failed=%ld uploadFail=%ld groups=%zu inst=%zu ranMask=%02x cam=%.1f,%.1f,%.1f r0=%.2f,%.2f,%.2f r1=%.2f,%.2f,%.2f r2=%.2f,%.2f,%.2f missFrames=%d", g_dbgAttempts, g_dbgAnyDip, g_dbgFailed, g_dbgUploadFail, g_curPacket->groups.size(), g_curPacket->data.size() / 16, g_ranMask, c[0], c[1], c[2], r[0], r[1], r[2], r[4], r[5], r[6], r[8], r[9], r[10], missCount); } }
        }
        if (cfg.debug) { g_dbgAttempts = g_dbgAnyDip = g_dbgFailed = g_dbgUploadFail = 0; long t = 0; for (int i = 0; i < kMaxModels; i++) t += g_frameDraws[i]; g_lastDraws = t; if (t > 0) g_lastDrawFrames++; }
        if (cfg.profile && EnsureDevice()) PerfFrame();
        for (int i = 0; i < kMaxModels; i++) if (g_frameDraws[i] > 0) g_totalDraws[i] += g_frameDraws[i];
        memset(g_frameDraws, 0, sizeof g_frameDraws);
        g_ranMask = 0; g_curPacket = dc->pk; g_renderFrame++;
    }
}

typedef void(__fastcall* GBuild_t)(void*);
static GBuild_t oGBuild;
static DWORD WINAPI BeepThread(LPVOID p) { int n = (int)(intptr_t)p; for (int i = 0; i < n; i++) { Beep(n == 2 ? 520 : 900, 110); Sleep(70); } return 0; }
static DWORD WINAPI ToneThread(LPVOID p) { Beep((DWORD)(intptr_t)p, 150); return 0; }
static bool GameIsForeground() { DWORD pid = 0; GetWindowThreadProcessId(GetForegroundWindow(), &pid); return pid == GetCurrentProcessId(); }
// true once per key press, only while the game window has the focus
static bool KeyPressed(int vk, bool& wasDown)
{
    const bool d = (GetAsyncKeyState(vk) & 0x8000) != 0;
    const bool hit = d && !wasDown && GameIsForeground();
    wasDown = d;
    return hit;
}
static void PollHotkeys()
{
    if (cfg.toggleKey) {      // hotkey: MOD -> VANILLA -> NO-INSTANCING -> MOD (1/2/3 beeps)
        static bool down = false;
        if (KeyPressed(cfg.toggleKey, down)) g_modeReq = (g_mode + 1) % 3;
    }
    if (cfg.cullKey) {        // hotkey: view-cone culling on/off (high beep = on, low beep = off)
        static bool down = false;
        if (KeyPressed(cfg.cullKey, down)) { cfg.frustumCull = !cfg.frustumCull; Log("[cull] %s", cfg.frustumCull ? "on" : "off"); HANDLE h = CreateThread(NULL, 0, ToneThread, (LPVOID)(intptr_t)(cfg.frustumCull ? 1200 : 400), 0, NULL); if (h) CloseHandle(h); }
    }
}
static void EvictFarCovers()
{
    if (cfg.grassMaterialFix) {      // forget cover polygons far from the camera (the polygon scan hands them over again when they come back)
        static DWORD lastEv = 0; DWORD now = GetTickCount();
        if (now - lastEv > 2000) {
            lastEv = now; const float* cam = (const float*)A(G.CamPos); std::vector<uint64_t> drop;
            std::lock_guard<std::mutex> l(g_instMx);
            for (auto& kv : g_poly) { float cx = (kv.second.x0 + kv.second.x1 + 1) * 0.5f * kCell, cy = (kv.second.y0 + kv.second.y1 + 1) * 0.5f * kCell; if (fabsf(cx - cam[0]) > g_coverRange + 40.f || fabsf(cy - cam[1]) > g_coverRange + 40.f) drop.push_back(kv.first); }
            for (uint64_t k : drop) PolyRemove(k);
            for (auto& kv : g_geom) if (kv.second.inj && !kv.second.ents.empty()) g_releaseQ.insert(kv.first);      // re-check game objects of grass triangles now and then
            static DWORD lastLog = 0; if (cfg.debug && now - lastLog > 30000) { lastLog = now; Log("[cover] %zu cover polygons kept (range %.0f m)", g_poly.size(), (float)g_coverRange); }
        }
    }
}
// Once per second, for each model that is not loaded: the triangle with its nearest plant is made again, now with game objects.
static void AskForNearModels()
{
    static DWORD last = 0; const DWORD now = GetTickCount();
    if (now - last < 1000) return;
    last = now;
    const float* cam = (const float*)A(G.CamPos);
    std::unordered_map<int, std::pair<float, uintptr_t>> nearest;
    std::lock_guard<std::mutex> l(g_instMx);
    for (const auto& t : g_byTri) for (const Inst& in : t.second.v) {
        if (g_mstate[in.model] == 2 || !NearCamera(in.pos)) continue;
        const float x = in.pos[0] - cam[0], y = in.pos[1] - cam[1], d = x * x + y * y;
        auto n = nearest.find(in.model);
        if (n == nearest.end()) nearest[in.model] = { d, t.first };
        else if (d < n->second.first) n->second = { d, t.first };
    }
    for (const auto& n : nearest) {
        uint8_t& wait = g_askWait[n.first];
        if (ModelResident(n.first)) wait = 0;
        else if (wait >= kAskWait || ++wait >= kAskWait) g_releaseQ.insert(n.second.second);
    }
}
static void RegenerateCoveredTriangles()
{
    if (cfg.grassMaterialFix && g_mode != 1) {      // regenerate queued triangles the way the game's scan releases one: release it, then free its slot
        std::vector<std::pair<uintptr_t, std::pair<uintptr_t, uint32_t>>> todo;
        { std::lock_guard<std::mutex> l(g_instMx);
          const TriArray arr;
          for (auto it = g_releaseQ.begin(); it != g_releaseQ.end();) {
              if (todo.size() >= 64) break;      // the rest waits for the next frame
              const uintptr_t t = *it; it = g_releaseQ.erase(it);
              auto g = g_geom.find(t); if (g == g_geom.end() || !g->second.rec || !arr.Spawned(t)) continue;
              auto td = g_byTri.find(t);
              bool cov = td != g_byTri.end() && (HoldsFailedModel(td->second) || HoldsUnloadedModel(td->second)); const auto& e = g->second.ents; for (size_t k = 0; k + 2 < e.size() && !cov; k += 3) cov = CoveredAt(t, &e[k]);
              if (!cov) continue;      // its game objects stand in the open: keep it
              if (IsBadReadPtr((const void*)(g->second.rec + 0x50), 4)) continue;
              const uintptr_t slots = *(const uintptr_t*)(g->second.rec + 0x50); if (!slots || IsBadReadPtr((const void*)(slots + g->second.slot * 2), 2)) continue;
              if (*(const uint16_t*)(slots + g->second.slot * 2) != (uint16_t)((t - arr.base) / 0x60 + 1)) continue;      // the slot must still own this triangle
              todo.push_back({ t, { slots, g->second.slot } });
          }
        }
        if (!todo.empty()) DBG("[cover] regenerating %zu triangles (game objects under a surface, or a model that cannot be instanced)", todo.size());
        for (auto& e : todo) { ((void(__fastcall*)(void*))A(G.TriRelease))((void*)e.first); *(uint16_t*)(e.second.first + e.second.second * 2) = 0; }
    }
}
static void RegenerateAllPlants()
{
    ((void(__cdecl*)())A(G.ResetAll))();      // release every plant triangle (as the game does on teleports): everything regenerates
    ForgetAllTriangles();
}
static void ApplyModeRequest()
{
    if (g_modeReq != g_mode) {
        g_mode = g_modeReq;
        RegenerateAllPlants();
        Log("[mode] %s", kModeName[g_mode]);
        HANDLE h = CreateThread(NULL, 0, BeepThread, (LPVOID)(intptr_t)(g_mode + 1), 0, NULL); if (h) CloseHandle(h);
    }
}
// RadiusMultiplier: widen the radius in which the game generates plants (and its removal radius)
static void ApplyRadiusMultiplier()
{
    if (cfg.radiusMul != 1.f) {
        float* mgr = (float*)A(G.PlantMgr);
        float detail = *(float*)A(G.DetailDist);
        float R = (detail * 0.5f + 20.f) * (g_mode == 1 ? 1.f : cfg.radiusMul);
        mgr[5] = R; mgr[7] = R + 40.f; mgr[8] = R * R;
    }
}
static void LogDebugStats(const Packet& pk, LONG f)
{
    if (cfg.debug && g_logFrames < 3 && !pk.groups.empty()) { Log("frame %ld: %zu groups, %zu instances (cand=%ld suppressed=%ld)", f, pk.groups.size(), pk.data.size() / 16, g_candCount, g_candSuppressed); g_logFrames++; }
    if (cfg.debug) {
        static DWORD last = 0; DWORD now = GetTickCount();
        if (now - last > 2000) {
            last = now; size_t tris; { std::lock_guard<std::mutex> l(g_instMx); tris = g_byTri.size(); }
            const float* cam = (const float*)A(G.CamPos);
            const float* rr = (const float*)A(G.CamRows());
            Log("[stat] amb=%u cam=%.0f,%.0f,%.0f pitchZ=%.2f tris=%zu groups=%zu inst=%zu | cand=%ld supp=%ld | fallbackRuns=%ld lastFrameDraws=%ld framesWithDraws=%ld/%ld", (unsigned)g_ambB33, cam[0], cam[1], cam[2], rr[6], tris, pk.groups.size(), pk.data.size() / 16, g_candCount, g_candSuppressed, g_fbRuns, (long)g_lastDraws, (long)g_lastDrawFrames, (long)g_renderFrame);
            { std::string gs; char t[64]; for (const Group& g : pk.groups) { sprintf(t, " %d:%d/%d f=%.2f", g.model, g.count, g_preCnt[g.model], g.count ? g_fSum[g.model] / g.count : 0.f); gs += t; } Log("[groups]%s", gs.c_str()); }
        }
    }
}
static void RetryFailedModels()
{
    {   // models that failed their instancing probe are retried every ~30 s of rendering
        static DWORD lastRetry = 0; DWORD now = GetTickCount();
        if (now - lastRetry > 500) { lastRetry = now; for (int m = 0; m < kMaxModels; m++) if (g_mstate[m] == 2 && (LONG)g_renderFrame - g_failFrame[m] > 1800) { g_mstate[m] = 0; g_mtries[m] = 0; } }
    }
}
// ---------------------------------------------------------------- test route (TestRoute=, for tests/smoke-test.ps1)
// Walks the player through the points of a route file, holds a fixed time of day and weather, turns the camera and saves a
// screenshot of each view. It drives the game through its script commands (natives): the game registers each one as
// "push handler; push hash; call register", the same in every supported version, so a pattern finds the handlers.
struct NativeCtx { void* ret; int argc; const uint32_t* args; };
typedef void(__cdecl* NativeFn)(NativeCtx*);
static struct {
    NativeFn getPlayerId, toPlayerIndex, getPlayerChar, isPlaying, screenFadedIn, setCoords, setHeading, getCoords, getHeading, freeze, visible,
             setControl, invincible, maxWanted, clearWanted, loadScene, requestCollision, clearArea, forceTime, forceWeather, forceWind,
             carDensity, pedDensity, hud, radar, clearHelp, createCam, camPropagate, camActive, scriptedCams, camPos, camRot;
} N;
static void __cdecl hIsPlaying(NativeCtx*);
static bool ResolveNatives()
{
    const struct { NativeFn* fn; uint32_t hash; } list[] = {      // hashes as the game's scripts use them
        { &N.getPlayerId, 0x62E319C6 }, { &N.toPlayerIndex, 0x5996315E }, { &N.getPlayerChar, 0x511454A9 }, { &N.isPlaying, 0x08274BA4 },
        { &N.screenFadedIn, 0x5E0713B2 }, { &N.setCoords, 0x57C758F0 }, { &N.setHeading, 0x46B5523B }, { &N.getCoords, 0x2B5C06E6 },
        { &N.getHeading, 0x057A3AC7 }, { &N.freeze, 0x20266A86 }, { &N.visible, 0x04CF0105 }, { &N.setControl, 0x1A6203EA }, { &N.invincible, 0x7E9E02E1 },
        { &N.maxWanted, 0x5D622498 }, { &N.clearWanted, 0x205622AC }, { &N.loadScene, 0x39F62BFB }, { &N.requestCollision, 0x12ED0BC9 },
        { &N.clearArea, 0x27722942 }, { &N.forceTime, 0x0B9B5070 }, { &N.forceWeather, 0x63737D31 }, { &N.forceWind, 0x310E75C9 },
        { &N.carDensity, 0x0AA73A12 }, { &N.pedDensity, 0x540F2DF7 }, { &N.hud, 0x52632919 }, { &N.radar, 0x17920FA7 },
        { &N.clearHelp, 0x07244253 }, { &N.createCam, 0x694A0DC1 }, { &N.camPropagate, 0x44414E60 }, { &N.camActive, 0x43E42686 }, { &N.scriptedCams, 0x3EBE11B9 },
        { &N.camPos, 0x152F6314 }, { &N.camRot, 0x746744D1 },
    };
    bool ok = true; NativeFn* regIsPlaying = nullptr;
    for (const auto& e : list) {
        char pat[48]; const uint32_t h = e.hash;
        snprintf(pat, sizeof pat, "68 ? ? ? ? 68 %02X %02X %02X %02X E8", h & 0xFF, (h >> 8) & 0xFF, (h >> 16) & 0xFF, h >> 24);
        std::vector<uintptr_t> hit = ScanModule(pat, 2);
        if (hit.size() != 1) { Log("[test] script command %08x %s", h, hit.empty() ? "not found" : "ambiguous"); ok = false; continue; }
        *e.fn = *(NativeFn*)(hit[0] + 1);
        if (e.fn == &N.isPlaying) regIsPlaying = (NativeFn*)(hit[0] + 1);
    }
    // the route runs inside IS_PLAYER_PLAYING, which the game's scripts call all the time: commands that remove or stream objects are
    // only safe while scripts run (from the render list build they crash the render thread). The game has not registered it yet.
    DWORD old; if (!ok || !VirtualProtect(regIsPlaying, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    *regIsPlaying = &hIsPlaying; VirtualProtect(regIsPlaying, 4, old, &old);
    return true;
}
static uint32_t NativeArg(float v) { uint32_t u; memcpy(&u, &v, 4); return u; }
template <class T> static uint32_t NativeArg(T v) { return (uint32_t)(uintptr_t)v; }      // int, bool, pointer
template <class... T> static uint32_t Native(NativeFn fn, T... a)
{
    uint32_t args[sizeof...(T) + 1] = { NativeArg(a)... }, ret = 0;
    NativeCtx c = { &ret, (int)sizeof...(T), args };
    fn(&c);
    return ret;
}

struct RoutePoint { std::string name; float x, y, z, heading; };
static std::vector<RoutePoint> g_route;
static std::string g_shotDir;
static void LoadRoute()
{
    g_route.clear();
    FILE* f = fopen(g_routePath.c_str(), "r"); if (!f) { Log("[test] route %s not found", g_routePath.c_str()); return; }
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char name[64]; RoutePoint p;
        if (line[0] == '#' || sscanf(line, "%63s %f %f %f %f", name, &p.x, &p.y, &p.z, &p.heading) != 5) continue;
        p.name = name; g_route.push_back(p);
    }
    fclose(f);
    Log("[test] route %s: %zu points", g_routePath.c_str(), g_route.size());
}

// screenshots: the update thread asks, the render thread copies the back buffer at Present, a worker writes the file
static std::string g_shotFile;
static volatile LONG g_shotState = 0;      // 0 idle, 1 requested, 2 taken
struct ShotJob { std::string path; std::vector<uint8_t> bgr; UINT w, h; };
static DWORD WINAPI WriteShot(LPVOID p)
{
    ShotJob* j = (ShotJob*)p;
    const UINT row = (j->w * 3 + 3) & ~3u;
    BITMAPFILEHEADER fh = {}; BITMAPINFOHEADER ih = {};
    fh.bfType = 0x4D42; fh.bfOffBits = sizeof fh + sizeof ih; fh.bfSize = fh.bfOffBits + row * j->h;
    ih.biSize = sizeof ih; ih.biWidth = j->w; ih.biHeight = -(LONG)j->h; ih.biPlanes = 1; ih.biBitCount = 24;      // top-down rows
    if (FILE* f = fopen(j->path.c_str(), "wb")) {
        fwrite(&fh, sizeof fh, 1, f); fwrite(&ih, sizeof ih, 1, f);
        const uint8_t pad[3] = {};
        for (UINT y = 0; y < j->h; y++) { fwrite(&j->bgr[y * j->w * 3], 1, j->w * 3, f); fwrite(pad, 1, row - j->w * 3, f); }
        fclose(f);
    }
    delete j;
    return 0;
}
static void CaptureBackBuffer(IDirect3DDevice9* d)      // half size (2x2 average), 24-bit BMP
{
    IDirect3DSurface9 *bb = nullptr, *sys = nullptr; D3DSURFACE_DESC ds = {}; D3DLOCKED_RECT lr = {};
    if (FAILED(d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb)) || !bb) { Log("[test] no back buffer"); return; }
    bb->GetDesc(&ds);
    if (ds.Format != D3DFMT_X8R8G8B8 && ds.Format != D3DFMT_A8R8G8B8) Log("[test] back buffer format %d is not supported for screenshots", (int)ds.Format);
    else if (SUCCEEDED(d->CreateOffscreenPlainSurface(ds.Width, ds.Height, ds.Format, D3DPOOL_SYSTEMMEM, &sys, nullptr)) &&
             SUCCEEDED(d->GetRenderTargetData(bb, sys)) && SUCCEEDED(sys->LockRect(&lr, nullptr, D3DLOCK_READONLY))) {
        ShotJob* j = new ShotJob{ g_shotFile, {}, ds.Width / 2, ds.Height / 2 };
        j->bgr.resize((size_t)j->w * j->h * 3);
        for (UINT y = 0; y < j->h; y++) {
            const uint8_t* r0 = (const uint8_t*)lr.pBits + (size_t)(2 * y) * lr.Pitch; const uint8_t* r1 = r0 + lr.Pitch;
            uint8_t* o = &j->bgr[(size_t)y * j->w * 3];
            for (UINT x = 0; x < j->w; x++, o += 3)
                for (int c = 0; c < 3; c++) o[c] = (uint8_t)((r0[8 * x + c] + r0[8 * x + 4 + c] + r1[8 * x + c] + r1[8 * x + 4 + c] + 2) / 4);
        }
        sys->UnlockRect();
        HANDLE h = CreateThread(NULL, 0, WriteShot, j, 0, NULL); if (h) CloseHandle(h); else delete j;
    }
    else Log("[test] could not read the back buffer");
    if (sys) sys->Release();
    bb->Release();
}
// The scene that ends with the back buffer as render target has the whole image. Not in Present: the Steam overlay takes a hook there as the
// original function when FusionFix asks for the swap chain, and the two call each other forever.
static HRESULT STDMETHODCALLTYPE hEndScene(IDirect3DDevice9* d)
{
    const HRESULT hr = ((HRESULT(STDMETHODCALLTYPE*)(IDirect3DDevice9*))g_vtblOrig[42])(d);
    if (g_shotState != 1) return hr;
    IDirect3DSurface9 *rt = nullptr, *bb = nullptr;
    d->GetRenderTarget(0, &rt); d->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    if (rt && rt == bb) { CaptureBackBuffer(d); InterlockedExchange(&g_shotState, 2); }
    if (rt) rt->Release();
    if (bb) bb->Release();
    return hr;
}

static volatile LONG g_lastInst = 0, g_lastStored = 0;      // plants in the last frame packet: those of models ready to draw, and all
// The route, one step per frame.
static void TestTick()
{
    static bool setup = false; static uint32_t cam = 0; static size_t point = 0; static int view = -1, frames = 0;
    static DWORD stepAt = 0, playingSince = 0;
    static const float kViews[5][2] = { { 0, 0 }, { 90, 0 }, { 180, 0 }, { 270, 0 }, { 0, -50 } };      // camera heading from the player's, pitch (degrees)
    const DWORD now = GetTickCount();
    static DWORD firstFrame = 0; if (!firstFrame) firstFrame = now;
    if (now - firstFrame < 10000) return;      // the player commands read the player's data without checking it exists: wait until the world has been drawn for a while
    const uint32_t player = Native(N.toPlayerIndex, Native(N.getPlayerId));
    uint32_t ped = 0; Native(N.getPlayerChar, player, &ped);

    if (cfg.testRecordKey) {      // record the player's spot as a route point
        static bool down = false;
        if (KeyPressed(cfg.testRecordKey, down)) {
            float x = 0, y = 0, z = 0, h = 0; Native(N.getCoords, ped, &x, &y, &z); Native(N.getHeading, ped, &h);
            if (FILE* f = fopen(g_routePath.c_str(), "a")) { fprintf(f, "point%zu %.2f %.2f %.2f %.1f\n", g_route.size() + 1, x, y, z, h); fclose(f); }
            g_route.push_back({ "point", x, y, z, h });
            Log("[test] recorded %.2f %.2f %.2f heading %.1f", x, y, z, h);
            HANDLE th = CreateThread(NULL, 0, ToneThread, (LPVOID)(intptr_t)1000, 0, NULL); if (th) CloseHandle(th);
        }
    }
    if (!cfg.testRun || point > g_route.size()) return;
    if (!Native(N.isPlaying, player) || !Native(N.screenFadedIn)) { playingSince = 0; return; }
    if (!playingSince) playingSince = now;
    if (now - playingSince < 5000) return;      // let the loaded save settle
    if (!setup) {
        setup = true; Log("[test] start: %zu points, hour %d, weather %d", g_route.size(), cfg.testHour, cfg.testWeather);
        CreateDirectoryA(g_shotDir.c_str(), nullptr);
        Native(N.createCam, 14, &cam); Native(N.camPropagate, cam, true); Native(N.camActive, cam, true); Native(N.scriptedCams, true, true);      // 14 = scripted camera
    }
    Native(N.forceTime, cfg.testHour, 0); Native(N.forceWeather, cfg.testWeather); Native(N.forceWind, 0.f);      // every frame: scripts may change them
    Native(N.carDensity, 0.f); Native(N.pedDensity, 0.f); Native(N.hud, false); Native(N.radar, false); Native(N.visible, ped, false);
    Native(N.setControl, player, false); Native(N.invincible, player, true); Native(N.maxWanted, 0); Native(N.clearWanted, player); Native(N.clearHelp);
    if (point == g_route.size()) { Log("[test] done"); point++; return; }

    const RoutePoint& p = g_route[point];
    auto waited = [&](DWORD ms) { return now - stepAt >= ms && frames >= 30; };      // frames too: the game can freeze for seconds while it loads
    frames++;
    if (view < 0) {      // arrive at the point
        if (!stepAt) {
            Native(N.freeze, ped, false); Native(N.clearArea, p.x, p.y, p.z, 80.f, true); Native(N.requestCollision, p.x, p.y, p.z);
            Native(N.setCoords, ped, p.x, p.y, p.z); Native(N.setHeading, ped, p.heading); Native(N.loadScene, p.x, p.y, p.z);
            Native(N.freeze, ped, true);
            stepAt = GetTickCount(); frames = 0; Log("[test] at %s (%.1f %.1f %.1f)", p.name.c_str(), p.x, p.y, p.z);      // loading the scene took a while
            return;
        }
        Native(N.camPos, cam, p.x, p.y, p.z + 1.8f); Native(N.camRot, cam, kViews[0][1], 0.f, p.heading + kViews[0][0]);      // above the player's head: another mod may keep the player visible
        if (!waited((DWORD)(cfg.testSettle * 1000))) return;
        view = 0; stepAt = now; frames = 0;
    }
    Native(N.camRot, cam, kViews[view][1], 0.f, p.heading + kViews[view][0]);
    if (g_shotState == 0 && waited(1500) && (g_lastInst >= g_lastStored / 20 * 19 || waited(20000))) {      // the models of the plants may still be streaming in
        char file[MAX_PATH]; snprintf(file, sizeof file, "%s\\%s_%d.bmp", g_shotDir.c_str(), p.name.c_str(), view);
        g_shotFile = file; InterlockedExchange(&g_shotState, 1);
    }
    if (g_shotState == 2) {
        Log("[test] shot %s view %d instances=%ld of %ld", p.name.c_str(), view, (long)g_lastInst, (long)g_lastStored);
        InterlockedExchange(&g_shotState, 0); stepAt = now; frames = 0;
        if (++view == 5) { view = -1; stepAt = 0; point++; }
    }
}

static void __cdecl hIsPlaying(NativeCtx* c)
{
    static LONG frame = 0;
    if (g_frameNo != frame) { frame = g_frameNo; TestTick(); }
    N.isPlaying(c);
}

static void __fastcall hGBuild(void* self)
{
    PollHotkeys();
    EvictFarCovers();
    AskForNearModels();
    RegenerateCoveredTriangles();
    ApplyModeRequest();
    LONGLONG t0 = cfg.profile ? Qpc() : 0;
    oGBuild(self);
    LONGLONG t1 = cfg.profile ? Qpc() : 0;
    static bool inited = false;
    if (!inited) { inited = true; g_cbVt[0] = (void*)&CbDtor; g_cbVt[1] = (void*)&CbDraw; g_cbVt[2] = (void*)&CbSize; }
    LONG f = InterlockedIncrement(&g_frameNo);
    ApplyRadiusMultiplier();
    Packet& pk = g_packets[f & 3];
    BuildPacket(pk);
    if (cfg.testRun) {
        LONG ready = 0; for (const Group& g : pk.groups) if (g_mstate[g.model] == 1 && ModelResident(g.model)) ready += g.count;
        g_lastInst = ready; g_lastStored = (LONG)(pk.data.size() / 16);
    }
    if (cfg.profile) { LONGLONG t2 = Qpc(); InterlockedExchangeAdd64(&g_tGameList, t1 - t0); InterlockedExchangeAdd64(&g_tPacket, t2 - t1); InterlockedIncrement(&g_nUpd); }
    LogDebugStats(pk, f);
    RetryFailedModels();
    HoldModels(g_packets[(f - 1) & 3]); HoldModels(pk);      // this frame draws the previous packet; the new one becomes current at its end
    AppendMarker(&pk);
}

// ---------------------------------------------------------------- init
// ===================== material / procedural-tag diagnostics (and, later, grass-material enabling) =====================
typedef uint32_t(__attribute__((thiscall)) * BoundFn1)(void*, uint32_t);
static std::vector<std::string> g_matNames;
static void LoadMaterialNames(const std::string& path)
{
    FILE* f = fopen(path.c_str(), "r"); if (!f) { Log("materials.dat not found"); return; }
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char* p = line; while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\r' || *p == '\n' || !*p) continue;
        char name[96]; if (sscanf(p, "%95s", name) != 1) continue;
        if (isdigit((unsigned char)name[0]) || name[0] == '-') continue;      // version line
        g_matNames.push_back(name);
    }
    fclose(f); Log("materials.dat: %zu materials", g_matNames.size());
}
// ---------------------------------------------------------------- grass-material enabling
// The game bakes a "procedural tag" into every collision polygon.  On PC the tag of almost all grass materials was left empty,
// so lawns, medians and parks generate no plants.  We give such polygons a vegetation tag (set per material in the INI).
static std::string g_matTagName[256]; static int g_matTagNum[256];
static volatile LONG g_flagTag[256][256];       // flagged polys: material -> tag histogram (fallback when the INI gives no tag)
static int GrassTagFor(int mat)
{
    if (g_matTagNum[mat] > 0) return g_matTagNum[mat];
    if (!g_matTagName[mat].empty()) { auto it = g_tagNum.find(g_matTagName[mat]); if (it != g_tagNum.end()) { g_matTagNum[mat] = it->second; return it->second; } return 0; }
    if (cfg.grassTag > 0) return cfg.grassTag;
    LONG best = 0; int bt = 0; for (int t = 1; t < 256; t++) if (g_flagTag[mat][t] > best) { best = g_flagTag[mat][t]; bt = t; }
    return best >= 20 ? bt : 0;
}
// ---------------------------------------------------------------- procedural dump (DumpProcedural=1)
// Writes ProperGrass.procedural.txt next to the plugin: every procedural.dat item the game loaded (tag, model, spacing, flags, size
// ranges), how often the game asked for it and whether it is instanced, plus the collision material -> plant tag pairs seen in play.
// Rewritten 20 s after the table is available and then every 60 s, so walk around different areas and open the last version.
static std::string g_dumpPath; static volatile LONG g_dumpBusy; static DWORD g_dumpNext;
static void WriteProceduralDump()
{
    FILE* f = fopen(g_dumpPath.c_str(), "w"); if (!f) return;
    uint32_t n = *(uint32_t*)A(G.ItemCount);
    fprintf(f, "# ProperGrass " PROPERGRASS_VERSION " procedural dump, game %s, uptime %lu s\n", G.name, (unsigned long)(GetTickCount() / 1000));
    fprintf(f, "# items in game table: %u, parsed from procedural.dat: %zu, table check: %d\n", n, g_items.size(), g_tableChecked);
    fprintf(f, "# columns: idx tagNum tag model(modelinfo index) name class spacing invDensity distGate2 align grid seed flags rot[min,max] scale[min,max] size[min,max] zoff[min,max] dyn(1 = the game ignores scale and size) resident state seen suppressed draws(total instanced draw calls since start)\n");
    fprintf(f, "# class: VEG = plant (instanced, DensityMultiplier/PlantScale apply); PROP = litter/rocks/etc. (instanced, InstanceProps=1); OTHER = left to the game (floating items)\n");
    fprintf(f, "# state: 0 = game entities/probing, 1 = instancing OK, 2 = cannot be instanced; - = not instanced\n\n");
    std::unordered_map<int, std::string> tagName; for (auto& kv : g_tagNum) tagName[kv.second] = kv.first;
    int veg = 0, prop = 0, other = 0; std::unordered_map<std::string, std::pair<int, int>> perTag;
    for (uint32_t i = 0; i < n && i < 256; i++) {
        const uint8_t* r = ItemRow(i); if (IsBadReadPtr(r, kItemStride)) break;
        bool known = i < g_items.size() && g_tableChecked == 1;
        const ItemInfo* it = known ? &g_items[i] : nullptr;
        int tagNum = *(const int*)r, model = *(const int*)(r + 4);
        const float* fl = (const float*)r;
        bool isVeg = it && it->veg; bool isInst = it && it->inst; if (isVeg) veg++; else if (isInst) prop++; else other++;
        std::string tg = it ? it->tag : (tagName.count(tagNum) ? tagName[tagNum] : "?");
        auto& pt = perTag[tg]; if (isInst) pt.first++; else pt.second++;
        bool inRange = model >= 0 && model < kMaxModels;
        fprintf(f, "%3u %3d %-34s %5d %-26s %-5s sp=%.2f inv=%.4f d2=%.0f al=%u grid=%u seed=%u fl=%u rot[%.2f,%.2f] scl[%.2f,%.2f] sz[%.2f,%.2f] zo[%.2f,%.2f] dyn=%d res=%d st=%c seen=%ld supp=%ld draws=%ld\n",
            i, tagNum, tg.c_str(), model, it ? it->name : "?", isVeg ? "VEG" : isInst ? "PROP" : "OTHER", fl[2], fl[3], fl[4], r[0x34], r[0x35], r[0x36], r[0x37],
            fl[5], fl[6], fl[7], fl[8], fl[9], fl[10], fl[11], fl[12], inRange && ModelIsDynamic(model) ? 1 : 0, inRange && ModelResident(model) ? 1 : 0,
            isInst && inRange ? '0' + g_mstate[model] : '-', (long)g_itemSeen[i & 255], (long)g_itemSupp[i & 255], isInst && inRange ? (long)g_totalDraws[model] : 0L);
    }
    fprintf(f, "\n# summary: %d VEG, %d PROP, %d OTHER items\n# per tag (VEG+PROP/OTHER):", veg, prop, other);
    for (auto& kv : perTag) fprintf(f, " %s=%d/%d", kv.first.c_str(), kv.second.first, kv.second.second);
    fprintf(f, "\n\n# collision material -> plant tag, as stored in the game's polygons (only materials seen so far)\n");
    for (int m = 0; m < 256; m++) {
        std::string row; long total = 0;
        for (int t = 1; t < 256; t++) if (g_flagTag[m][t] > 0) { char b[96]; const std::string& nm = tagName.count(t) ? tagName[t] : std::string("tag") + std::to_string(t); sprintf(b, " %s(%d)=%ld", nm.c_str(), t, (long)g_flagTag[m][t]); row += b; total += g_flagTag[m][t]; }
        if (!total && !g_grassMat[m]) continue;
        fprintf(f, "%3d %-26s%s%s\n", m, m < (int)g_matNames.size() ? g_matNames[m].c_str() : "?", g_grassMat[m] ? " [mod grass material]" : "", row.empty() ? " (no tag seen)" : row.c_str());
    }
    fclose(f);
}
static void MaybeDumpProcedural()
{
    if (g_tableChecked != 1 || g_dumpPath.empty()) return;
    DWORD now = GetTickCount();
    if (!g_dumpNext) { g_dumpNext = now + 20000; return; }
    if ((LONG)(now - g_dumpNext) < 0) return;
    if (InterlockedExchange(&g_dumpBusy, 1)) return;
    g_dumpNext = now + 60000;
    WriteProceduralDump();
    Log("procedural dump written: %s", g_dumpPath.c_str());
    InterlockedExchange(&g_dumpBusy, 0);
}

static inline void Words(void* bound, uint32_t poly, uint32_t* w)
{
    *w = 0;
    if (!bound || !*(uintptr_t*)bound) return;      // released collision object
    BoundFn1 f0 = *(BoundFn1*)(*(uintptr_t*)bound + 0xD4);
    BoundFn1 f1 = *(BoundFn1*)(*(uintptr_t*)bound + 0x5C);
    *w = f1(bound, f0(bound, poly));
}
// called from the patch inside the game's polygon scan (see the asm below); returns the "has procedural object" flag
extern "C" int __cdecl GrassPoly(void* bound, int poly, int b11, int b12, uintptr_t ebpv)
{
    uint32_t w; Words(bound, (uint32_t)poly, &w);
    int mat = w & 0xff, tag = (w >> 8) & 0xff;
    if (b11 || b12) { if (b12 && tag) InterlockedIncrement(&g_flagTag[mat][tag]); return b12; }
    if (cfg.grassMaterialFix && g_mode != 1 && !g_grassMat[mat]) { std::lock_guard<std::mutex> l(g_instMx); OfferCover((const uint8_t*)bound, *(const uint8_t* const*)(ebpv + 8), (uint32_t)poly); }      // untagged surface: a possible cover
    if (g_mode != 1 && tag == 0 && g_grassMat[mat] && GrassTagFor(mat)) return 1;
    return b12;
}
extern "C" uintptr_t g_caveRet;
uintptr_t g_caveRet;
asm(R"(
.text
.intel_syntax noprefix
.globl _grassCave
_grassCave:
    pushfd
    pushad
    movzx eax, al
    push ebp
    push eax
    movzx edx, byte ptr [esp+0x20+36+8]
    push edx
    push dword ptr [esp+0x5c+36+12]
    push dword ptr [esp+0x2c+36+16]
    call _GrassPoly
    add esp, 20
    mov byte ptr [esp+28], al
    popad
    popfd
    cmp byte ptr [esp+0x20], 0
    jmp dword ptr [_g_caveRet]
.att_syntax prefix
)");
extern "C" void grassCave();
static void InstallGrassCave()
{
    BYTE* t = (BYTE*)A(G.Cave);
    static const BYTE expect[5] = { 0x80, 0x7C, 0x24, 0x20, 0x00 };
    if (memcmp(t, expect, 5)) { Log("grass cave: unexpected bytes at %08x, not installed", (unsigned)G.Cave); return; }
    g_caveRet = A(G.Cave + 5);
    DWORD old; VirtualProtect(t, 5, PAGE_EXECUTE_READWRITE, &old);
    t[0] = 0xE9; *(int32_t*)(t + 1) = (int32_t)((uintptr_t)&grassCave - (uintptr_t)(t + 5));
    VirtualProtect(t, 5, old, &old); FlushInstructionCache(GetCurrentProcess(), t, 5);
}

// a collision object is only considered by the plant system if one of its materials carries a tag: let grass materials count too
typedef char(__fastcall* BoundGate_t)(void*, void*, void*);
static BoundGate_t oBoundGate;
static char __fastcall hBoundGate(void* self, void* edx, void* bound)
{
    if (!bound || !*(uintptr_t*)bound) return 0;      // a released collision object (zeroed memory, no vtable): the game's own check would crash on it
    char r = oBoundGate(self, edx, bound);
    if (r || g_mode == 1) return r;
    typedef int(__attribute__((thiscall)) * Cnt_t)(void*);
    BoundFn1 fcount = *(BoundFn1*)(*(uintptr_t*)bound + 0x54);
    int n = ((Cnt_t)fcount)(bound);
    BoundFn1 f1 = *(BoundFn1*)(*(uintptr_t*)bound + 0x5C);
    for (int i = 0; i < n; i++) { uint32_t w = f1(bound, (uint32_t)i); if (((w >> 8) & 0xff) == 0 && g_grassMat[w & 0xff]) return 1; }
    return 0;
}
// 1.0.8.0 only. When a collision object is attached to the plant system, the game builds two bits per polygon
// (2i: first plant category, 2i+1: second). The polygon scan later only looks at polygons with a bit set. Set bit 2i+1 for
// grass-material polygons that carry no tag, exactly what the code patch in the polygon scan does on 1.2.0.59.
typedef void*(__fastcall* BoundAttach_t)(void*, void*, void*);
static BoundAttach_t oBoundAttach;
static void* __fastcall hBoundAttach(void* self, void* edx, void* owner)
{
    void* r = oBoundAttach(self, edx, owner);
    if (g_mode == 1 || !r) return r;
    uint8_t* s = (uint8_t*)self;
    uintptr_t o = 0, t1 = 0, t2 = 0, bnd = 0, bitsP = 0, cnt = 0;
    if (!Rd((uintptr_t)s + 0x44, &o) || !o || !Rd(o + 0x38, &t1) || !t1 || !Rd(t1 + 4, &t2) || !t2 || !Rd(t2 + 0xC, &bnd) || !bnd) return r;
    if (!Rd((uintptr_t)s + 0x48, &bitsP) || !bitsP || !Rd(bnd + 0x33 * 4, &cnt)) return r;
    const int n = (int)cnt; if (n <= 0 || n > 20000) return r;
    const uint32_t bitWords = *(uint16_t*)(s + 0x4C); uint32_t* bits = (uint32_t*)bitsP;
    for (int i = 0; i < n; i++) {
        uint32_t wd; Words((void*)bnd, (uint32_t)i, &wd);       // polygon i of the bound -> its material word
        int mat = wd & 0xff, tag = (wd >> 8) & 0xff;
        // untagged grass material that gets a tag, or untagged surface that the scan hands to hTriBuild to keep as a possible cover
        if (tag == 0 && (!g_grassMat[mat] || GrassTagFor(mat))) { int bit = 2 * i + 1; if ((uint32_t)(bit >> 5) < bitWords) bits[bit >> 5] |= 1u << (bit & 31); }
    }
    return r;
}
// triangle creation: write the vegetation tag into the polygon's material word
typedef void(__fastcall* TriBuild_t)(void*, void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
static TriBuild_t oTriBuild;
static void __fastcall hTriBuild(void* mgr, void* edx, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7, uint32_t a8, uint32_t a9, uint32_t a10, uint32_t a11)
{
    int mat = a11 & 0xff;
    if (g_mode != 1 && !g_grassMat[mat]) {      // a non-grass surface (road, pavement): a possible cover, also when its own plant triangle is not live
        const uint8_t* bnd = (const uint8_t*)(uintptr_t)a3; const uintptr_t polys = bnd ? *(const uintptr_t*)(bnd + 0x8C) : 0;
        if (polys && a5 >= polys && (a5 - polys) % 32 == 0) { std::lock_guard<std::mutex> l(g_instMx); OfferCover(bnd, (const uint8_t*)(uintptr_t)a2, (uint32_t)((a5 - polys) / 32)); }
        if (G.v1080 && ((a11 >> 8) & 0xff) == 0) return;      // 1.0.8.0: an untagged surface flagged in hBoundAttach only to be seen here, never a plant triangle
    }
    bool inj = false;
    if (g_mode != 1 && ((a11 >> 8) & 0xff) == 0 && g_grassMat[mat]) { int t = GrassTagFor(mat); if (t) { a11 |= (uint32_t)t << 8; inj = true; } }
    t_injecting = inj; t_rec = a2; t_slot = a1;      // the triangle itself is created inside this call (hTriNew); a1 = slot, a2 = scan record
    oTriBuild(mgr, edx, a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11);
    t_injecting = false; t_rec = 0; t_slot = 0;      // triangles made elsewhere get no owner
}
// triangle created: remember its edges (an edge used by one grass triangle only borders another surface)
typedef float*(__fastcall* TriNew_t)(float*, void*, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
static TriNew_t oTriNew;
static float* __fastcall hTriNew(float* tri, void* edx, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4, uint32_t a5, uint32_t a6, uint32_t a7, uint32_t a8)
{
    float* r = oTriNew(tri, edx, a1, a2, a3, a4, a5, a6, a7, a8);
    if (r && cfg.grassMaterialFix) { std::lock_guard<std::mutex> l(g_instMx); GeomAdd((uintptr_t)tri, tri, t_injecting, a4, t_rec, t_slot); }
    if (r && g_grassMat[a4 & 0xff]) {
        TriEdges te; const float* v[3] = { tri, tri + 4, tri + 8 };
        uint64_t q[3]; for (int i = 0; i < 3; i++) q[i] = QPt(v[i][0], v[i][1]);
        for (int e = 0; e < 3; e++) { int a = e, b = (e + 1) % 3; te.key[e] = EdgeKey(q[a], q[b]); te.p[e][0] = v[a][0]; te.p[e][1] = v[a][1]; te.p[e][2] = v[b][0]; te.p[e][3] = v[b][1]; }
        std::lock_guard<std::mutex> l(g_instMx);
        EdgesRemove((uintptr_t)tri);
        for (int e = 0; e < 3; e++) g_edgeCnt[te.key[e]]++;
        g_triEdges[(uintptr_t)tri] = te;
    }
    return r;
}
static void InstallGrassHooks()
{
    memset(g_grassMat, 0, sizeof g_grassMat);
    const std::string& list = cfg.grassMaterials; size_t p = 0;      // "NAME[@TAG],NAME[@TAG],..."
    while (p <= list.size()) {
        size_t q = list.find(',', p); if (q == std::string::npos) q = list.size();
        std::string nm = list.substr(p, q - p); std::string tg; { size_t at = nm.find('@'); if (at != std::string::npos) { tg = nm.substr(at + 1); nm = nm.substr(0, at); } }
        auto trim = [](std::string& x) { while (!x.empty() && isspace((unsigned char)x.back())) x.pop_back(); while (!x.empty() && isspace((unsigned char)x[0])) x.erase(0, 1); };
        trim(nm); trim(tg);
        for (size_t i = 0; i < g_matNames.size() && i < 256; i++) if (!nm.empty() && !_stricmp(g_matNames[i].c_str(), nm.c_str())) {
            g_grassMat[i] = true; if (!tg.empty()) { if (isdigit((unsigned char)tg[0])) g_matTagNum[i] = atoi(tg.c_str()); else g_matTagName[i] = tg; }
            Log("grass material enabled: %s (id %zu) tag=%s", nm.c_str(), i, tg.empty() ? "auto" : tg.c_str());
        }
        p = q + 1;
    }
    auto prologueOk = [](uintptr_t va, uint8_t want) { BYTE b = *(BYTE*)A(va); return b == want || b == 0xE9; };      // E9: already detoured by another plugin, MakeHook chains
    if (!prologueOk(G.BoundGate, G.bgByte) || !prologueOk(G.TriBuild, G.tbByte)) { Log("grass hooks: unexpected prologue, not installed"); return; }
    if (cfg.grassMaterialFix) {      // give the listed grass materials a plant tag (off: leave the game's tags alone, e.g. when another mod fixes them)
        oBoundGate = (BoundGate_t)MakeHook(A(G.BoundGate), G.lenGate, (void*)&hBoundGate);
        oTriBuild = (TriBuild_t)MakeHook(A(G.TriBuild), G.lenBuild, (void*)&hTriBuild);
        if (G.v1080) {      // 1.0.8.0: the per-polygon "has plants" bits are built when a collision object is attached: add the grass polygons there
            if (prologueOk(G.BoundAttach, 0x8B)) oBoundAttach = (BoundAttach_t)MakeHook(A(G.BoundAttach), G.lenAttach, (void*)&hBoundAttach);
            else Log("bound attach prologue mismatch: grass polygons without a tag will not get plants");
        }
    } else Log("GrassMaterialFix=0: grass materials keep the game's own plant tags (edge culling still uses the list)");
    if (prologueOk(G.TriNew, G.tnByte)) oTriNew = (TriNew_t)MakeHook(A(G.TriNew), G.lenNew, (void*)&hTriNew); else Log("tri-new prologue mismatch, edge culling off");
}

// ---------------------------------------------------------------- crash forensics
// Logs fatal-type exceptions (access violation etc.) with module+offset, registers and a short return-address chain,
// so a crash report says whether the fault is in the game, a driver layer or this mod. Does not alter handling.
static void ModOff(const void* a, char* out, size_t n)
{
    HMODULE m = nullptr; char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)a, &m) && m) GetModuleFileNameA(m, path, MAX_PATH);
    const char* b = strrchr(path, '\\'); b = b ? b + 1 : path;
    snprintf(out, n, "%s+0x%x", b, (unsigned)((uintptr_t)a - (uintptr_t)m));
}
static LONG WINAPI VehLog(EXCEPTION_POINTERS* ep)
{
    const DWORD c = ep->ExceptionRecord->ExceptionCode;
    if (c != EXCEPTION_ACCESS_VIOLATION && c != EXCEPTION_ILLEGAL_INSTRUCTION && c != EXCEPTION_STACK_OVERFLOW && c != EXCEPTION_INT_DIVIDE_BY_ZERO && c != EXCEPTION_PRIV_INSTRUCTION && c != EXCEPTION_IN_PAGE_ERROR) return EXCEPTION_CONTINUE_SEARCH;
    static volatile LONG n = 0; static void* seen[64]; static thread_local bool busy = false;
    if (busy || n >= 40) return EXCEPTION_CONTINUE_SEARCH;
    void* a = ep->ExceptionRecord->ExceptionAddress;
    for (int i = 0; i < 64 && i < n; i++) if (seen[i] == a) return EXCEPTION_CONTINUE_SEARCH;      // same fault site: log once
    LONG k = InterlockedIncrement(&n) - 1; if (k < 64) seen[k] = a;
    busy = true;
    char where[160]; ModOff(a, where, sizeof where);
    const CONTEXT* x = ep->ContextRecord;
    Log("[exception] code=%08x at %s (eip=%08x) thread=%lu | mode=%d inRun=%d batchOn=%d frame=%ld", (unsigned)c, where, (unsigned)(uintptr_t)a, GetCurrentThreadId(), (int)g_mode, (int)g_inRun, (int)g_batch.on, (long)g_renderFrame);
    if (c == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2) Log("  access: %s address %08x", ep->ExceptionRecord->ExceptionInformation[0] == 1 ? "write" : (ep->ExceptionRecord->ExceptionInformation[0] == 8 ? "execute" : "read"), (unsigned)ep->ExceptionRecord->ExceptionInformation[1]);
    Log("  eax=%08x ebx=%08x ecx=%08x edx=%08x esi=%08x edi=%08x ebp=%08x esp=%08x", (unsigned)x->Eax, (unsigned)x->Ebx, (unsigned)x->Ecx, (unsigned)x->Edx, (unsigned)x->Esi, (unsigned)x->Edi, (unsigned)x->Ebp, (unsigned)x->Esp);
    uintptr_t bp = x->Ebp;
    for (int i = 0; i < 10 && bp && !IsBadReadPtr((void*)bp, 8); i++) {       // ebp chain (frame-pointer code only; best effort)
        uintptr_t ret = ((uintptr_t*)bp)[1]; char w[160]; ModOff((void*)ret, w, sizeof w); Log("  ret[%d] %08x %s", i, (unsigned)ret, w);
        uintptr_t nb = ((uintptr_t*)bp)[0]; if (nb <= bp) break; bp = nb;
    }
    busy = false;
    return EXCEPTION_CONTINUE_SEARCH;
}

// ---------------------------------------------------------------- ProperGrass.ini
// Every option lives in [Main]; a missing key keeps the default that cfg declares.
struct IniFile {
    std::string path;
    int Int(const char* key, int def) const { return GetPrivateProfileIntA("Main", key, def, path.c_str()); }
    float Float(const char* key, float def) const
    {
        char defText[32], buf[32]; snprintf(defText, sizeof defText, "%g", def);
        GetPrivateProfileStringA("Main", key, defText, buf, sizeof buf, path.c_str()); return (float)atof(buf);
    }
    int KeyCode(const char* key) const      // virtual-key code: decimal or 0x hex, 0 = none
    {
        char buf[32]; GetPrivateProfileStringA("Main", key, "0", buf, sizeof buf, path.c_str()); return (int)strtol(buf, nullptr, 0);
    }
};
static void LoadConfig(const std::string& iniPath, const std::string& modDir)
{
    const IniFile ini{ iniPath };
    cfg.enabled = ini.Int("Enabled", cfg.enabled);
    cfg.triCapacity = ini.Int("TriCapacity", cfg.triCapacity);
    cfg.maxInstances = ini.Int("MaxInstances", cfg.maxInstances);
    cfg.debug = ini.Int("Debug", cfg.debug);
    cfg.drawDistance = ini.Float("DrawDistance", cfg.drawDistance);
    cfg.densityMul = ini.Float("DensityMultiplier", cfg.densityMul);
    cfg.plantScale = ini.Float("PlantScale", cfg.plantScale);
    cfg.grassMaterialFix = ini.Int("GrassMaterialFix", cfg.grassMaterialFix);
    cfg.slopeAlign = ini.Float("SlopeAlign", cfg.slopeAlign);
    if (!(cfg.slopeAlign >= 0.f)) cfg.slopeAlign = 0.f;
    if (cfg.slopeAlign > 1.f) cfg.slopeAlign = 1.f;
    if (!(cfg.plantScale >= 0.25f)) cfg.plantScale = cfg.plantScale > 0.f ? 0.25f : 1.f;
    if (cfg.plantScale > 3.f) cfg.plantScale = 3.f;
    cfg.grassTag = ini.Int("GrassTag", cfg.grassTag);
    cfg.edgeMargin = ini.Float("EdgeMargin", cfg.edgeMargin);
    cfg.normalTilt = ini.Float("NormalTilt", cfg.normalTilt);
    cfg.edgeSoft = ini.Float("EdgeSoft", cfg.edgeSoft);
    cfg.fadeWidth = ini.Float("FadeWidth", cfg.fadeWidth);
    cfg.fadeMode = ini.Int("FadeMode", cfg.fadeMode);
    char materials[512]; GetPrivateProfileStringA("Main", "GrassMaterials", cfg.grassMaterials.c_str(), materials, sizeof materials, iniPath.c_str()); cfg.grassMaterials = materials;
    cfg.radiusMul = ini.Float("RadiusMultiplier", cfg.radiusMul);
    cfg.dumpProcedural = ini.Int("DumpProcedural", cfg.dumpProcedural);
    if (cfg.dumpProcedural) g_dumpPath = modDir + "\\ProperGrass.procedural.txt";
    cfg.instanceProps = ini.Int("InstanceProps", cfg.instanceProps);
    cfg.profile = ini.Int("Profile", cfg.profile);
    cfg.frustumCull = ini.Int("FrustumCull", cfg.frustumCull);
    cfg.cullKey = ini.KeyCode("CullKey");
    cfg.toggleKey = ini.KeyCode("ToggleKey");
    char route[MAX_PATH]; GetPrivateProfileStringA("Main", "TestRoute", cfg.testRoute.c_str(), route, sizeof route, iniPath.c_str()); cfg.testRoute = route;
    cfg.testRun = ini.Int("TestRun", cfg.testRun);
    cfg.testRecordKey = ini.KeyCode("TestRecordKey");
    cfg.testHour = ini.Int("TestHour", cfg.testHour);
    cfg.testWeather = ini.Int("TestWeather", cfg.testWeather);
    cfg.testSettle = ini.Float("TestSettle", cfg.testSettle);
}

// Which executable is this? Fills G; false (and logged) when the build is not supported.
static bool DetectVersion()
{
    auto chk = [&](const char* n, bool ok) { Log("check %-12s %s", n, ok ? "ok" : "FAIL"); return ok; };
    Log("base=%08x delta=%08x", (unsigned)g_base, (unsigned)(g_base - 0x400000));
    // A function entry may already start with a jmp (E9) written by another plugin: that still counts as the expected function.
    auto entry = [&](uintptr_t va, uint8_t want) { BYTE b = *(BYTE*)A(va); return b == want || b == 0xE9; };
    auto matches = [&](const GameAddrs& g) {
        const BYTE r = *(BYTE*)A(g.Reset);
        return ((r == 0xB9 && *(uint32_t*)A(g.Reset + 1) == A(g.PlantMgr)) || r == 0xE9) && *(uint32_t*)A(g.TriCapImm) == 0x200 &&
               entry(g.GBufferBuild, 0x51) && entry(g.CandidateAdd, 0x55) && entry(g.EntDraw, 0x55) && *(BYTE*)A(g.TriRelease) != 0;
    };
    bool ok = false;
    auto readable = [&](const GameAddrs& g) { return !IsBadReadPtr((void*)A(g.Reset), 8) && !IsBadReadPtr((void*)A(g.TriCapImm), 4) && !IsBadReadPtr((void*)A(g.CandidateAdd), 4); };
    if (readable(kCE) && matches(kCE)) {
        G = kCE; ok = true;      // 1.2.0.59: known addresses; the pattern search runs too, as a self-test of the patterns
        GameAddrs pr; bool pok = ResolveCEPatterns(pr); int bad = pok ? CompareToTable(pr, kCE) : -1;
        Log("pattern self-test on 1.2.0.59: %s", !pok ? "some patterns were not found" : (bad == 0 ? "all patterns resolve to the table addresses" : "MISMATCH, see above"));
    }
    else if (readable(k1080) && matches(k1080)) { G = k1080; ok = true; }
    else if (readable(k1070) && matches(k1070)) { G = k1070; ok = true; }
    else {      // another build of the Complete Edition (for example 1.2.0.43): find everything by pattern
        GameAddrs pr;
        if (ResolveCEPatterns(pr) && PatternBuildOk(pr)) { G = pr; G.name = "Complete Edition (found by patterns)"; ok = true; }
        else Log("pattern search did not find a supported Complete Edition build");
    }
    chk("executable", ok);
    if (!ok) { Log("unsupported executable (signature mismatch) - disabled"); return false; }
    Log("detected game version: %s", G.name);
    return true;
}

static HMODULE g_self;
static DWORD WINAPI InitThread(LPVOID)
{
    g_base = (uintptr_t)GetModuleHandleA(NULL);
    char path[MAX_PATH]; GetModuleFileNameA(NULL, path, MAX_PATH);
    char* sl = strrchr(path, '\\'); *sl = 0;
    std::string dir = path;
    // the INI and the log live next to this plugin (plugins\\ folder or the game folder, wherever the ASI loader found it)
    char selfPath[MAX_PATH] = ""; GetModuleFileNameA(g_self, selfPath, MAX_PATH);
    { char* ss = strrchr(selfPath, '\\'); if (ss) *ss = 0; else strcpy(selfPath, path); }
    std::string modDir = selfPath;
    g_log = fopen((modDir + "\\ProperGrass.log").c_str(), "w");
    std::string ini = modDir + "\\GTAIV.ProperGrass.ini";      // optional name that sorts next to the .asi
    if (GetFileAttributesA(ini.c_str()) == INVALID_FILE_ATTRIBUTES) ini = modDir + "\\ProperGrass.ini";
    AddVectoredExceptionHandler(1, VehLog);
    LoadConfig(ini, modDir);
    if (!cfg.testRoute.empty()) { g_routePath = modDir + "\\" + cfg.testRoute; g_shotDir = modDir + "\\ProperGrass.shots"; LoadRoute(); }
    QueryPerformanceFrequency(&g_qpf);
    Log("ProperGrass " PROPERGRASS_VERSION " starting (enabled=%d tri=%d maxInst=%d density=%.2f radius=%.2f scale=%.2f slope=%.2f)", cfg.enabled, cfg.triCapacity, cfg.maxInstances, cfg.densityMul, cfg.radiusMul, cfg.plantScale, cfg.slopeAlign);
    if (!cfg.enabled) return 0;

    if (!DetectVersion()) return 0;
    // the script commands are looked up now: later in the game, reading the Complete Edition's code pages disturbs its protection (crash)
    if (!g_routePath.empty()) Log(ResolveNatives() ? "[test] script commands found" : "[test] disabled");
    LoadMaterialNames(dir + "\\common\\data\\materials\\materials.dat");
    ParseProcedural((dir + "\\common\\data\\materials\\procedural.dat").c_str());
    if (!g_itemsValid) return 0;

    // raise the active-triangle capacity (must happen before the manager initialises)
    { DWORD old; BYTE* p = (BYTE*)A(G.TriCapImm); VirtualProtect(p, 4, PAGE_EXECUTE_READWRITE, &old); *(uint32_t*)p = (uint32_t)cfg.triCapacity; VirtualProtect(p, 4, old, &old); }

    if (cfg.grassMaterialFix && !G.v1080) InstallGrassCave();
    InstallGrassHooks();
    oCandAdd = (CandAddFn)MakeHook(A(G.CandidateAdd), G.lenCand, (void*)&hCandAdd);
    oTriRelease = (TriReleaseFn)MakeHook(A(G.TriRelease), G.lenRel, (void*)&hTriRelease);
    oGBuild = (GBuild_t)MakeHook(A(G.GBufferBuild), G.lenGBuild, (void*)&hGBuild);
    oReset = (ResetFn)MakeHook(A(G.Reset), G.lenReset, (void*)&hReset2);
    oEntDraw = (EntDraw_t)MakeHook(A(G.EntDraw), G.lenEnt, (void*)&hEntDraw);
    Log("hooks installed: cand=%p release=%p gbuild=%p", oCandAdd, oTriRelease, oGBuild);
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE self, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH) { g_self = (HMODULE)self; HANDLE h = CreateThread(NULL, 0, InitThread, NULL, 0, NULL); if (h) CloseHandle(h); }
    return TRUE;
}
