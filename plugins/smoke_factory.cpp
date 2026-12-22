// Smoke Factory -- longer-lasting, bigger, rising tire smoke, as plugins\mt_plugin_SmokeFactory.dll.
//
// Tire smoke is the Cascade system /Game/Cars/Particles/P_TireSmoke. One patch on the
// shared template, no per-frame work; everything below is read live by the emitters.
//
//  - Lifetime and size are particle *parameters* ("LifeTime", "SizeScale") that the
//    distribution maps from its input range onto its output range at every spawn, so
//    scaling the output range (and the default Constant) by k scales them by k.
//  - Rise: the start velocity (ParticleModuleVelocity, baked uniform +-50 per axis)
//    gets RiseSpeed added to its Z, and the drag (ParticleModuleAccelerationDrag,
//    baked 0.5 - 0.9) is scaled by DragScale so the rise is not stopped within a
//    second. Baked tables are reflected on UE 5 (Table.Values): [min, max] for the
//    drag, [minX minY minZ maxX maxY maxZ] for the velocity.
//  - Less drag would also let a puff ride the car's velocity further, so the
//    velocity it inherits ("VehicleVelocity", passed through in Direct mode) is
//    mapped to InheritScale of it -- travel ~ speed / drag stays the same when both
//    scale alike, and the smoke still stays where the car slid.
//
// Dust (since 2026-11-27): the cloud wheels raise off dirt, grass, sand and snow, see patchDust. [Dust] LifetimeScale,
// SizeScale, PuffScale..PuffScaleMax (puffs a burst, following the game's per-wheel SizeRatio 0..PuffRatioMax),
// DensityScale (opacity, capped at 1), VelocityScale/VelocityCap, DragScale, Hold (the fade-out curve ^Hold: lower
// keeps the cloud thick for longer). Snow dust needs the pak
// qxZap_SmokeFactory_P (MoreTuning/SmokeFactory/run.py; it outranks Arini's spray) or Arini's map; vanilla gives
// snow none.
//
// Settings: Binaries\Win64\smoke_factory.ini, [Smoke] and [Dust]. Missing keys are written with their
// defaults; change them and restart the game.

#include <cmath>
#include <set>
#include <vector>
#include <string>
#include "../include/mt_plugin.hpp"

using namespace mt;

enum { DPM_Normal = 0, DPM_Abs = 1, DPM_Direct = 2 };

// FNames compare without case and keep the spelling they were first made with:
// the engine already has a property "Lifetime", so this parameter reads "Lifetime".
static bool same(const std::string& a, const char* b) { return _stricmp(a.c_str(), b) == 0; }

static bool inTireSmoke(uintptr_t o) {
    for (int d = 0; d < 6 && o; d++, o = outerOf(o))
        if (objName(o) == "P_TireSmoke") return true;
    return false;
}

// Async loading creates an object before it is serialized: until these clear, its
// name and tables are still empty and anything written is overwritten by the load.
static bool loading(uintptr_t o) { return (get<uint32_t>(o + L().obj_flags) & 0x3400) != 0; }  // RF_NeedLoad|NeedPostLoad|NeedPostLoadSubobjects

static void scaleF(uintptr_t at, double k) { float v = get<float>(at); v = (float)(v * k); wr(at, &v, 4); }
static void scaleV(uintptr_t at, double k) {  // FVector is double precision on UE 5
    double v[3]; if (!rd(at, v, 24)) return;
    for (double& x : v) x *= k;
    wr(at, v, 24);
}
static void setV(uintptr_t at, double x) { double v[3] = {x, x, x}; wr(at, v, 24); }

// ---- Dust: the cloud wheels raise off dirt/grass/sand and snow ----
// The game's FX asset maps a surface to a Cascade effect; its dust cloud is the emitter "Smoke": one puff a burst,
// 1 s lifetime, a SizeRatio-driven start size, all baked into the template (no parameter for the lifetime), so
// the baked tables are scaled in place. Snow has no effect in vanilla: P_WheelGroundEffect_Snow comes with Smoke
// Factory's pak, P_Arini_SnowSpray with Arini's map; without either, snow just stays clean.
static const char* DUST_SYSTEMS[] = {"P_WheelGroundEffect_Dirt", "P_WheelGroundEffect_Snow", "P_Arini_SnowSpray"};
struct Dust { double life, size, puffs, density, vel, cap, drag, puffsMax, ratioMax, hold; };
// The cloud's start velocity is the game's "MaxVelocity" parameter, passed straight through (Direct) and larger the
// more power hits the ground, so a longer life also meant a strong car threw it 3x as far. Normal mode clamps the
// input to its range and maps it onto the output: input +-cap/vel -> output +-cap scales it by vel and caps it.

