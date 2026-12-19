// Automated tests for GTAIV.ProperGrass. Built and run by tests/run.sh (Linux: through Wine; Windows: natively).
//
//   unit_tests.exe                      unit tests of the parts that do not need the game
//   unit_tests.exe GTAIV.exe [...]      also checks that each executable is detected as a supported version
//
// The plugin is a single translation unit with static functions, so the test includes it directly.
#include "../src/ProperGrass.cpp"

static int g_checks = 0, g_failed = 0;
#define CHECK(cond) do { g_checks++; if (!(cond)) { g_failed++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } } while (0)
#define CHECK_NEAR(a, b) CHECK(fabsf((float)(a) - (float)(b)) < 1e-4f)

static const decltype(cfg) kDefaults = cfg;      // the defaults the code declares, before any test changes cfg

static std::string FullPath(const char* p) { char b[MAX_PATH]; GetFullPathNameA(p, MAX_PATH, b, nullptr); return b; }
static std::string WriteTemp(const char* name, const char* text)
{
    char dir[MAX_PATH]; GetTempPathA(MAX_PATH, dir);
    std::string path = std::string(dir) + name;
    FILE* f = fopen(path.c_str(), "w"); fputs(text, f); fclose(f);
    return path;
}

static void TestParsePattern()
{
    std::vector<uint8_t> b, m;
    CHECK(ParsePattern("8B ? 05 FF", b, m));
    CHECK((b == std::vector<uint8_t>{ 0x8B, 0, 0x05, 0xFF }));
    CHECK((m == std::vector<uint8_t>{ 1, 0, 1, 1 }));
    CHECK(!ParsePattern("", b, m));
    CHECK(!ParsePattern("8B ZZ", b, m));
    for (const Sig& sg : kCESigs) CHECK(ParsePattern(sg.pat, b, m));      // every shipped pattern parses
}

static void TestRandom()
{
    uint32_t a = 1234, b = 1234; double sum = 0; bool inRange = true, repeats = true;
    for (int i = 0; i < 10000; i++) { float x = Rnd(a); inRange &= x >= 0.f && x < 1.f; repeats &= Rnd(b) == x; sum += x; }
    CHECK(inRange);                          // always in [0, 1)
    CHECK(repeats);                          // same seed, same sequence (plants do not flicker between frames)
    CHECK(fabs(sum / 10000 - 0.5) < 0.02);
    CHECK(Hash32(1) != Hash32(2));
}

static void TestEdgeKeys()
{
    CHECK(QPt(1.00f, 2.00f) == QPt(1.01f, 2.01f));           // 5 cm grid: tiny float noise maps to the same point
    CHECK(QPt(1.00f, 2.00f) != QPt(1.10f, 2.00f));
    uint64_t p = QPt(0, 0), q = QPt(3, 4);
    CHECK(EdgeKey(p, q) == EdgeKey(q, p));                   // an edge is shared by the two triangles whatever the winding
    CHECK(EdgeKey(p, q) != EdgeKey(p, QPt(3, 5)));
}

static void TestTriZAt()
{
    const float t[9] = { 0, 0, 0,  10, 0, 10,  0, 10, 0 };    // plane z = x
    float z = -1;
    CHECK(TriZAt(t, 2, 3, &z)); CHECK_NEAR(z, 2);
    CHECK(!TriZAt(t, 8, 8, &z));                             // outside the triangle
    const float flat[9] = { 0, 0, 0,  1, 1, 0,  2, 2, 0 };    // degenerate (a line)
    CHECK(!TriZAt(flat, 1, 1, &z));
}

static void TestViewCone()
{
    const float fwd[3] = { 0, 1, 0 };
    const ViewCone c{ fwd, 1.f, 0.f };                       // 45 deg half-angle
    auto ex = [&](float x, float y, float z, float r) { return c.Excludes(x, y, z, x * x + y * y, r); };
    CHECK(!ex(0, 10, 0, 0));                                 // straight ahead
    CHECK(ex(0, -10, 0, 0));                                 // behind
    CHECK(!ex(5, 10, 0, 0));                                 // inside the cone
    CHECK(ex(20, 10, 0, 0));                                 // outside the cone
    CHECK(!ex(10.5f, 10, 0, 1.f));                           // just outside, but the plant's radius reaches in
}

