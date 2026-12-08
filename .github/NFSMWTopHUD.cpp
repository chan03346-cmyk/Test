// dllmain.cpp - NFSMW 2005 (speed.exe v1.3) Top-Screen HUD Repositioner (.asi)
// Target: x86 (32-bit) | Dependencies: Windows SDK + MinHook

#include <windows.h>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "MinHook.h"

// ============================================================================
// 1. DEFINISI FUNGSI & ALAMAT MEMORI INTERNAL FEng (speed.exe v1.3)
// ============================================================================
// Fungsi internal FEng untuk mencari objek dan memanipulasi posisi pusatnya
using tFEObject_FindObject = void* (__cdecl*)(const char* pkg_name, unsigned int obj_hash);
using tFE_Object_GetCenter = void(__cdecl*)(uint32_t* FEObject, float* PositionX, float* PositionY);
using tFE_Object_SetCenter = void(__cdecl*)(uint32_t* FEObject, float PositionX, float PositionY);

static tFEObject_FindObject FEObject_FindObject = reinterpret_cast<tFEObject_FindObject>(0x00524850);
static tFE_Object_GetCenter FE_Object_GetCenter = reinterpret_cast<tFE_Object_GetCenter>(0x00524EE0);
static tFE_Object_SetCenter FE_Object_SetCenter = reinterpret_cast<tFE_Object_SetCenter>(0x00525050);

// Hash grup utama pada package HUD (HUD_SingleRace.fng & HUD_Drag.fng)
constexpr unsigned int HASH_LEFT_GROUP  = 0x1603009E; // Berisi Minimap / Radar
constexpr unsigned int HASH_RIGHT_GROUP = 0x5D0101F1; // Berisi Speedometer, Tachometer, Gear, NOS, Speedbreaker

// Nama-nama package HUD gameplay yang umum digunakan di NFS MW 2005
static const char* kHudPackages[] = {
    "HUD_SingleRace.fng",
    "HUD_Drag.fng"
};

// ============================================================================
// 2. STRUKTUR KONFIGURASI (.INI) & STATE GLOBAL
// ============================================================================
struct HudConfig {
    bool enabled = true;

    // Offset relatif (dalam koordinat virtual FEng 640x480).
    // Nilai Y negatif menggeser elemen ke ATAS layar; nilai Y positif ke BAWAH.
    // Default -280.0f menempatkan Minimap/Speedo di area atas tanpa menabrak Lap/Time di pojok paling atas.
    float minimapOffsetX = 0.0f;
    float minimapOffsetY = -280.0f;

    float speedoOffsetX  = 0.0f;
    float speedoOffsetY  = -280.0f;
};

static HudConfig g_cfg;
static int32_t*  g_pGameState   = nullptr;
static bool      g_hudApplied   = false;

// Pointer fungsi asli MiniMainLoop untuk MinHook
using tMiniMainLoop = void(__cdecl*)();
static tMiniMainLoop oMiniMainLoop = nullptr;

// ============================================================================
// 3. HELPER: PATTERN SCANNER & PEMBACA KONFIGURASI INI
// ============================================================================
// Mencari byte pattern di dalam modul utama (speed.exe)
static uintptr_t PatternScan(const char* pattern, const char* mask) {
    HMODULE hModule = GetModuleHandleA(nullptr);
    if (!hModule) return 0;

    auto* dosHeader = reinterpret_cast<PIMAGE_DOS_HEADER>(hModule);
    auto* ntHeaders = reinterpret_cast<PIMAGE_NT_HEADERS>(
        reinterpret_cast<uint8_t*>(hModule) + dosHeader->e_lfanew);

    uintptr_t base = reinterpret_cast<uintptr_t>(hModule);
    uintptr_t size = ntHeaders->OptionalHeader.SizeOfImage;
    size_t patternLen = std::strlen(mask);

    for (uintptr_t i = 0; i <= size - patternLen; ++i) {
        bool found = true;
        for (size_t j = 0; j < patternLen; ++j) {
            if (mask[j] != '?' && *reinterpret_cast<uint8_t*>(base + i + j) != static_cast<uint8_t>(pattern[j])) {
                found = false;
                break;
            }
        }
        if (found) return base + i;
    }
    return 0;
}

// Membaca nilai float dari file .ini dengan fallback default yang aman
static float ReadIniFloat(const char* section, const char* key, float defaultVal, const char* iniPath) {
    char buf[64] = { 0 };
    GetPrivateProfileStringA(section, key, "", buf, sizeof(buf), iniPath);
    if (buf[0] == '\0') return defaultVal;
    try {
        return std::stof(buf);
    } catch (...) {
        return defaultVal;
    }
}