static int g_vals = -1, g_rdfDist = -1, g_rdfTable = -1, g_rdvTable = -1, g_rdvDist = -1;
static void powTable(uintptr_t table, double e) {   // v -> v^e on 0..1 samples: e < 1 holds a fade-out up, keeps 0 at 0
    uintptr_t d = get<uintptr_t>(table + g_vals); int n = get<int>(table + g_vals + 8);
    for (int j = 0; j < n && j < 256; j++) {
        float v = get<float>(d + j * 4ull);
        if (v > 0 && v <= 1) { v = (float)pow(v, e); wr(d + j * 4ull, &v, 4); }
    }
}
static void scaleTable(uintptr_t table, double k, bool clamp1 = false) {   // DistributionLookupTable.Values
    uintptr_t d = get<uintptr_t>(table + g_vals); int n = get<int>(table + g_vals + 8);
    for (int j = 0; j < n && j < 256; j++) {
        float v = (float)(get<float>(d + j * 4ull) * k);
        if (clamp1 && v > 1) v = 1;
        wr(d + j * 4ull, &v, 4);
    }
}

// Returns false while the template is still loading (try again later).
static bool patchDust(uintptr_t ps, const Dust& k) {
    static uintptr_t cPS, cEm, cLod, cLife, cSize, cSpawn, cCol, sBurst, cVP, cVel, cDrag, cCSL;
    static int oCSL;
    static int oEmitters, oEmName, oLods, oMods, oSpawnMod, oLife, oSize, oBurst, oCount, oCountLow, oAlpha,
        vMinO, vMaxO, vConst, sBurstSize, oVel, oDrag, vMinI, vMaxI, vModes, vName;
    if (!cPS) {
        cPS = api->find_object("Class", "ParticleSystem", "/Script/Engine");
        cEm = api->find_object("Class", "ParticleEmitter", "/Script/Engine");
        cLod = api->find_object("Class", "ParticleLODLevel", "/Script/Engine");
        cLife = api->find_object("Class", "ParticleModuleLifetime", "/Script/Engine");
        cSize = api->find_object("Class", "ParticleModuleSize", "/Script/Engine");
        cSpawn = api->find_object("Class", "ParticleModuleSpawn", "/Script/Engine");
        cCol = api->find_object("Class", "ParticleModuleColorOverLife", "/Script/Engine");
        cVP = api->find_object("Class", "DistributionVectorParticleParameter", "/Script/Engine");
        sBurst = api->find_object("ScriptStruct", "ParticleBurst", "/Script/Engine");
        oEmitters = off(cPS, "Emitters"); oEmName = off(cEm, "EmitterName"); oLods = off(cEm, "LODLevels");
        oMods = off(cLod, "Modules"); oSpawnMod = off(cLod, "SpawnModule");
        oLife = off(cLife, "Lifetime"); oSize = off(cSize, "StartSize"); oBurst = off(cSpawn, "BurstList");
        oCount = off(sBurst, "Count"); oCountLow = off(sBurst, "CountLow"); oAlpha = off(cCol, "AlphaOverLife");
        cCSL = api->find_object("Class", "ParticleModuleColorScaleOverLife", "/Script/Engine");
        oCSL = off(cCSL, "AlphaScaleOverLife");
        cVel = api->find_object("Class", "ParticleModuleVelocity", "/Script/Engine");
        cDrag = api->find_object("Class", "ParticleModuleAccelerationDrag", "/Script/Engine");
        oVel = off(cVel, "StartVelocity"); oDrag = off(cDrag, "DragCoefficientRaw");
        vMinI = off(cVP, "MinInput"); vMaxI = off(cVP, "MaxInput"); vModes = off(cVP, "ParamModes"); vName = off(cVP, "ParameterName");
        vMinO = off(cVP, "MinOutput"); vMaxO = off(cVP, "MaxOutput"); vConst = off(cVP, "Constant");
        sBurstSize = off(sBurst, "Time") + 4;   // { int32 Count; int32 CountLow; float Time; }
        MT_LOG("dust layout: emitters+%x name+%x lods+%x mods+%x spawn+%x life+%x size+%x burst+%x alpha+%x",
               oEmitters, oEmName, oLods, oMods, oSpawnMod, oLife, oSize, oBurst, oAlpha);
    }
    if (oVel < 0 || oDrag < 0 || vMinI < 0 || vMaxI < 0 || vModes < 0 || vName < 0 ||
        oEmitters < 0 || oEmName < 0 || oLods < 0 || oMods < 0 || oSpawnMod < 0 || oLife < 0 || oSize < 0 ||
        oBurst < 0 || oCount < 0 || oCountLow < 0 || oAlpha < 0 || g_vals < 0 || sBurstSize != 12) {
        MT_LOG("FAILED: particle layout not found -- dust stays vanilla");
        return true;
    }
    std::string sys = objName(ps);
    uintptr_t ems = get<uintptr_t>(ps + oEmitters); int nEm = get<int>(ps + oEmitters + 8);
    if (nEm <= 0) return false;
    static uintptr_t cFP = api->find_object("Class", "DistributionFloatParticleParameter", "/Script/Engine");
    static int oBScale = off(cSpawn, "BurstScale"), fName = off(cFP, "ParameterName"), fMode = off(cFP, "ParamMode"),
               fMinI = off(cFP, "MinInput"), fMaxI = off(cFP, "MaxInput"), fMinO = off(cFP, "MinOutput"),
               fMaxO = off(cFP, "MaxOutput"), fConst = off(cFP, "Constant");
    // Puffs that follow the wheel: the dirt effect's switched-off "Mesh Dirt" emitter carries a burst scale read off
    // the game's SizeRatio (the per-wheel strength that already sizes the cloud). Cooked templates keep no spare
    // distribution objects, so the cloud borrows that one; without it (Arini's spray) the count is just multiplied.
    uintptr_t spare = 0;
    bool fpOk = g_rdfDist >= 0 && cFP && oBScale >= 0 && fName >= 0 && fMode >= 0 && fMinI >= 0 && fMaxI >= 0 && fMinO >= 0 && fMaxO >= 0 && fConst >= 0;
    for (int e = 0; fpOk && e < nEm && e < 32 && !spare; e++) {
        uintptr_t em = get<uintptr_t>(ems + e * 8ull);
        if (!em || same(fname(em + oEmName), "Smoke")) continue;
        uintptr_t lods = get<uintptr_t>(em + oLods);
        uintptr_t lod = get<int>(em + oLods + 8) > 0 ? get<uintptr_t>(lods) : 0;
        uintptr_t sp = lod ? get<uintptr_t>(lod + oSpawnMod) : 0;
        uintptr_t dist = sp ? get<uintptr_t>(sp + oBScale + g_rdfDist) : 0;
        if (dist && classOf(dist) == cFP && same(fname(dist + fName), "SizeRatio")) spare = dist;
    }
    std::set<uintptr_t> seen;   // LOD levels share modules: patch each once
    int patched = 0;
    for (int e = 0; e < nEm && e < 32; e++) {
        uintptr_t em = get<uintptr_t>(ems + e * 8ull);
        if (!em || loading(em)) return false;
        if (!same(fname(em + oEmName), "Smoke")) continue;   // the cloud, not the clods
        uintptr_t lods = get<uintptr_t>(em + oLods); int nLod = get<int>(em + oLods + 8);
        for (int l = 0; l < nLod && l < 8; l++) {
            uintptr_t lod = get<uintptr_t>(lods + l * 8ull);
            if (!lod) continue;
            std::vector<uintptr_t> mods = {get<uintptr_t>(lod + oSpawnMod)};
            uintptr_t md = get<uintptr_t>(lod + oMods); int nm = get<int>(lod + oMods + 8);
            for (int m = 0; m < nm && m < 64; m++) mods.push_back(get<uintptr_t>(md + m * 8ull));
            for (uintptr_t m : mods) {
                if (!m || !seen.insert(m).second) continue;
                uintptr_t c = classOf(m);
                if (c == cLife) scaleTable(m + oLife + g_rdfTable, k.life);
                else if (c == cSize) {
                    uintptr_t dist = get<uintptr_t>(m + oSize + g_rdvDist);
                    if (dist && classOf(dist) == cVP) {   // SizeRatio from the game, mapped onto these outputs
                        scaleV(dist + vMinO, k.size); scaleV(dist + vMaxO, k.size); scaleV(dist + vConst, k.size);
                    }
                    scaleTable(m + oSize + g_rdvTable, k.size);   // used instead when the distribution is baked
                } else if (c == cSpawn && spare) {
                    // BurstScale: SizeRatio 0..ratioMax -> puffs..puffsMax (clamped), and no baked table to win over it
                    uint8_t normal = DPM_Normal; wr(spare + fMode, &normal, 1);
                    float in0 = 0, in1 = (float)k.ratioMax, o0 = (float)k.puffs, o1 = (float)k.puffsMax;
                    wr(spare + fMinI, &in0, 4); wr(spare + fMaxI, &in1, 4); wr(spare + fMinO, &o0, 4); wr(spare + fMaxO, &o1, 4);
                    wr(spare + fConst, &o0, 4);
                    wr(m + oBScale + g_rdfDist, &spare, 8);
                    int zero = 0; wr(m + oBScale + g_rdfTable + g_vals + 8, &zero, 4);
                } else if (c == cSpawn && k.puffs != 1) {
                    uintptr_t b = get<uintptr_t>(m + oBurst); int nb = get<int>(m + oBurst + 8);
                    for (int j = 0; j < nb && j < 16; j++) {
                        uintptr_t at = b + j * 12ull;
                        int hi = (int)lround(get<int>(at + oCount) * k.puffs), lo = (int)lround(get<int>(at + oCountLow) * k.puffs);
                        wr(at + oCount, &hi, 4); wr(at + oCountLow, &lo, 4);
                    }
                } else if (c == cCol && k.density != 1) scaleTable(m + oAlpha + g_rdfTable, k.density, true);
                else if (c == cCSL && oCSL >= 0 && k.hold != 1) powTable(m + oCSL + g_rdfTable, k.hold);
                else if (c == cDrag && k.drag != 1) scaleTable(m + oDrag + g_rdfTable, k.drag);
                else if (c == cVel) {
                    uintptr_t dist = get<uintptr_t>(m + oVel + g_rdvDist);
                    if (!dist || classOf(dist) != cVP || !same(fname(dist + vName), "MaxVelocity")) continue;
                    double in = k.cap / k.vel;
                    setV(dist + vMinI, -in); setV(dist + vMaxI, in); setV(dist + vMinO, -k.cap); setV(dist + vMaxO, k.cap);
                    uint8_t modes[3] = {DPM_Normal, DPM_Normal, DPM_Normal};
                    wr(dist + vModes, modes, 3);
                }
            }
        }
        patched++;
    }
    MT_LOG("dust: %s -- puffs %s", sys.c_str(), spare ? "follow SizeRatio" : "multiplied (no SizeRatio burst scale here)");
    MT_LOG("dust: %s -- %d cloud emitter(s), lifetime x%g, size x%g, puffs x%g, density x%g, velocity x%g up to %g cm/s, drag x%g, hold ^%g",
           sys.c_str(), patched, k.life, k.size, k.puffs, k.density, k.vel, k.cap, k.drag, k.hold);
    return true;
}