static void TestEdgeFactor()
{
    cfg.edgeMargin = 0.5f; cfg.edgeSoft = 1.0f;
    const float bnd[1][4] = { { 0, 0, 10, 0 } };             // one boundary edge along the x axis
    auto f = [&](float x, float y) { const float p[3] = { x, y, 0 }; return EdgeFactor(p, bnd, 1); };
    CHECK_NEAR(f(5, 0.2f), -1);                                    // inside EdgeMargin: removed
    CHECK_NEAR(f(5, 1.0f), 0.625f);                                // halfway through EdgeSoft: 0.25 + 0.75 * smoothstep(0.5)
    CHECK_NEAR(f(5, 2.0f), 1);                                     // past EdgeSoft: untouched
    CHECK_NEAR(f(-3, 0.0f), 1);                                    // beyond the end of the edge: distance to its end point
    const float p[3] = { 5, 0, 0 }; CHECK_NEAR(EdgeFactor(p, bnd, 0), 1);      // no boundary edges
    cfg = kDefaults;
}

static float Dot(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
static void TestComputeBase()
{
    Inst in = {}; in.cs = 0.6f; in.sn = 0.8f; in.sxy = 2.f; in.sz = 3.f; in.zoff = 0.5f; in.pos[2] = 10.f;
    in.nrm[0] = 0.6f; in.nrm[2] = 0.8f;                      // a 37 deg slope
    cfg.slopeAlign = 0.f; ComputeBase(in);                   // vanilla: straight up
    CHECK_NEAR(in.base[0], 1.2f); CHECK_NEAR(in.base[1], 1.6f); CHECK_NEAR(in.base[2], 0);
    CHECK_NEAR(in.base[6], 0); CHECK_NEAR(in.base[7], 0); CHECK_NEAR(in.base[8], 3);
    CHECK_NEAR(in.t0z, 10.5f);
    cfg.slopeAlign = 1.f; ComputeBase(in);                   // follows the ground
    const float *X = in.base, *Y = in.base + 3, *Z = in.base + 6;
    CHECK_NEAR(Z[0], 0.6f * 3); CHECK_NEAR(Z[1], 0); CHECK_NEAR(Z[2], 0.8f * 3);
    CHECK_NEAR(Dot(X, Z), 0); CHECK_NEAR(Dot(Y, Z), 0); CHECK_NEAR(Dot(X, Y), 0);      // still a rotation (times scale)
    CHECK_NEAR(sqrtf(Dot(X, X)), 2); CHECK_NEAR(sqrtf(Dot(Y, Y)), 2);
    cfg = kDefaults;
}

static void TestPatchVsText()
{
    std::string out;
    const char* vs =
        "vs_3_0\n"
        "    def c1, 1, 0, 0, 0\n"
        "    dcl_position v0\n"
        "    dp4 o0.x, v0, c8\n"
        "    mad r0, v0, c1, c12\n";
    CHECK(PatchVsText(vs, out));
    CHECK(out.find("def c241, 1, 0, 0, 0") != std::string::npos);   // the shader's own c1 moves out of the way ...
    CHECK(out.find("mad r0, v0, c241, c12") != std::string::npos);  // ... and its uses follow; c12 is untouched
    CHECK(out.find("dp4 o0.x, v0, r24") != std::string::npos);      // c8 (world matrix row) -> the per-instance register
    CHECK(out.find("dcl_texcoord6 v12") > out.find("dcl_position v0"));      // prologue after the declarations
    CHECK(out.find("dcl_texcoord6 v12") < out.find("dp4 o0.x"));
    CHECK(!PatchVsText("vs_3_0\n    dcl_position v0\n    mov r24, c8\n", out));              // shader already uses r24+
    CHECK(!PatchVsText("vs_3_0\n    dcl_position v0\n    mov o0, c8[a0.x]\n", out));         // relative addressing
    CHECK(!PatchVsText("vs_3_0\n    dcl_position v0\n    mov o0, c20\n", out));              // never reads the world matrix

    // the patched shader must pass Microsoft's validator (DXVK accepts anything, the system d3d9.dll does not)
    if (!LoadD3DX()) { printf("  d3dx9 not available: patched shader not assembled\n"); return; }
    CHECK(PatchVsText("vs_3_0\n    dcl_position v0\n    dcl_position o0\n    mul r0, v0.y, c9\n    mad r0, v0.x, c8, r0\n    mad r0, v0.z, c10, r0\n    add o0, r0, c11\n", out));
    ID3DXBufferLite *bin = nullptr, *err = nullptr;
    CHECK(SUCCEEDED(pAssemble(out.c_str(), (UINT)out.size(), nullptr, nullptr, 0, &bin, &err)) && bin);
    if (err) { printf("  %s\n", (const char*)err->GetBufferPointer()); err->Release(); }
    if (bin) bin->Release();
}

static void TestVegetationAndItems()
{
    CHECK(IsVegetationModel("cj_proc_plant_01"));
    CHECK(IsVegetationModel("SM_WEED_02"));
    CHECK(!IsVegetationModel("CJ_PROC_BRICK8"));

    // ParseProcedural reads the item count from the game: point it at a local value
    uint32_t count = 3; g_base = 0; G.ItemCount = (uintptr_t)&count + 0x400000;
    std::string path = WriteTemp("pg_procedural.dat",
        "PLANT_DATA_START\nEXT_X  ignored\nPLANT_DATA_END\n"
        "PROCOBJ_DATA_START\n"
        "# comment\n"
        "EXT_GRASS_A  CJ_PROC_PLANT_1  0 0\n"
        "EXT_LITTER   CJ_PROC_BRICK8   0 0\n"
        "EXT_GRASS_A  SM_WEED_1        0 0\n"
        "PROCOBJ_DATA_END\n");
    g_items.clear(); g_itemsValid = false;
    ParseProcedural(path.c_str());
    CHECK(g_itemsValid);
    CHECK(g_items.size() == 3);
    if (g_items.size() == 3) {      // grouped by tag, in the order tags first appear (the game's table order)
        CHECK(!strcmp(g_items[0].name, "CJ_PROC_PLANT_1") && g_items[0].veg);
        CHECK(!strcmp(g_items[1].name, "SM_WEED_1") && g_items[1].veg);
        CHECK(!strcmp(g_items[2].name, "CJ_PROC_BRICK8") && !g_items[2].veg);
    }
    DeleteFileA(path.c_str());

    static uint8_t table[kItemStride * 4];
    G.ItemTable = (uintptr_t)table + 0x400000;
    CHECK(ItemIndex(table + 2 * kItemStride) == 2);
    CHECK(ItemIndex(table + 2 * kItemStride + 1) == -1);     // not the start of a row
    CHECK(ItemIndex(table - kItemStride) == -1);             // before the table
    G = GameAddrs(); g_items.clear(); g_itemsValid = false;
}

static void TestFadeAlpha()
{
    CHECK(FadeAlpha(0.f) == 0);              // out of range: not drawn
    CHECK(FadeAlpha(0.01f) == 255 / kFadeSteps);
    CHECK(FadeAlpha(0.5f) == 127);
    CHECK(FadeAlpha(1.f) == 255);            // past the fade: opaque
}

// The release INI must describe exactly the defaults the code uses (a player without the INI gets the same game).
static void TestReleaseIniMatchesDefaults()
{
    cfg = kDefaults;
    LoadConfig(FullPath("release/ProperGrass.ini"), ".");
#define SAME(f) do { g_checks++; if (!(cfg.f == kDefaults.f)) { g_failed++; printf("  FAIL release INI and code default differ: %s\n", #f); } } while (0)
    SAME(enabled); SAME(triCapacity); SAME(maxInstances); SAME(debug); SAME(grassTag); SAME(profile); SAME(toggleKey); SAME(frustumCull);
    SAME(cullKey); SAME(grassMaterialFix); SAME(dumpProcedural); SAME(instanceProps); SAME(drawDistance); SAME(densityMul); SAME(radiusMul);
    SAME(plantScale); SAME(slopeAlign); SAME(normalTilt); SAME(edgeMargin); SAME(edgeSoft); SAME(fadeWidth); SAME(fadeMode); SAME(grassMaterials);
    SAME(testRoute); SAME(testRun); SAME(testRecordKey); SAME(testHour); SAME(testWeather); SAME(testSettle);
#undef SAME
    cfg = kDefaults;
}

static void TestConfigLimits()
{
    auto load = [](const char* text) { cfg = kDefaults; LoadConfig(WriteTemp("pg_test.ini", text), "."); };
    load("[Main]\nPlantScale=10\nSlopeAlign=-2\n");   CHECK_NEAR(cfg.plantScale, 3); CHECK_NEAR(cfg.slopeAlign, 0);
    load("[Main]\nPlantScale=0.1\nSlopeAlign=5\n");   CHECK_NEAR(cfg.plantScale, 0.25f); CHECK_NEAR(cfg.slopeAlign, 1);
    load("[Main]\nPlantScale=0\n");                    CHECK_NEAR(cfg.plantScale, 1);
    load("[Main]\nToggleKey=0x77\nCullKey=118\n");     CHECK(cfg.toggleKey == 0x77); CHECK(cfg.cullKey == 118);
    load("[Main]\n");                                  CHECK(cfg.triCapacity == kDefaults.triCapacity);      // missing keys keep the defaults
    char dir[MAX_PATH]; GetTempPathA(MAX_PATH, dir); DeleteFileA((std::string(dir) + "pg_test.ini").c_str());
    cfg = kDefaults;
}

// ---------------------------------------------------------------- executable detection (needs the game's executables)
// Maps an executable the way Windows loads it with ASLR (any free address, relocations applied: Windows puts this process's
// own stack at 0x400000), then runs the plugin's own version detection on it.
static bool MapImage(const char* path, std::vector<uint8_t>& file)
{
    FILE* f = fopen(path, "rb"); if (!f) { printf("  cannot open %s\n", path); return false; }
    fseek(f, 0, SEEK_END); file.resize(ftell(f)); fseek(f, 0, SEEK_SET);
    size_t got = fread(file.data(), 1, file.size(), f); fclose(f);
    if (got != file.size() || file.size() < 0x400) return false;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)file.data();
    const IMAGE_NT_HEADERS32* nt = (const IMAGE_NT_HEADERS32*)(file.data() + dos->e_lfanew);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE || nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.ImageBase != 0x400000) { printf("  not a 32-bit executable for base 0x400000\n"); return false; }
    uint8_t* img = (uint8_t*)VirtualAlloc(nullptr, nt->OptionalHeader.SizeOfImage, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!img) { printf("  no memory to map the executable\n"); return false; }
    memcpy(img, file.data(), nt->OptionalHeader.SizeOfHeaders);
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++)
        if (s[i].SizeOfRawData) memcpy(img + s[i].VirtualAddress, file.data() + s[i].PointerToRawData, std::min(s[i].SizeOfRawData, s[i].Misc.VirtualSize ? s[i].Misc.VirtualSize : s[i].SizeOfRawData));
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
    for (DWORD at = 0; at < dir.Size;) {
        const IMAGE_BASE_RELOCATION* b = (const IMAGE_BASE_RELOCATION*)(img + dir.VirtualAddress + at); if (!b->SizeOfBlock) break;
        const WORD* e = (const WORD*)(b + 1);
        for (size_t n = (b->SizeOfBlock - sizeof *b) / 2; n--; e++)
            if (*e >> 12 == IMAGE_REL_BASED_HIGHLOW) *(uint32_t*)(img + b->VirtualAddress + (*e & 0xFFF)) += (uint32_t)(uintptr_t)img - 0x400000;
        at += b->SizeOfBlock;
    }
    g_base = (uintptr_t)img;
    return true;
}
static bool TestExecutable(const char* path)
{
    printf("\n== %s\n", path);
    std::vector<uint8_t> file;
    if (!MapImage(path, file)) return false;
    g_log = stdout; G = GameAddrs();
    bool ok = DetectVersion();
    if (ok && !strcmp(G.name, kCE.name)) {          // the known 1.2.0.59: the patterns must find exactly the table addresses
        // D3DDevicePtr is the exception: its code lies in the part that is encrypted on disk (the plugin's self-test checks it in the game)
        for (const Sig& sg : kCESigs) ok = ok && (ScanModule(sg.pat).size() == 1 || !strcmp(sg.name, "D3DDevicePtr"));
        GameAddrs pr; ResolveCEPatterns(pr); ok = ok && CompareToTable(pr, kCE) == 0;
        if (!ok) printf("  the byte patterns do not resolve to the 1.2.0.59 table\n");
    }
    g_log = nullptr;
    VirtualFree((void*)g_base, 0, MEM_RELEASE);
    printf("== %s: %s\n", path, ok ? "supported" : "NOT SUPPORTED (if this is a supported version, its code may be encrypted on disk)");
    return ok;
}

int main(int argc, char** argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    TestParsePattern(); TestRandom(); TestEdgeKeys(); TestTriZAt(); TestViewCone(); TestEdgeFactor(); TestComputeBase();
    TestPatchVsText(); TestVegetationAndItems(); TestFadeAlpha(); TestReleaseIniMatchesDefaults(); TestConfigLimits();
    printf("unit tests: %d checks, %d failed\n", g_checks, g_failed);
    int badExe = 0;
    for (int i = 1; i < argc; i++) badExe += !TestExecutable(argv[i]);
    if (argc > 1) printf("\nexecutables: %d checked, %d not supported\n", argc - 1, badExe);
    return g_failed || badExe ? 1 : 0;
}