static void LoadConfig(HMODULE hMod) {
    char dllPath[MAX_PATH] = { 0 };
    GetModuleFileNameA(hMod, dllPath, MAX_PATH);

    // Ganti ekstensi .asi menjadi .ini di folder yang sama (misal: scripts\NFSMWTopHUD.ini)
    std::string iniPath(dllPath);
    size_t dotPos = iniPath.find_last_of('.');
    if (dotPos != std::string::npos) {
        iniPath = iniPath.substr(0, dotPos) + ".ini";
    } else {
        iniPath += ".ini";
    }

    g_cfg.enabled        = GetPrivateProfileIntA("MAIN", "Enabled", 1, iniPath.c_str()) != 0;
    g_cfg.minimapOffsetX = ReadIniFloat("MINIMAP", "OffsetX", 0.0f, iniPath.c_str());
    g_cfg.minimapOffsetY = ReadIniFloat("MINIMAP", "OffsetY", -280.0f, iniPath.c_str());
    g_cfg.speedoOffsetX  = ReadIniFloat("SPEEDOMETER", "OffsetX", 0.0f, iniPath.c_str());
    g_cfg.speedoOffsetY  = ReadIniFloat("SPEEDOMETER", "OffsetY", -280.0f, iniPath.c_str());
}

// ============================================================================
// 4. LOGIKA INTI: MEMINDAHKAN ELEMEN HUD KE ATAS LAYAR
// ============================================================================
static bool TryRepositionHUD() {
    bool anyFound = false;

    for (const char* pkgName : kHudPackages) {
        // Cari grup Minimap (kiri)
        auto* leftGroup = reinterpret_cast<uint32_t*>(FEObject_FindObject(pkgName, HASH_LEFT_GROUP));
        if (leftGroup) {
            float curX = 0.0f, curY = 0.0f;
            FE_Object_GetCenter(leftGroup, &curX, &curY);
            FE_Object_SetCenter(leftGroup, curX + g_cfg.minimapOffsetX, curY + g_cfg.minimapOffsetY);
            anyFound = true;
        }

        // Cari grup Speedometer / Tachometer / NOS (kanan)
        auto* rightGroup = reinterpret_cast<uint32_t*>(FEObject_FindObject(pkgName, HASH_RIGHT_GROUP));
        if (rightGroup) {
            float curX = 0.0f, curY = 0.0f;
            FE_Object_GetCenter(rightGroup, &curX, &curY);
            FE_Object_SetCenter(rightGroup, curX + g_cfg.speedoOffsetX, curY + g_cfg.speedoOffsetY);
            anyFound = true;
        }
    }

    return anyFound;
}

// Hook yang berjalan setiap frame di loop utama game
static void __cdecl HookedMiniMainLoop() {
    // Panggil fungsi asli game terlebih dahulu
    if (oMiniMainLoop) {
        oMiniMainLoop();
    }

    if (!g_cfg.enabled || !g_pGameState) return;

    // GameState == 6 menandakan sedang berada di mode balapan / Free Roam aktif
    if (*g_pGameState == 6) {
        if (!g_hudApplied) {
            // Hanya tandai selesai jika objek HUD sudah benar-benar dimuat di memori
            if (TryRepositionHUD()) {
                g_hudApplied = true;
            }
        }
    } else {
        // Reset flag saat kembali ke menu atau loading screen agar tidak menyentuh pointer lama
        g_hudApplied = false;
    }
}

// ============================================================================
// 5. INISIALISASI HOOK & DLL ENTRY POINT
// ============================================================================
static DWORD WINAPI InitThread(LPVOID lpParam) {
    HMODULE hMod = reinterpret_cast<HMODULE>(lpParam);
    LoadConfig(hMod);

    if (!g_cfg.enabled) {
        return 0;
    }

    // 1. Cari alamat nGameState (pattern: 83 3D ?? ?? ?? ?? 06 ?? ?? A1)
    uintptr_t statePattern = PatternScan("\x83\x3D\x00\x00\x00\x00\x06\x00\x00\xA1", "xx????x??x");
    if (statePattern) {
        g_pGameState = *reinterpret_cast<int32_t**>(statePattern + 2);
    }

    // 2. Cari call site MiniMainLoop (pattern: E8 ?? ?? ?? ?? 38 1D ?? ?? ?? ?? 75 ?? 8B 0D)
    uintptr_t loopCall = PatternScan(
        "\xE8\x00\x00\x00\x00\x38\x1D\x00\x00\x00\x00\x75\x00\x8B\x0D",
        "x????xx????x?xx"
    );

    if (loopCall && g_pGameState) {
        // Hitung alamat fungsi tujuan dari instruksi CALL rel32 (E8)
        int32_t relOffset = *reinterpret_cast<int32_t*>(loopCall + 1);
        uintptr_t targetAddr = loopCall + 5 + relOffset;

        if (MH_Initialize() == MH_OK) {
            if (MH_CreateHook(reinterpret_cast<LPVOID>(targetAddr),
                              reinterpret_cast<LPVOID>(&HookedMiniMainLoop),
                              reinterpret_cast<LPVOID*>(&oMiniMainLoop)) == MH_OK) {
                MH_EnableHook(reinterpret_cast<LPVOID>(targetAddr));
            }
        }
    }

    return 0;
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD ul_reason_for_call, LPVOID lpReserved) {
    if (ul_reason_for_call == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(hModule);
        HANDLE hThread = CreateThread(nullptr, 0, InitThread, hModule, 0, nullptr);
        if (hThread) {
            CloseHandle(hThread);
        }
    } else if (ul_reason_for_call == DLL_PROCESS_DETACH) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
    }
    return TRUE;
}