// The game smokes a tyre where its tread is over 220 C, thickest 180 C above that. On 0.7.21 a burnout reaches 220-350 C
// and a parked car then sits at 80-150 C for minutes (measured 2026-12-22): a start at 110 or 140 smoked standing still and had
// up to 2700 puffs alive (74 -> 49 fps). Points the three instructions that read those numbers at our own: smoke starts at
// StartTemp and is thickest at FullTemp.
static void smokeTemps(double start, double full) {
    if (!(start > 0 && full > start)) { MT_LOG("FAILED: FullTemp must be above StartTemp, both above 0 -- the game's 220 C stays"); return; }
    auto load = find_sig("F3 0F 10 05 ?? ?? ?? ?? F7 F9 48 63 C2 48 6B F8 38 42 0F 2F 44 3F 30 0F 87");
    if (load.size() != 1) { MT_LOG("FAILED: tyre smoke code found %d times -- the game's 220 C stays", (int)load.size()); return; }
    uintptr_t at[3] = {load[0], load[0] + 0x18d, load[0] + 0x1af};   // movss start, subss start, mulsd 1/(full-start)
    const uint8_t op[3][4] = {{0xF3, 0x0F, 0x10, 0x05}, {0xF3, 0x0F, 0x5C, 0x05}, {0xF2, 0x0F, 0x59, 0x0D}};
    for (int i = 0; i < 3; i++) {
        uintptr_t c = at[i] + 8 + get<int32_t>(at[i] + 4);
        if (memcmp((void*)at[i], op[i], 4) || (i < 2 ? get<float>(c) != 220.f : fabs(get<double>(c) - 1 / 180.0) > 1e-6)) {
            MT_LOG("FAILED: tyre smoke code differs (part %d) -- the game's 220 C stays", i); return;
        }
    }
    uint8_t* mem = nullptr;   // the instructions reach 2 GB
    for (uintptr_t a = (at[0] & ~0xFFFFull) + 0x10000; !mem && a < at[0] + 0x70000000; a += 0x10000)
        mem = (uint8_t*)VirtualAlloc((void*)a, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!mem) { MT_LOG("FAILED: no memory near the game's code -- the game's 220 C stays"); return; }
    *(double*)mem = 1 / (full - start); *(float*)(mem + 8) = (float)start;
    int ok = 0;
    for (int i = 0; i < 3; i++) {
        int32_t d = (int32_t)((intptr_t)(mem + (i < 2 ? 8 : 0)) - (intptr_t)(at[i] + 8));
        ok += api->patch_bytes(at[i] + 4, &d, 4);
    }
    MT_LOG("tyre smoke starts at %g C, thickest at %g C (%d of 3 patched)", start, full, ok);
}

static DWORD WINAPI run(LPVOID) {
    MT_LOG("Smoke Factory loaded: tire smoke lasts longer, spreads wider and rises");
      struct { const wchar_t* key; double v; } cfg[] = {
          {L"LifetimeScale", 2.5}, {L"SizeScale", 1.5}, {L"RiseSpeed", 40.0}, {L"DragScale", 0.3}, {L"InheritScale", 0.3}};
      for (auto& c : cfg) {
          c.v = iniNum(L"smoke_factory.ini", L"Smoke", c.key, c.v);
          MT_LOG("setting %ls = %g", c.key, c.v);
      }
    double kLife = cfg[0].v, kSize = cfg[1].v, rise = cfg[2].v, kDrag = cfg[3].v, kInherit = cfg[4].v;
    if (kLife <= 0 || kSize <= 0 || kDrag <= 0 || kInherit < 0) {
        MT_LOG("FAILED: LifetimeScale, SizeScale and DragScale must be > 0, InheritScale >= 0 -- smoke stays vanilla");
        return 0;
    }

    smokeTemps(iniNum(L"smoke_factory.ini", L"Smoke", L"StartTemp", 200), iniNum(L"smoke_factory.ini", L"Smoke", L"FullTemp", 260));   // before any wheel runs

    if (!api->wait_engine(INFINITE)) { MT_LOG("FAILED: no engine"); return 0; }
    // On the game's Low effects (or LowEffects=1) the smoke stays close to vanilla: the puffs
    // alive at once go with their lifetime, and their size with what the GPU has to fill.
    // Read once: the templates are patched once, so a change in the settings needs a restart.
    static volatile LONG quality = -2;
    while (!api->game_thread_ready()) Sleep(500);
    api->run_on_game_thread([](void*) { InterlockedExchange(&quality, effectsQuality()); }, nullptr);
    for (int w = 0; quality == -2 && w < 100; w++) Sleep(100);
    bool low = iniNum(L"smoke_factory.ini", L"Smoke", L"LowEffects", 0) != 0 || quality == 0;
    if (low) { kLife = kLife > 1.25 ? 1.25 : kLife; kSize = kSize > 1.1 ? 1.1 : kSize; }
    MT_LOG("effects quality %ld: %s, lifetime x%g, size x%g", quality, low ? "low effects" : "full effects", kLife, kSize);
    uintptr_t cF = api->find_object("Class", "DistributionFloatParticleParameter", "/Script/Engine");
    uintptr_t cV = api->find_object("Class", "DistributionVectorParticleParameter", "/Script/Engine");
    uintptr_t cDrag = api->find_object("Class", "ParticleModuleAccelerationDrag", "/Script/Engine");
    uintptr_t cVel = api->find_object("Class", "ParticleModuleVelocity", "/Script/Engine");
    uintptr_t sRDF = api->find_object("ScriptStruct", "RawDistributionFloat", "/Script/Engine");
    uintptr_t sRDV = api->find_object("ScriptStruct", "RawDistributionVector", "/Script/Engine");
    uintptr_t sDLT = api->find_object("ScriptStruct", "DistributionLookupTable", "/Script/Engine");
    int fName = off(cF, "ParameterName"), fMinO = off(cF, "MinOutput"), fMaxO = off(cF, "MaxOutput"),
        fConst = off(cF, "Constant"), fMode = off(cF, "ParamMode");
    int vName = off(cV, "ParameterName"), vMinI = off(cV, "MinInput"), vMaxI = off(cV, "MaxInput"),
        vMinO = off(cV, "MinOutput"), vMaxO = off(cV, "MaxOutput"), vConst = off(cV, "Constant"), vModes = off(cV, "ParamModes");
    int dragProp = off(cDrag, "DragCoefficientRaw"), velProp = off(cVel, "StartVelocity");
    int rdfTable = off(sRDF, "Table"), rdvTable = off(sRDV, "Table"), rdvDist = off(sRDV, "Distribution");
    int dltValues = off(sDLT, "Values");
    g_vals = dltValues; g_rdfDist = off(sRDF, "Distribution"); g_rdfTable = rdfTable; g_rdvTable = rdvTable; g_rdvDist = rdvDist;
    Dust dust = {iniNum(L"smoke_factory.ini", L"Dust", L"LifetimeScale", 6.0), iniNum(L"smoke_factory.ini", L"Dust", L"SizeScale", 1.5),
                 iniNum(L"smoke_factory.ini", L"Dust", L"PuffScale", 3.0), iniNum(L"smoke_factory.ini", L"Dust", L"DensityScale", 2.0),
                 iniNum(L"smoke_factory.ini", L"Dust", L"VelocityScale", 0.4), iniNum(L"smoke_factory.ini", L"Dust", L"VelocityCap", 400),
                 iniNum(L"smoke_factory.ini", L"Dust", L"DragScale", 2.5),
                 iniNum(L"smoke_factory.ini", L"Dust", L"PuffScaleMax", 6.0), iniNum(L"smoke_factory.ini", L"Dust", L"PuffRatioMax", 1.0),
                 iniNum(L"smoke_factory.ini", L"Dust", L"Hold", 0.3)};
    if (low) { dust.hold = 1; dust.puffsMax = dust.puffsMax > 2 ? 2 : dust.puffsMax; dust.life = dust.life > 1.5 ? 1.5 : dust.life; dust.size = dust.size > 1.2 ? 1.2 : dust.size; dust.puffs = dust.puffs > 1 ? 1 : dust.puffs; }
    bool dustOn = dust.life > 0 && dust.size > 0 && dust.puffs > 0 && dust.density > 0 && dust.vel > 0 && dust.cap > 0 && dust.drag > 0 && dust.puffsMax >= dust.puffs && dust.ratioMax > 0 && dust.hold > 0 &&
                  !(dust.life == 1 && dust.size == 1 && dust.puffs == 1 && dust.density == 1 && dust.vel == 1 && dust.drag == 1);
    if (!dustOn) MT_LOG("dust: left vanilla (scales 1, or one of them <= 0)");
    uintptr_t cPSys = api->find_object("Class", "ParticleSystem", "/Script/Engine");
    std::set<uintptr_t> dustDone;
    // What the game passes as the cloud's MaxVelocity, logged once a scan (for tuning VelocityCap).
    uintptr_t cPSC = api->find_object("Class", "ParticleSystemComponent", "/Script/Engine");
    uintptr_t sPar = api->find_object("ScriptStruct", "ParticleSysParam", "/Script/Engine");
    int pTpl = off(cPSC, "Template"), pInst = off(cPSC, "InstanceParameters"), sName = off(sPar, "Name"), sVec = off(sPar, "Vector"), sScal = off(sPar, "Scalar"), sType = off(sPar, "ParamType");
    int sSize = sPar ? get<int>(sPar + L().struct_child_props + 8) : 0;   // PropertiesSize
    bool sample = pTpl >= 0 && pInst >= 0 && sName >= 0 && sVec >= 0 && sSize > 0 && sSize < 0x200;
    MT_LOG("params: name+%x/%x in+%x/%x out+%x/%x | drag+%x vel+%x table+%x/%x dist+%x values+%x",
           fName, vName, vMinI, vMaxI, vMinO, vMaxO, dragProp, velProp, rdfTable, rdvTable, rdvDist, dltValues);
    if (!cF || !cV || fName < 0 || fMinO < 0 || fMaxO < 0 || fConst < 0 || vName < 0 || vMinO < 0 || vMaxO < 0 || vConst < 0) {
        MT_LOG("FAILED: particle parameter layout not found -- smoke stays vanilla");
        return 0;
    }
    bool canRise = cDrag && cVel && dragProp >= 0 && velProp >= 0 && rdfTable >= 0 && rdvTable >= 0 && rdvDist >= 0 &&
                   dltValues >= 0 && vMinI >= 0 && vMaxI >= 0 && vModes >= 0;
    if (!canRise) MT_LOG("WARNING: velocity/drag layout not found -- smoke lasts and grows, but does not rise");

    // P_TireSmoke loads with the first vehicle; keep looking (and re-patch if it is reloaded)
    std::set<uintptr_t> done;
    for (;;) {
        if (api->stopping()) return 0;   // the game is closing: this thread ends with it
        double vMax = 0, rMin = 1e9, rMax = -1e9, rvMax = -1e9; int vN = 0, rN = 0, rType = -1;
        for (int i = 0, n = api->num_objects(); i < n; i++) {
            uintptr_t o = api->object(i);
            if (!o || isCDO(o) || done.count(o)) continue;
            uintptr_t k = classOf(o);
            if (sample && k == cPSC && dustDone.count(get<uintptr_t>(o + pTpl))) {
                uintptr_t a = get<uintptr_t>(o + pInst); int na = get<int>(o + pInst + 8);
                for (int j = 0; j < na && j < 32; j++) {
                    uintptr_t e = a + (uintptr_t)j * sSize;
                    std::string pn = fname(e + sName);
                    if (sScal >= 0 && same(pn, "SizeRatio")) {
                        float r = get<float>(e + sScal); rN++;
                        rType = sType >= 0 ? get<uint8_t>(e + sType) : -1;
                        double rv[3] = {0, 0, 0}; rd(e + sVec, rv, 24);
                        if (rv[0] > rvMax) rvMax = rv[0];
                        if (r < rMin) rMin = r; if (r > rMax) rMax = r;
                        continue;
                    }
                    if (!same(pn, "MaxVelocity")) continue;
                    double v[3]; if (!rd(e + sVec, v, 24)) continue;
                    double m = sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
                    vN++; if (m > vMax) vMax = m;
                }
                continue;
            }
            if (dustOn && k == cPSys && !dustDone.count(o) && !loading(o)) {
                std::string n = objName(o);
                for (auto s : DUST_SYSTEMS)
                    if (n == s) { if (patchDust(o, dust)) dustDone.insert(o); break; }
                continue;
            }
            if (k != cF && k != cV && !(canRise && (k == cDrag || k == cVel))) continue;
            if (!inTireSmoke(o) || loading(o)) continue;
            done.insert(o);
            if (k == cF) {
                std::string p = fname(o + fName);
                if (p.empty() || p == "None") { done.erase(o); continue; }  // not read in yet
                if (!same(p, "LifeTime")) continue;
                if (fMode >= 0 && get<uint8_t>(o + fMode) == DPM_Direct)
                    MT_LOG("WARNING: LifeTime is in Direct mode -- only the default (Constant) is scaled");
                scaleF(o + fMinO, kLife); scaleF(o + fMaxO, kLife); scaleF(o + fConst, kLife);
                MT_LOG("LifeTime: output now %.2f..%.2f, default %.2f (x%g)",
                       get<float>(o + fMinO), get<float>(o + fMaxO), get<float>(o + fConst), kLife);
            } else if (k == cV) {
                std::string p = fname(o + vName);
                if (p.empty() || p == "None") { done.erase(o); continue; }
                if (same(p, "SizeScale")) {
                    if (get<uint8_t>(o + vModes) == DPM_Direct)
                        MT_LOG("WARNING: SizeScale is in Direct mode -- only the default (Constant) is scaled");
                    scaleV(o + vMinO, kSize); scaleV(o + vMaxO, kSize); scaleV(o + vConst, kSize);
                    MT_LOG("SizeScale: output and default x%g", kSize);
                } else if (same(p, "VehicleVelocity") && canRise && kInherit != 1) {
                    // Direct passes the car's velocity straight through; Normal maps an input
                    // range onto an output range, so +-L -> +-L*k scales it by k (|v| < L).
                    const double L = 20000;  // cm/s, 720 km/h
                    setV(o + vMinI, -L); setV(o + vMaxI, L); setV(o + vMinO, -L * kInherit); setV(o + vMaxO, L * kInherit);
                    uint8_t modes[3] = {DPM_Normal, DPM_Normal, DPM_Normal};
                    wr(o + vModes, modes, 3);
                    MT_LOG("VehicleVelocity: puffs inherit x%g of the car's speed", kInherit);
                }
            } else if (k == cDrag && kDrag != 1) {
                uintptr_t values = o + dragProp + rdfTable + dltValues;
                uintptr_t d = get<uintptr_t>(values); int n2 = get<int>(values + 8);
                if (n2 <= 0) { done.erase(o); continue; }  // not baked yet
                for (int j = 0; j < n2 && j < 64; j++) scaleF(d + j * 4ull, kDrag);
                MT_LOG("drag: %d baked values x%g (now %.3f..%.3f)", n2, kDrag,
                       n2 > 0 ? get<float>(d) : 0.f, n2 > 1 ? get<float>(d + 4) : 0.f);
            } else if (k == cVel && rise != 0) {
                // the module with a baked uniform start velocity -- not the one fed by VehicleVelocity
                if (get<uintptr_t>(o + velProp + rdvDist)) continue;
                uintptr_t values = o + velProp + rdvTable + dltValues;
                uintptr_t d = get<uintptr_t>(values); int n2 = get<int>(values + 8);
                if (n2 <= 0) { done.erase(o); continue; }
                if (n2 != 6) { MT_LOG("start velocity: %d baked values, expected 6 -- not raised", n2); continue; }
                float z0 = get<float>(d + 8) + (float)rise, z1 = get<float>(d + 20) + (float)rise;
                wr(d + 8, &z0, 4); wr(d + 20, &z1, 4);
                MT_LOG("start velocity: Z now %.1f..%.1f (+%g up)", z1, z0, rise);
            }
        }
        if (rN) MT_LOG("dust: SizeRatio in %d live effect(s), type %d, scalar %.2f .. %.2f, vector X up to %.2f (puffs %g at 0 .. %g at %g)", rN, rType, rMin, rMax, rvMax,
                       dust.puffs, dust.puffsMax, dust.ratioMax);
        if (vN) MT_LOG("dust: MaxVelocity in %d live effect(s), up to %.0f cm/s (cap %g -> scaled x%g up to %g)", vN, vMax,
                       dust.cap / dust.vel, dust.vel, dust.cap);
        Sleep(done.empty() ? 3000 : 15000);
    }
}

extern "C" __declspec(dllexport) int PluginInit(const MtApi* a) {
    // needs only patch_bytes and module_base on top of the v1 api
    if (!a || a->version < 1 || a->size < offsetof(MtApi, module_base) + sizeof(void*)) return 1;
    api = a;
    MoveFileW((gameDir() + L"smoke.ini").c_str(), (gameDir() + L"smoke_factory.ini").c_str());  // settings from before the rename
    if (iniDisabled(L"smoke_factory.ini")) return 0;
    CloseHandle(CreateThread(nullptr, 0, run, nullptr, 0, nullptr));
    return 0;
}
