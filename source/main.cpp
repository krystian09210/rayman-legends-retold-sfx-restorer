// RLR-SFX-Restore
// In-memory gameplay SFX replacement for Rayman Legends Retold.
//
// The mod hooks the Wwise core PostEvent entry, resolves mapped gameplay
// events to original Rayman Legends (2013) .ckd samples stored in the user's
// own 2013 installation, decodes MS-ADPCM in-process and plays them through
// WASAPI (with a waveOut fallback). No audio data is embedded in this DLL and
// nothing on disk is modified.
//
// Hook targets are RVAs from the current (Title Update 2) executable. The
// loader verifies/provides them through RLMod_ResolveTarget + RLMod_Hook.

#include <windows.h>
#include <mmsystem.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "legends_ipk.h"
#include "mapping_tables.h"

using namespace rlrsfx;

namespace {

HMODULE g_hmod = nullptr;

// ---------------------------------------------------------------------------
// Loader bindings (resolved dynamically from version.dll)
// ---------------------------------------------------------------------------
typedef uintptr_t (*FnGetGameBase)();
typedef uintptr_t (*FnResolveTarget)(const char*, uintptr_t, const void*, size_t);
typedef bool (*FnHook)(void*, void*, void**);
typedef void (*FnLog)(const char*, const char*, ...);

FnResolveTarget g_resolveTarget = nullptr;
FnHook g_hook = nullptr;
FnLog g_log = nullptr;

void Log(const char* fmt, ...) {
    if (!g_log) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    g_log("RLR_SFX", "%s", buf);
}

// ---------------------------------------------------------------------------
// Wwise hook targets (Title Update 2 RVAs)
// ---------------------------------------------------------------------------
constexpr uintptr_t RVA_POST_EVENT = 0x49DEA40;
constexpr uintptr_t RVA_SET_SWITCH = 0x49E5990;
constexpr uintptr_t RVA_STOP_PLAYING_ID = 0x49E1EA0;
constexpr uintptr_t RVA_STOP_ALL = 0x49E1E50;
constexpr uintptr_t RVA_EXEC_ACTION = 0x49E0B20;

const uint8_t PROLOGUE_POST_EVENT[] = {
    0x48, 0x89, 0x5c, 0x24, 0x10, 0x48, 0x89, 0x6c, 0x24, 0x18,
    0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x57, 0x48, 0x83, 0xec, 0x30};
const uint8_t PROLOGUE_SET_SWITCH[] = {
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10,
    0x57, 0x48, 0x83, 0xec, 0x20, 0x80, 0x3d, 0x36, 0x3a, 0x3a, 0x04, 0x00};
const uint8_t PROLOGUE_STOP_PLAYING_ID[] = {
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10,
    0x57, 0x48, 0x83, 0xec, 0x20, 0x80, 0x3d, 0x26, 0x75, 0x3a, 0x04, 0x00};
const uint8_t PROLOGUE_STOP_ALL[] = {
    0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x80, 0x3d, 0x7f, 0x75,
    0x3a, 0x04, 0x00, 0x48, 0x8b, 0xd9, 0x74, 0x2c, 0xe8, 0xb9};
const uint8_t PROLOGUE_EXEC_ACTION[] = {
    0x48, 0x89, 0x6c, 0x24, 0x18, 0x56, 0x41, 0x56, 0x41, 0x57,
    0x48, 0x83, 0xec, 0x20, 0x80, 0x3d, 0xa7, 0x88, 0x3a, 0x04};

typedef uint32_t(__fastcall* PostEventFn)(uint32_t eventID, uint64_t gameObjID,
                                          uint32_t flags, uint64_t callback,
                                          uint64_t a5, uint64_t a6, uint64_t a7);
typedef uint32_t(__fastcall* SetSwitchFn)(uint32_t groupID, uint32_t stateID,
                                          uint64_t gameObjID);
typedef void(__fastcall* StopPlayingIDFn)(uint32_t playingID, uint32_t transitionMs,
                                          uint32_t curve);
typedef void(__fastcall* StopAllFn)(uint64_t gameObjID);
typedef uint32_t(__fastcall* ExecActionFn)(uint32_t eventID, uint32_t actionType,
                                           uint64_t gameObjID, uint32_t transitionMs,
                                           uint32_t curve, uint32_t playingID);

PostEventFn g_origPostEvent = nullptr;
SetSwitchFn g_origSetSwitch = nullptr;
StopPlayingIDFn g_origStopPlayingID = nullptr;
StopAllFn g_origStopAll = nullptr;
ExecActionFn g_origExecAction = nullptr;

// ---------------------------------------------------------------------------
// Switch state (Char_Type / Gmat)
// ---------------------------------------------------------------------------
std::mutex g_stateMu;
std::unordered_map<uint64_t, uint32_t> g_charState;
std::unordered_map<uint64_t, uint32_t> g_gmatState;
uint32_t g_lastChar = 0;
uint32_t g_lastGmat = 0;

std::atomic<uint32_t> g_setSwitchLogs{0};
constexpr uint32_t kSetSwitchLogCap = 64;

void GetSwitchState(uint64_t gameObjID, uint32_t& charId, uint32_t& gmatId) {
    charId = 0;
    gmatId = 0;
    std::lock_guard<std::mutex> lk(g_stateMu);
    auto itc = g_charState.find(gameObjID);
    if (itc != g_charState.end()) {
        charId = itc->second;
    } else if (g_lastChar) {
        charId = g_lastChar;  // global switch fallback
    }
    auto itg = g_gmatState.find(gameObjID);
    if (itg != g_gmatState.end()) {
        gmatId = itg->second;
    } else if (g_lastGmat) {
        gmatId = g_lastGmat;
    }
}

// ---------------------------------------------------------------------------
// 2013 archive access + .ckd (MS-ADPCM) decoding
// ---------------------------------------------------------------------------
// Runtime output sample rate (48 kHz on the waveOut fallback, device mix rate
// on WASAPI). Set before the decode worker can pick up any job.
std::atomic<uint32_t> g_outRate{48000};

struct Sample {
    std::vector<int16_t> pcm;  // native channel count, at g_outRate
    uint32_t frames = 0;
    uint16_t channels = 0;
};

struct ArchiveSample {
    IpkEntry entry;
    uint8_t pack{};
};

struct Archives {
    FILE* ipk[2] = {nullptr, nullptr};
    ArchiveSample samples[kKeyCount] = {};
    bool triedDir = false;
    bool open = false;
};

Archives g_arch;  // touched only by the decode worker thread

bool FileExistsW(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring NormalizeDir(std::wstring s) {
    for (auto& c : s) {
        if (c == L'/') c = L'\\';
    }
    while (!s.empty() && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}

bool ValidLegendsDir(const std::wstring& dir) {
    return !dir.empty() && FileExistsW(dir + L"\\persistentLoading_PC.ipk") &&
           FileExistsW(dir + L"\\Bundle_PC.ipk");
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &out[0], n, nullptr, nullptr);
    return out;
}

std::wstring GetModuleDir() {
    wchar_t buf[32768];
    DWORD n = GetModuleFileNameW(g_hmod, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    if (n == 0) return std::wstring();
    std::wstring s(buf, n);
    size_t p = s.find_last_of(L"\\/");
    return p == std::wstring::npos ? std::wstring() : s.substr(0, p);
}

std::wstring ReadRegistryString(HKEY key, const wchar_t* subkey, const wchar_t* value) {
    wchar_t buffer[32768];
    DWORD size = sizeof(buffer);
    const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
    if (RegGetValueW(key, subkey, value, flags, nullptr, buffer, &size) != ERROR_SUCCESS) return {};
    return NormalizeDir(buffer);
}

std::wstring FindRegisteredLegendsDir(HKEY root, const wchar_t* keyPath, REGSAM view,
                                     const wchar_t* pathValue, const wchar_t* nameValue = nullptr) {
    HKEY games = nullptr;
    if (RegOpenKeyExW(root, keyPath, 0, KEY_READ | view, &games) != ERROR_SUCCESS) return {};
    std::wstring found;
    for (DWORD i = 0;; ++i) {
        wchar_t subkey[256];
        DWORD size = _countof(subkey);
        LSTATUS status = RegEnumKeyExW(games, i, subkey, &size, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_MORE_DATA) continue;
        if (status != ERROR_SUCCESS) break;
        if (nameValue && _wcsnicmp(ReadRegistryString(games, subkey, nameValue).c_str(),
                                 L"Rayman Legends", 14) != 0) continue;
        auto dir = ReadRegistryString(games, subkey, pathValue);
        if (ValidLegendsDir(dir)) {
            found = std::move(dir);
            break;
        }
    }
    RegCloseKey(games);
    return found;
}

std::wstring FindLauncherInstall() {
    constexpr wchar_t uninstall[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (REGSAM view : {KEY_WOW64_32KEY, KEY_WOW64_64KEY}) {
            auto dir = FindRegisteredLegendsDir(root, L"SOFTWARE\\Ubisoft\\Launcher\\Installs",
                                                view, L"InstallDir");
            if (!dir.empty()) return dir;
            dir = FindRegisteredLegendsDir(root, L"SOFTWARE\\GOG.com\\Games", view, L"path", L"gameName");
            if (!dir.empty()) return dir;
            dir = FindRegisteredLegendsDir(root, uninstall, view, L"InstallLocation", L"DisplayName");
            if (!dir.empty()) return dir;
        }
    }
    return {};
}

std::wstring WideFromUtf8(std::string_view text) {
    if (text.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                                        (int)text.size(), nullptr, 0);
    if (!size) return {};
    std::wstring result((size_t)size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
                        (int)text.size(), result.data(), size);
    return result;
}

std::wstring ReadOriginalGamePath(const std::wstring& iniPath) {
    // Win32 profile APIs handle UTF-16 and the Windows code page. Read UTF-8
    // explicitly so paths entered in modern editors retain non-ASCII characters.
    FILE* raw = nullptr;
    _wfopen_s(&raw, iniPath.c_str(), L"rb");
    std::unique_ptr<FILE, decltype(&fclose)> file(raw, fclose);
    if (!file) return {};
    std::string ini(64 * 1024, '\0');
    ini.resize(fread(ini.data(), 1, ini.size(), file.get()));
    std::wstring text = WideFromUtf8(ini);
    if (text.empty()) {
        wchar_t legacy[32768];
        GetPrivateProfileStringW(L"Paths", L"OriginalGamePath", L"", legacy, _countof(legacy), iniPath.c_str());
        return NormalizeDir(legacy);
    }
    if (text.front() == L'\uFEFF') text.erase(0, 1);
    bool inPaths = false;
    const auto trim = [](std::wstring_view value) {
        const auto first = value.find_first_not_of(L" \t\r");
        if (first == std::wstring_view::npos) return std::wstring_view{};
        return value.substr(first, value.find_last_not_of(L" \t\r") - first + 1);
    };
    for (std::wstring_view remaining(text); !remaining.empty();) {
        auto end = remaining.find(L'\n');
        auto line = trim(remaining.substr(0, end));
        remaining.remove_prefix(end == std::wstring_view::npos ? remaining.size() : end + 1);
        if (line.empty() || line.front() == L';' || line.front() == L'#') continue;
        if (line.front() == L'[') {
            inPaths = line.size() == 7 && _wcsnicmp(line.data(), L"[Paths]", 7) == 0;
            continue;
        }
        auto equals = line.find(L'=');
        auto key = trim(line.substr(0, equals));
        if (!inPaths || equals == std::wstring_view::npos ||
            key.size() != 16 || _wcsnicmp(key.data(), L"OriginalGamePath", 16) != 0) continue;
        auto value = trim(line.substr(equals + 1));
        if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"') {
            value = value.substr(1, value.size() - 2);
        }
        return NormalizeDir(std::wstring(value));
    }
    return {};
}

void AddLibraryCandidates(const std::wstring& library, std::vector<std::wstring>& out) {
    if (library.empty()) return;
    out.push_back(library + L"\\steamapps\\common\\Rayman Legends");
}

std::wstring FindLegendsDir() {
    // A configured folder takes precedence over launcher discovery.
    auto configured = ReadOriginalGamePath(GetModuleDir() + L"\\RLR_SFX_Restore.ini");
    if (ValidLegendsDir(configured)) return configured;
    if (!configured.empty()) Log("OriginalGamePath has no Rayman Legends IPKs: %s", Narrow(configured).c_str());
    wchar_t envBuf[32768];
    DWORD en = GetEnvironmentVariableW(L"RLR_SFX_2013_DIR", envBuf, _countof(envBuf));
    if (en > 0 && en < _countof(envBuf)) {
        std::wstring d = NormalizeDir(std::wstring(envBuf, en));
        if (ValidLegendsDir(d)) return d;
    }

    // 2. Sibling install: <common>\Rayman Legends Retold\mods -> <common>\Rayman Legends
    std::vector<std::wstring> cands;
    std::wstring modDir = GetModuleDir();
    size_t p = modDir.find_last_of(L"\\/");
    if (p != std::wstring::npos) {
        std::wstring retoldDir = modDir.substr(0, p);
        size_t q = retoldDir.find_last_of(L"\\/");
        if (q != std::wstring::npos) {
            cands.push_back(retoldDir.substr(0, q) + L"\\Rayman Legends");
        }
    }

    // 3. Steam registry + libraryfolders.vdf
    std::wstring steam = ReadRegistryString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath");
    if (!steam.empty()) {
        AddLibraryCandidates(steam, cands);
        std::wstring vdf = steam + L"\\steamapps\\libraryfolders.vdf";
        FILE* f = nullptr;
        if (_wfopen_s(&f, vdf.c_str(), L"rb") == 0 && f) {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (sz > 0 && sz < 4 * 1024 * 1024) {
                std::string text((size_t)sz, '\0');
                if (fread(&text[0], 1, (size_t)sz, f) != (size_t)sz) text.clear();
                size_t pos = 0;
                while ((pos = text.find("\"path\"", pos)) != std::string::npos) {
                    size_t q1 = text.find('"', pos + 6);
                    if (q1 == std::string::npos) break;
                    size_t q2 = text.find('"', q1 + 1);
                    if (q2 == std::string::npos) break;
                    std::string pathA = text.substr(q1 + 1, q2 - q1 - 1);
                    std::string unesc;
                    for (size_t i = 0; i < pathA.size(); ++i) {
                        if (pathA[i] == '\\' && i + 1 < pathA.size() && pathA[i + 1] == '\\') {
                            unesc.push_back('\\');
                            ++i;
                        } else {
                            unesc.push_back(pathA[i]);
                        }
                    }
                    AddLibraryCandidates(NormalizeDir(WideFromUtf8(unesc)), cands);
                    pos = q2 + 1;
                }
            }
            fclose(f);
        }
    }

    // 4. Common default locations.
    AddLibraryCandidates(L"C:\\Program Files (x86)\\Steam", cands);
    AddLibraryCandidates(L"C:\\Program Files\\Steam", cands);

    for (const auto& c : cands) {
        if (ValidLegendsDir(c)) return c;
    }
    return FindLauncherInstall();
}

// Called only from the decode worker thread.
bool EnsureArchives() {
    if (g_arch.open) return true;
    if (g_arch.triedDir) return false;
    g_arch.triedDir = true;
    std::wstring dir = FindLegendsDir();
    if (dir.empty()) {
        Log("2013 Rayman Legends install not found. Set [Paths] OriginalGamePath in RLR_SFX_Restore.ini.");
        return false;
    }

    using ArchiveFile = std::unique_ptr<FILE, decltype(&fclose)>;
    ArchiveFile files[] = {{nullptr, fclose}, {nullptr, fclose}};
    IpkIndex indexes[2];
    const wchar_t* names[] = {L"persistentLoading_PC.ipk", L"Bundle_PC.ipk"};
    for (uint8_t pack = 0; pack < 2; ++pack) {
        FILE* archive = nullptr;
        const auto path = dir + L"\\" + names[pack];
        if (_wfopen_s(&archive, path.c_str(), L"rb") != 0 || !archive) {
            Log("Could not open 2013 archive %s", Narrow(path).c_str());
            return false;
        }
        files[pack].reset(archive);
        if (!ReadIpkIndex(archive, indexes[pack])) {
            Log("Unsupported or damaged 2013 IPK index in %s", Narrow(path).c_str());
            return false;
        }
    }
    uint32_t found = 0;
    for (uint32_t key = 0; key < kKeyCount; ++key) {
        const auto& def = kKeys[key];
        for (uint8_t pack : {def.pack, uint8_t(def.pack ^ 1)}) {
            const auto entry = indexes[pack].find(def.path);
            if (entry == indexes[pack].end()) continue;
            g_arch.samples[key] = {entry->second, pack};
            ++found;
            break;
        }
    }
    Log("2013 archives: %s (%u/%u paths resolved)", Narrow(dir).c_str(), found, kKeyCount);
    if (!found) return false;
    for (uint8_t pack = 0; pack < 2; ++pack) g_arch.ipk[pack] = files[pack].release();
    g_arch.open = true;
    return true;
}

inline uint16_t RdU16(const uint8_t* p) { return (uint16_t)(p[0] | ((uint16_t)p[1] << 8)); }
inline uint32_t RdU32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
inline int16_t RdI16(const uint8_t* p) { return (int16_t)RdU16(p); }
inline int32_t Clamp16(int32_t v) { return v < -32768 ? -32768 : (v > 32767 ? 32767 : v); }

// Adaptive MS-ADPCM nibble decoder for one channel.
struct ChannelAdpcm {
    int32_t h1 = 0;
    int32_t h2 = 0;
    int32_t delta = 16;
    int32_t c0 = 256;
    int32_t c1 = 0;

    int16_t Nibble(int nib) {
        static const int32_t steps[16] = {230, 230, 230, 230, 307, 409, 512, 614,
                                          768, 614, 512, 409, 307, 230, 230, 230};
        int32_t sign = (nib >= 8) ? (nib - 16) : nib;
        int32_t predicted = (int32_t)((((int64_t)h1 * c0) + ((int64_t)h2 * c1)) >> 8);
        predicted = Clamp16(predicted + sign * delta);
        h2 = h1;
        h1 = predicted;
        int32_t nd = (steps[nib & 15] * delta) >> 8;
        delta = nd < 16 ? 16 : nd;
        return (int16_t)predicted;
    }
};

// Reads PCM16 or decodes MS-ADPCM from a 2013 RAKI .ckd, resampling only when required.
// Decoder math matches vgmstream's MS-ADPCM decoder bit-exactly.
std::shared_ptr<Sample> DecodeCkd(const std::vector<uint8_t>& d) {
    if (d.size() < 0x40 || memcmp(d.data() + 4, "RAKI", 4) != 0) return nullptr;
    uint32_t nchunks = RdU32(d.data() + 0x1c);
    if (nchunks == 0 || nchunks > 64 || 0x24 + (uint64_t)nchunks * 12 > d.size()) return nullptr;
    uint32_t fmtOff = 0, fmtSize = 0, dataOff = 0, dataSize = 0;
    for (uint32_t i = 0; i < nchunks; ++i) {
        const uint8_t* p = d.data() + 0x24 + (size_t)i * 12;
        uint32_t off = RdU32(p + 4), sz = RdU32(p + 8);
        if (memcmp(p, "fmt ", 4) == 0) { fmtOff = off; fmtSize = sz; }
        else if (memcmp(p, "data", 4) == 0) { dataOff = off; dataSize = sz; }
    }
    if (fmtSize < 16 || fmtOff > d.size() || fmtSize > d.size() - fmtOff ||
        dataOff > d.size() || dataSize == 0 || dataSize > d.size() - dataOff) return nullptr;
    const uint8_t* f = d.data() + fmtOff;
    const uint16_t tag = RdU16(f);
    const uint16_t ch = RdU16(f + 2);
    const uint32_t sr = RdU32(f + 4);
    const uint16_t blockAlign = RdU16(f + 12);
    const uint16_t bits = RdU16(f + 14);
    if ((ch != 1 && ch != 2) || sr < 8000 || sr > 192000) return nullptr;

    std::vector<int16_t> native;
    if (tag == 1) {
        if (bits != 16 || blockAlign != ch * sizeof(int16_t) || dataSize % blockAlign != 0) return nullptr;
        native.resize(dataSize / sizeof(int16_t));
        // PC RAKI and the Windows x64 target both use little-endian PCM.
        memcpy(native.data(), d.data() + dataOff, dataSize);
    } else {
        if (fmtSize < 22 || tag != 2 || bits != 4) return nullptr;
        uint16_t numCoef = RdU16(f + 20);
        if (numCoef == 0 || numCoef > 7 || 22 + (uint32_t)numCoef * 4 > fmtSize) {
            return nullptr;
        }
        int16_t coefs[7][2] = {};
        for (uint16_t i = 0; i < numCoef; ++i) {
            coefs[i][0] = RdI16(f + 22 + i * 4);
            coefs[i][1] = RdI16(f + 22 + i * 4 + 2);
        }
        if (blockAlign <= 7 * ch) return nullptr;
        uint32_t nblocks = dataSize / blockAlign;
        if (nblocks == 0) return nullptr;

        try {
            size_t perBlock = (size_t)((blockAlign - 7 * ch) * 2) + 2;
            native.reserve((size_t)nblocks * perBlock * ch);
        } catch (...) {
            return nullptr;
        }
        const uint8_t* p = d.data() + dataOff;
        for (uint32_t b = 0; b < nblocks; ++b) {
            const uint8_t* blk = p + (size_t)b * blockAlign;
            uint32_t q = 0;
            if (ch == 1) {
                ChannelAdpcm s;
                int pred = blk[0];
                if (pred < 0 || pred >= numCoef) return nullptr;
                s.c0 = coefs[pred][0];
                s.c1 = coefs[pred][1];
                s.delta = RdI16(blk + 1);
                if (s.delta < 16) s.delta = 16;
                int16_t h1 = RdI16(blk + 3);
                int16_t h2 = RdI16(blk + 5);
                s.h2 = h2;
                s.h1 = h1;
                native.push_back(h2);
                native.push_back(h1);
                q = 7;
                while (q < blockAlign) {
                    uint8_t byte = blk[q++];
                    native.push_back(s.Nibble(byte >> 4));
                    native.push_back(s.Nibble(byte & 0x0f));
                }
            } else {
                ChannelAdpcm l, r;
                int pl = blk[0], pr = blk[1];
                if (pl < 0 || pl >= numCoef || pr < 0 || pr >= numCoef) return nullptr;
                l.c0 = coefs[pl][0]; l.c1 = coefs[pl][1];
                r.c0 = coefs[pr][0]; r.c1 = coefs[pr][1];
                l.delta = RdI16(blk + 2);
                r.delta = RdI16(blk + 4);
                if (l.delta < 16) l.delta = 16;
                if (r.delta < 16) r.delta = 16;
                int16_t l1 = RdI16(blk + 6), r1 = RdI16(blk + 8);
                int16_t l2 = RdI16(blk + 10), r2 = RdI16(blk + 12);
                l.h2 = l2; l.h1 = l1;
                r.h2 = r2; r.h1 = r1;
                native.push_back(l2); native.push_back(r2);
                native.push_back(l1); native.push_back(r1);
                q = 14;
                while (q < blockAlign) {
                    uint8_t byte = blk[q++];
                    native.push_back(l.Nibble(byte >> 4));
                    native.push_back(r.Nibble(byte & 0x0f));
                }
            }
        }

    }

    uint32_t nativeFrames = (uint32_t)(native.size() / ch);
    if (nativeFrames == 0) return nullptr;
    const uint32_t outRate = g_outRate.load();
    uint32_t outFrames = (uint32_t)((double)nativeFrames * (double)outRate / (double)sr + 0.5);
    if (outFrames == 0) outFrames = 1;
    auto sample = std::make_shared<Sample>();
    sample->frames = outFrames;
    sample->channels = ch;
    if (sr == outRate) {
        sample->pcm = std::move(native);
        return sample;
    }
    try {
        sample->pcm.resize((size_t)outFrames * ch);
    } catch (...) {
        return nullptr;
    }

    // Windowed-sinc conversion is done once during preload. The integer
    // phase accumulator avoids cumulative position error and derives one
    // shared interpolation phase for both stereo channels.
    constexpr int phases = 128;
    constexpr int halfWidth = 8;
    constexpr int taps = 2 * halfWidth;
    constexpr double pi = 3.14159265358979323846;
    const double cutoff = (std::min)(1.0, (double)outRate / (double)sr);
    float filter[phases][taps];
    for (int phase = 0; phase < phases; ++phase) {
        const double fraction = (double)phase / phases;
        double total = 0;
        for (int tap = 0; tap < taps; ++tap) {
            const double offset = tap - halfWidth + 1 - fraction;
            const double angle = pi * cutoff * offset;
            const double sinc = std::abs(angle) < 1e-12 ? 1.0 : std::sin(angle) / angle;
            const double windowAngle = pi * offset / halfWidth;
            const double window = 0.42 + 0.5 * std::cos(windowAngle) + 0.08 * std::cos(2 * windowAngle);
            filter[phase][tap] = (float)(cutoff * sinc * window);
            total += filter[phase][tap];
        }
        for (float& tap : filter[phase]) tap = (float)(tap / total);
    }

    uint64_t position = 0;
    for (uint32_t i = 0; i < outFrames; ++i, position += sr) {
        const int center = (int)(position / outRate);
        const auto& weights = filter[(position % outRate) * phases / outRate];
        float sums[2] = {};
        for (int tap = 0; tap < taps; ++tap) {
            const int frame = std::clamp(center + tap - halfWidth + 1, 0, (int)nativeFrames - 1);
            const size_t index = (size_t)frame * ch;
            for (int c = 0; c < ch; ++c) sums[c] += (float)native[index + c] * weights[tap];
        }
        for (int c = 0; c < ch; ++c) {
            sample->pcm[(size_t)i * ch + c] = (int16_t)Clamp16((int32_t)std::lround(sums[c]));
        }
    }
    return sample;
}

// ---------------------------------------------------------------------------
// Read-only after preload completes. A mapped event can use native Retold audio
// until both the output and its replacement PCM are ready.
// ---------------------------------------------------------------------------
struct SoundGroups {
    bool player = true;
    bool enemies = true;
    bool world = true;
    bool ui = true;
    bool levelEndJingle = false;
    bool ambience = false;
    bool cinematics = false;

    bool Enabled(SoundGroup group) const {
        switch (group) {
            case SoundGroup::Player: return player;
            case SoundGroup::Enemies: return enemies;
            case SoundGroup::World: return world;
            case SoundGroup::Interface: return ui;
            case SoundGroup::LevelEndJingle: return levelEndJingle;
            case SoundGroup::Ambience: return ambience;
            case SoundGroup::Cinematics: return cinematics;
        }
        return false;
    }
};

SoundGroups g_groups;
std::unordered_map<uint32_t, bool> g_eventOverrides;

bool IsRuleEnabled(const RuleDef& rule) {
    const auto override = g_eventOverrides.find(rule.eventId);
    return override != g_eventOverrides.end() ? override->second : g_groups.Enabled(rule.group);
}

void LoadEventOverrides(const std::wstring& iniPath) {
    g_eventOverrides.clear();
    std::vector<wchar_t> entries(32768);
    const DWORD length = GetPrivateProfileSectionW(L"EventOverrides", entries.data(),
                                                  (DWORD)entries.size(), iniPath.c_str());
    if (length == entries.size() - 2) {
        Log("EventOverrides section too large");
        return;
    }
    for (const wchar_t* entry = entries.data(); *entry; entry += wcslen(entry) + 1) {
        if (*entry < L'0' || *entry > L'9') continue;
        wchar_t* end = nullptr;
        const unsigned long long id = wcstoull(entry, &end, 10);
        if (id > UINT32_MAX || *end != L'=') continue;
        const wchar_t* value = end + 1;
        if ((value[0] == L'0' || value[0] == L'1') && value[1] == L'\0') {
            g_eventOverrides[(uint32_t)id] = value[0] == L'1';
        }
    }
}
bool g_enabledKeys[kKeyCount] = {};
uint32_t g_enabledKeyCount = 0;
constexpr uint16_t kNoOverlay = UINT16_MAX;
std::shared_ptr<Sample> g_samples[kKeyCount];

void LoadSoundGroups(const std::wstring& iniPath) {
    constexpr wchar_t section[] = L"SoundGroups";
    g_groups.player = GetPrivateProfileIntW(section, L"Player", 1, iniPath.c_str()) != 0;
    g_groups.enemies = GetPrivateProfileIntW(section, L"Enemies", 1, iniPath.c_str()) != 0;
    g_groups.world = GetPrivateProfileIntW(section, L"World", 1, iniPath.c_str()) != 0;
    g_groups.ui = GetPrivateProfileIntW(section, L"Interface", 1, iniPath.c_str()) != 0;
    g_groups.levelEndJingle = GetPrivateProfileIntW(section, L"LevelEndJingle", 0, iniPath.c_str()) != 0;
    g_groups.ambience = GetPrivateProfileIntW(section, L"Ambience", 0, iniPath.c_str()) != 0;
    g_groups.cinematics = GetPrivateProfileIntW(section, L"Cinematics", 0, iniPath.c_str()) != 0;
    LoadEventOverrides(iniPath);
    memset(g_enabledKeys, 0, sizeof(g_enabledKeys));
    g_enabledKeyCount = 0;
    const auto enableKey = [](uint16_t key) {
        if (g_enabledKeys[key]) return;
        g_enabledKeys[key] = true;
        ++g_enabledKeyCount;
    };
    for (const RuleDef& rule : kRules) {
        if (!IsRuleEnabled(rule)) continue;
        for (uint32_t i = 0; i < rule.keyCount; ++i) enableKey(kRuleKeys[rule.keyStart + i]);
        if (rule.overlayKey != kNoOverlay) enableKey(rule.overlayKey);
    }
    Log("SoundGroups: Player=%d Enemies=%d World=%d Interface=%d LevelEndJingle=%d Ambience=%d Cinematics=%d",
        g_groups.player, g_groups.enemies, g_groups.world, g_groups.ui,
        g_groups.levelEndJingle, g_groups.ambience, g_groups.cinematics);
    Log("Event overrides: %zu (%u enabled samples)", g_eventOverrides.size(), g_enabledKeyCount);
}
std::atomic<bool> g_samplesReady{false};
std::atomic<uint32_t> g_decodeJobs{0};
std::atomic<float> g_gameGain{1.0f};
std::atomic<float> g_interfaceGain{1.0f};
std::atomic<float> g_ambienceGain{1.0f};
std::atomic<bool> g_outputReady{false};

enum class RtpcScope : uint32_t { Default, Global };
using QueryRtpcFn = uint32_t (*)(uint32_t, uint64_t, uint32_t, float&, RtpcScope&);
using QueryStateFn = uint32_t (*)(uint32_t, uint32_t&);
QueryStateFn g_queryState = nullptr;

uint32_t QueryGameLevel(uint32_t eventId) {
    if (!g_queryState ||
        !std::binary_search(std::begin(kLevelAwareEvents), std::end(kLevelAwareEvents), eventId)) return 0;
    uint32_t level = 0;
    return g_queryState(kLevelGroup, level) == 1 ? level : 0;
}

bool ReadGlobalRtpc(QueryRtpcFn query, uint32_t id, float& value) {
    constexpr uint32_t akSuccess = 1;
    constexpr uint64_t invalidGameObject = UINT64_MAX;
    RtpcScope scope = RtpcScope::Global;
    return query(id, invalidGameObject, 0, value, scope) == akSuccess &&
           (scope == RtpcScope::Global || scope == RtpcScope::Default) &&
           std::isfinite(value);
}

float GameSfxGain(float master, float sfx) {
    // TU2 Init bank: 0-100 drives the linear amplitude of the Master bus.
    // The SFX RTPC is applied at both the main character/SFX bus and its root.
    const float masterGain = std::clamp(master * 0.01f, 0.0f, 1.0f);
    const float sfxGain = std::clamp(sfx * 0.01f, 0.0f, 1.0f);
    return masterGain * sfxGain * sfxGain;
}

void FollowGameVolume() {
    HMODULE game = GetModuleHandleW(nullptr);
    auto initialized = reinterpret_cast<bool (*)()>(
        GetProcAddress(game, "?IsInitialized@SoundEngine@AK@@YA_NXZ"));
    auto query = reinterpret_cast<QueryRtpcFn>(GetProcAddress(game,
        "?GetRTPCValue@Query@SoundEngine@AK@@YA?AW4AKRESULT@@I_KIAEAMAEAW4RTPCValue_type@123@@Z"));
    if (!initialized || !query) {
        Log("Wwise volume query unavailable");
        return;
    }

    constexpr uint32_t menuMaster = 267173666u;
    constexpr uint32_t menuSfx = 1446328620u;
    constexpr uint32_t menuUi = 2728655905u;
    constexpr uint32_t menuAmbience = 2608897530u;
    float lastGain = -1.0f, lastUiGain = -1.0f, lastAmbienceGain = -1.0f;
    unsigned logCount = 0;
    while (g_outputReady.load(std::memory_order_acquire)) {
        float master = 100.0f, sfx = 100.0f;
        if (initialized() && ReadGlobalRtpc(query, menuMaster, master) &&
            ReadGlobalRtpc(query, menuSfx, sfx)) {
            const float gain = GameSfxGain(master, sfx);
            float ui = 100.0f, ambience = 100.0f;
            if (!ReadGlobalRtpc(query, menuUi, ui)) ui = 100.0f;
            if (!ReadGlobalRtpc(query, menuAmbience, ambience)) ambience = 100.0f;
            const float root = std::clamp(master * 0.01f, 0.0f, 1.0f) *
                               std::clamp(sfx * 0.01f, 0.0f, 1.0f);
            const float uiGain = root * std::clamp(ui * 0.01f, 0.0f, 1.0f);
            const float ambienceGain = root * std::clamp(ambience * 0.01f, 0.0f, 1.0f);
            if (gain != lastGain || uiGain != lastUiGain || ambienceGain != lastAmbienceGain) {
                g_gameGain.store(gain, std::memory_order_relaxed);
                g_interfaceGain.store(uiGain, std::memory_order_relaxed);
                g_ambienceGain.store(ambienceGain, std::memory_order_relaxed);
                lastGain = gain;
                lastUiGain = uiGain;
                lastAmbienceGain = ambienceGain;
                if (logCount++ < 15) {
                    Log("Wwise volume: master=%.1f sfx=%.1f ui=%.1f ambience=%.1f",
                        master, sfx, ui, ambience);
                }
            }
        }
        Sleep(100);
    }
}
uint32_t g_decodeFailLogs = 0;

std::shared_ptr<Sample> LoadSampleFromArchives(uint32_t keyIdx) {
    if (!EnsureArchives()) return nullptr;
    if (keyIdx >= kKeyCount) return nullptr;
    const auto& sampleEntry = g_arch.samples[keyIdx];
    const auto& entry = sampleEntry.entry;
    if (!entry.size) return nullptr;
    std::vector<uint8_t> raw;
    try {
        raw.resize(entry.size);
    } catch (...) {
        return nullptr;
    }
    FILE* f = g_arch.ipk[sampleEntry.pack];
    if (_fseeki64(f, (__int64)entry.offset, SEEK_SET) != 0 ||
        fread(raw.data(), 1, raw.size(), f) != raw.size()) {
        if (g_decodeFailLogs++ < 10) Log("IPK read failed for key %u", keyIdx);
        return nullptr;
    }
    auto sample = DecodeCkd(raw);
    if (!sample) {
        if (g_decodeFailLogs++ < 10) Log("ckd decode failed for key %u (%u bytes)", keyIdx, entry.size);
        return nullptr;
    }
    return sample;
}

DWORD WINAPI PreloadSamples(LPVOID) {
    try {
        if (!EnsureArchives()) return 0;
    } catch (const std::bad_alloc&) {
        Log("Could not index 2013 archives: out of memory");
        return 0;
    }
    const ULONGLONG start = GetTickCount64();
    size_t pcmBytes = 0;
    uint32_t loaded = 0;
    // Read each IPK in file order, also on systems where the games are on HDD.
    uint32_t order[kKeyCount];
    for (uint32_t i = 0; i < kKeyCount; ++i) order[i] = i;
    std::sort(order, order + kKeyCount, [](uint32_t a, uint32_t b) {
        const auto& left = g_arch.samples[a];
        const auto& right = g_arch.samples[b];
        return left.pack == right.pack ? left.entry.offset < right.entry.offset : left.pack < right.pack;
    });
    try {
        for (uint32_t key : order) {
            if (!g_enabledKeys[key]) continue;
            auto sample = LoadSampleFromArchives(key);
            if (!sample) continue;
            pcmBytes += sample->pcm.size() * sizeof(int16_t);
            g_samples[key] = std::move(sample);
            ++loaded;
        }
    } catch (const std::bad_alloc&) {
        Log("SFX preload stopped: out of memory");
    }
    for (FILE*& ipk : g_arch.ipk) {
        fclose(ipk);
        ipk = nullptr;
    }
    g_arch.open = false;
    g_decodeJobs.store(loaded);
    g_samplesReady.store(loaded != 0, std::memory_order_release);
    Log("SFX preload: %u/%u samples in %llu ms (%zu MiB PCM)",
        loaded, g_enabledKeyCount, (unsigned long long)(GetTickCount64() - start),
        pcmBytes / (1024 * 1024));
    if (loaded) FollowGameVolume();
    return 0;
}

// ---------------------------------------------------------------------------
// Audio playback engine
// ---------------------------------------------------------------------------
constexpr uint32_t kSyntheticMask = 0xFFF00000u;
constexpr uint32_t kSyntheticBase = 0xF1A00000u;
constexpr uint32_t kChargedSpinEvent = 3358150514u;
constexpr uint32_t kLoopFade = 48;          // ~1 ms at 48 kHz
constexpr size_t kMaxVoices = 192;

struct Voice {
    std::shared_ptr<Sample> sample;
    uint32_t keyIdx = 0;
    uint64_t pos = 0;
    uint32_t playingId = 0;
    uint32_t eventId = 0;
    uint64_t gameObjId = 0;
    bool loop = false;
    SoundGroup group = SoundGroup::World;
    bool paused = false;
    bool stopping = false;
    bool finished = false;
    uint32_t fadeTotal = 0;
    uint32_t fadeRemaining = 0;
    uint32_t loopFadeIn = 0;
};

std::mutex g_voiceMu;
std::vector<Voice> g_voices;
uint32_t g_pidCounter = 1;

static const GUID kSubtypePcm = {0x00000001, 0x0000, 0x0010,
                                 {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID kSubtypeFloat = {0x00000003, 0x0000, 0x0010,
                                   {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

struct AudioEngine {
    char wasapiErr[192] = {};
    char finalMsg[192] = {};

    // Output format (shared by both backends)
    uint32_t channels = 2;
    int fmtKind = 2;  // 1 = float32, 2 = pcm16, 3 = pcm32
    std::atomic<uint32_t> underruns{0};

    // WASAPI
    IMMDeviceEnumerator* en = nullptr;
    IMMDevice* dev = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    HANDLE audioEvent = nullptr;
    WAVEFORMATEX* mixFmt = nullptr;
    UINT32 bufFrames = 0;

    // waveOut fallback
    HMODULE winmm = nullptr;
    typedef MMRESULT(WINAPI* FnOpen)(HWAVEOUT*, UINT, LPWAVEFORMATEX, DWORD_PTR, DWORD_PTR, DWORD);
    typedef MMRESULT(WINAPI* FnPrepare)(HWAVEOUT, LPWAVEHDR, UINT);
    typedef MMRESULT(WINAPI* FnWrite)(HWAVEOUT, LPWAVEHDR, UINT);
    typedef MMRESULT(WINAPI* FnReset)(HWAVEOUT);
    typedef MMRESULT(WINAPI* FnClose)(HWAVEOUT);
    typedef MMRESULT(WINAPI* FnUnprepare)(HWAVEOUT, LPWAVEHDR, UINT);
    FnOpen fnOpen = nullptr;
    FnPrepare fnPrepare = nullptr;
    FnWrite fnWrite = nullptr;
    FnReset fnReset = nullptr;
    FnClose fnClose = nullptr;
    FnUnprepare fnUnprepare = nullptr;
    static constexpr int kNumWaveBufs = 3;
    static constexpr uint32_t kWaveBufFrames = 240;  // 5 ms at 48 kHz
    HWAVEOUT hwo = nullptr;
    WAVEHDR hdr[kNumWaveBufs] = {};
    int16_t pcm[kNumWaveBufs][kWaveBufFrames * 2] = {};

    std::vector<int32_t> acc;
    std::vector<int32_t> interfaceAcc;
    std::vector<int32_t> ambienceAcc;
    float previousGain = 1.0f;
    float previousInterfaceGain = 1.0f;
    float previousAmbienceGain = 1.0f;

    bool InitWasapi();
    bool InitWaveOut();
    void ThreadMain();
    HRESULT RunWasapi();
    MMRESULT RunWaveOut();
    void MixAcc(int32_t* effects, int32_t* interfaceEffects, int32_t* ambienceEffects, uint32_t frames);
    void RenderDevice(uint8_t* dst, uint32_t frames);

    static DWORD WINAPI ThreadEntry(LPVOID p) {
        ((AudioEngine*)p)->ThreadMain();
        return 0;
    }
};

AudioEngine g_audio;

void AudioEngine::MixAcc(int32_t* effects, int32_t* interfaceEffects, int32_t* ambienceEffects, uint32_t frames) {
    std::fill_n(effects, frames * 2, 0);
    std::fill_n(interfaceEffects, frames * 2, 0);
    std::fill_n(ambienceEffects, frames * 2, 0);
    std::lock_guard<std::mutex> lk(g_voiceMu);
    for (auto it = g_voices.begin(); it != g_voices.end();) {
        Voice& v = *it;
        if (v.finished) {
            it = g_voices.erase(it);
            continue;
        }
        if (v.paused) { ++it; continue; }
        int32_t* out = effects;
        if (v.group == SoundGroup::Interface) out = interfaceEffects;
        if (v.group == SoundGroup::Ambience) out = ambienceEffects;
        const int16_t* pcmData = v.sample->pcm.data();
        const uint64_t n = v.sample->frames;
        const uint16_t sampleChannels = v.sample->channels;
        for (uint32_t i = 0; i < frames; ++i) {
            if (v.pos >= n) {
                if (v.loop && n > 0) {
                    v.pos = 0;
                    v.loopFadeIn = kLoopFade;
                } else {
                    v.finished = true;
                    break;
                }
            }
            const size_t sampleIndex = (size_t)v.pos * sampleChannels;
            int32_t l = pcmData[sampleIndex];
            int32_t r = pcmData[sampleIndex + sampleChannels - 1];
            if (v.loop && n > 2 * kLoopFade) {
                int64_t g = 32768;
                if (v.pos >= n - kLoopFade) {
                    g = (int64_t)(n - v.pos) * 32768 / (int64_t)kLoopFade;
                } else if (v.loopFadeIn > 0) {
                    --v.loopFadeIn;
                    g = (int64_t)(kLoopFade - v.loopFadeIn) * 32768 / (int64_t)kLoopFade;
                }
                l = (int32_t)(((int64_t)l * g) >> 15);
                r = (int32_t)(((int64_t)r * g) >> 15);
            }
            if (v.stopping && v.fadeTotal > 0) {
                if (v.fadeRemaining == 0) {
                    v.finished = true;
                    break;
                }
                l = (int32_t)((int64_t)l * v.fadeRemaining / (int64_t)v.fadeTotal);
                r = (int32_t)((int64_t)r * v.fadeRemaining / (int64_t)v.fadeTotal);
                --v.fadeRemaining;
            }
            out[i * 2] += l;
            out[i * 2 + 1] += r;
            ++v.pos;
        }
        if (v.finished) {
            it = g_voices.erase(it);
        } else {
            ++it;
        }
    }
}

void AudioEngine::RenderDevice(uint8_t* dst, uint32_t frames) {
    if (frames == 0) return;
    MixAcc(acc.data(), interfaceAcc.data(), ambienceAcc.data(), frames);
    const float targetGain = g_gameGain.load(std::memory_order_relaxed);
    const float firstGain = previousGain;
    const float gainStep = (targetGain - firstGain) / (float)frames;
    previousGain = targetGain;
    const float uiTargetGain = g_interfaceGain.load(std::memory_order_relaxed);
    const float firstUiGain = previousInterfaceGain;
    const float uiGainStep = (uiTargetGain - firstUiGain) / (float)frames;
    previousInterfaceGain = uiTargetGain;
    const float ambienceTargetGain = g_ambienceGain.load(std::memory_order_relaxed);
    const float firstAmbienceGain = previousAmbienceGain;
    const float ambienceGainStep = (ambienceTargetGain - firstAmbienceGain) / (float)frames;
    previousAmbienceGain = ambienceTargetGain;
    const uint32_t ch = channels;
    const uint32_t bytesPerChannel = fmtKind == 2 ? 2 : 4;
    memset(dst, 0, (size_t)frames * ch * bytesPerChannel);
    for (uint32_t i = 0; i < frames; ++i) {
        const float gain = firstGain + (float)(i + 1) * gainStep;
        const float uiGain = firstUiGain + (float)(i + 1) * uiGainStep;
        const float ambienceGain = firstAmbienceGain + (float)(i + 1) * ambienceGainStep;
        const auto mixed = [&](size_t channel) {
            return std::clamp((float)acc[channel] * gain +
                              (float)interfaceAcc[channel] * uiGain +
                              (float)ambienceAcc[channel] * ambienceGain, -32768.0f, 32767.0f);
        };
        const float left = mixed(i * 2);
        const float right = mixed(i * 2 + 1);
        const size_t out = (size_t)i * ch;
        if (fmtKind == 1) {
            auto* output = (float*)dst;
            output[out] = left / 32768.0f;
            output[out + 1] = right / 32768.0f;
        } else if (fmtKind == 2) {
            auto* output = (int16_t*)dst;
            output[out] = (int16_t)left;
            output[out + 1] = (int16_t)right;
        } else {
            auto* output = (int32_t*)dst;
            output[out] = (int32_t)(left * 65536.0f);
            output[out + 1] = (int32_t)(right * 65536.0f);
        }
    }
}

bool AudioEngine::InitWasapi() {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI CoInitializeEx 0x%08X", (unsigned)hr);
        return false;
    }
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), (void**)&en);
    if (FAILED(hr) || !en) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI CoCreateInstance 0x%08X", (unsigned)hr);
        return false;
    }
    hr = en->GetDefaultAudioEndpoint(eRender, eConsole, &dev);
    if (FAILED(hr) || !dev) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI no default render endpoint 0x%08X", (unsigned)hr);
        return false;
    }
    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&client);
    if (FAILED(hr) || !client) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI Activate 0x%08X", (unsigned)hr);
        return false;
    }
    hr = client->GetMixFormat(&mixFmt);
    if (FAILED(hr) || !mixFmt) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI GetMixFormat 0x%08X", (unsigned)hr);
        return false;
    }
    uint32_t sr = mixFmt->nSamplesPerSec;
    uint32_t nch = mixFmt->nChannels;
    uint16_t tag = mixFmt->wFormatTag;
    uint16_t bits = mixFmt->wBitsPerSample;
    if (tag == WAVE_FORMAT_EXTENSIBLE && mixFmt->cbSize >= 22) {
        const WAVEFORMATEXTENSIBLE* ext = (const WAVEFORMATEXTENSIBLE*)mixFmt;
        if (IsEqualGUID(ext->SubFormat, kSubtypeFloat)) tag = WAVE_FORMAT_IEEE_FLOAT;
        else if (IsEqualGUID(ext->SubFormat, kSubtypePcm)) tag = WAVE_FORMAT_PCM;
        if (ext->Samples.wValidBitsPerSample != 0 && ext->Samples.wValidBitsPerSample != bits) {
            tag = 0;  // unusual container, use the safe waveOut fallback
        }
    }
    if (tag == WAVE_FORMAT_IEEE_FLOAT && bits == 32) fmtKind = 1;
    else if (tag == WAVE_FORMAT_PCM && bits == 16) fmtKind = 2;
    else if (tag == WAVE_FORMAT_PCM && bits == 32) fmtKind = 3;
    else {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE,
                    "WASAPI unsupported mix format tag=%u bits=%u ch=%u", (unsigned)tag, (unsigned)bits, nch);
        return false;
    }
    if (nch < 2 || nch > 8 || sr < 8000 || sr > 192000) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE,
                    "WASAPI unusual mix format %u Hz %u ch", sr, nch);
        return false;
    }
    channels = nch;
    g_outRate.store(sr);
    audioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!audioEvent) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI event creation failed");
        return false;
    }
    // 20 ms shared-mode buffer gives low latency with enough scheduling margin.
    constexpr DWORD streamFlags = AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    IAudioClient3* lowLatency = nullptr;
    hr = client->QueryInterface(__uuidof(IAudioClient3), (void**)&lowLatency);
    if (SUCCEEDED(hr)) {
        UINT32 normal = 0, quantum = 0, minimum = 0, maximum = 0;
        hr = lowLatency->GetSharedModeEnginePeriod(mixFmt, &normal, &quantum, &minimum, &maximum);
        if (SUCCEEDED(hr) && quantum != 0) {
            // Aim for a period of at least 5 ms, bounded by the device default.
            UINT32 preferred = ((sr / 200 + quantum - 1) / quantum) * quantum;
            UINT32 period = (std::min)(normal, (std::max)(minimum, preferred));
            hr = lowLatency->InitializeSharedAudioStream(streamFlags, period, mixFmt, nullptr);
        } else {
            hr = E_FAIL;
        }
        lowLatency->Release();
    }
    if (FAILED(hr)) {
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, streamFlags, 0, 0, mixFmt, nullptr);
    }
    if (FAILED(hr)) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI Initialize 0x%08X", (unsigned)hr);
        return false;
    }
    hr = client->SetEventHandle(audioEvent);
    if (FAILED(hr)) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI SetEventHandle 0x%08X", (unsigned)hr);
        return false;
    }
    hr = client->GetBufferSize(&bufFrames);
    if (FAILED(hr) || bufFrames == 0) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI GetBufferSize 0x%08X", (unsigned)hr);
        return false;
    }
    hr = client->GetService(__uuidof(IAudioRenderClient), (void**)&render);
    if (FAILED(hr) || !render) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI GetService 0x%08X", (unsigned)hr);
        return false;
    }
    BYTE* silence = nullptr;
    hr = render->GetBuffer(bufFrames, &silence);
    if (SUCCEEDED(hr)) hr = render->ReleaseBuffer(bufFrames, AUDCLNT_BUFFERFLAGS_SILENT);
    if (SUCCEEDED(hr)) hr = client->Start();
    if (FAILED(hr)) {
        _snprintf_s(wasapiErr, sizeof(wasapiErr), _TRUNCATE, "WASAPI Start 0x%08X", (unsigned)hr);
        return false;
    }
    const char* kind = fmtKind == 1 ? "float32" : (fmtKind == 2 ? "pcm16" : "pcm32");
    _snprintf_s(finalMsg, sizeof(finalMsg), _TRUNCATE,
                "WASAPI shared output started (%u Hz, %u ch, %s, %u-frame buffer)",
                sr, nch, kind, (unsigned)bufFrames);
    return true;
}

bool AudioEngine::InitWaveOut() {
    channels = 2;
    fmtKind = 2;
    g_outRate.store(48000);
    winmm = LoadLibraryW(L"winmm.dll");
    if (!winmm) {
        _snprintf_s(finalMsg, sizeof(finalMsg), _TRUNCATE, "winmm.dll load failed");
        return false;
    }
    fnOpen = (FnOpen)GetProcAddress(winmm, "waveOutOpen");
    fnPrepare = (FnPrepare)GetProcAddress(winmm, "waveOutPrepareHeader");
    fnWrite = (FnWrite)GetProcAddress(winmm, "waveOutWrite");
    fnReset = (FnReset)GetProcAddress(winmm, "waveOutReset");
    fnClose = (FnClose)GetProcAddress(winmm, "waveOutClose");
    fnUnprepare = (FnUnprepare)GetProcAddress(winmm, "waveOutUnprepareHeader");
    if (!fnOpen || !fnPrepare || !fnWrite || !fnReset || !fnClose || !fnUnprepare) {
        _snprintf_s(finalMsg, sizeof(finalMsg), _TRUNCATE, "waveOut exports unavailable");
        return false;
    }
    WAVEFORMATEX wf = {};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 48000;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = 48000 * 4;
    wf.cbSize = 0;
    MMRESULT mr = fnOpen(&hwo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR) {
        _snprintf_s(finalMsg, sizeof(finalMsg), _TRUNCATE, "waveOutOpen failed: %u", (unsigned)mr);
        return false;
    }
    for (int i = 0; i < kNumWaveBufs; ++i) {
        memset(&hdr[i], 0, sizeof(hdr[i]));
        memset(pcm[i], 0, sizeof(pcm[i]));
        hdr[i].lpData = (LPSTR)pcm[i];
        hdr[i].dwBufferLength = sizeof(pcm[i]);
        mr = fnPrepare(hwo, &hdr[i], sizeof(WAVEHDR));
        if (mr != MMSYSERR_NOERROR) {
            _snprintf_s(finalMsg, sizeof(finalMsg), _TRUNCATE, "waveOutPrepareHeader failed: %u", (unsigned)mr);
            return false;
        }
        mr = fnWrite(hwo, &hdr[i], sizeof(WAVEHDR));
        if (mr != MMSYSERR_NOERROR) {
            _snprintf_s(finalMsg, sizeof(finalMsg), _TRUNCATE, "waveOutWrite failed: %u", (unsigned)mr);
            return false;
        }
    }
    _snprintf_s(finalMsg, sizeof(finalMsg), _TRUNCATE,
                "waveOut fallback output started (48 kHz stereo pcm16, %d x 5 ms buffers)",
                kNumWaveBufs);
    return true;
}

HRESULT AudioEngine::RunWasapi() {
    for (;;) {
        DWORD w = WaitForSingleObject(audioEvent, 1000);
        if (w == WAIT_FAILED) return HRESULT_FROM_WIN32(GetLastError());
        UINT32 padding = 0;
        HRESULT hr = client->GetCurrentPadding(&padding);
        if (FAILED(hr)) return hr;
        if (w != WAIT_OBJECT_0 || padding >= bufFrames) continue;
        if (padding == 0) underruns.fetch_add(1, std::memory_order_relaxed);
        UINT32 avail = bufFrames - padding;
        BYTE* data = nullptr;
        hr = render->GetBuffer(avail, &data);
        if (FAILED(hr)) return hr;
        RenderDevice(data, avail);
        hr = render->ReleaseBuffer(avail, 0);
        if (FAILED(hr)) return hr;
    }
}

MMRESULT AudioEngine::RunWaveOut() {
    for (;;) {
        bool any = false;
        for (int i = 0; i < kNumWaveBufs; ++i) {
            if (!(hdr[i].dwFlags & WHDR_DONE)) continue;
            RenderDevice((uint8_t*)pcm[i], kWaveBufFrames);
            MMRESULT result = fnWrite(hwo, &hdr[i], sizeof(WAVEHDR));
            if (result != MMSYSERR_NOERROR) return result;
            any = true;
        }
        if (!any) Sleep(1);
    }
}

void AudioEngine::ThreadMain() {
    const bool useWasapi = InitWasapi();
    if (wasapiErr[0]) Log("%s", wasapiErr);
    if (!useWasapi && !InitWaveOut()) {
        Log("Audio output unavailable: %s", finalMsg);
        return;
    }
    const size_t mixerSamples = (size_t)(useWasapi ? bufFrames : kWaveBufFrames) * 2;
    acc.resize(mixerSamples);
    interfaceAcc.resize(mixerSamples);
    ambienceAcc.resize(mixerSamples);
    g_voices.reserve(kMaxVoices);
    g_outputReady.store(true, std::memory_order_release);
    HANDLE preload = CreateThread(nullptr, 0, PreloadSamples, nullptr, 0, nullptr);
    if (preload) CloseHandle(preload);
    else Log("Could not start SFX preload thread");
    Log("%s", finalMsg);
    if (!useWasapi) timeBeginPeriod(1);
    DWORD taskIndex = 0;
    HANDLE audioTask = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
    const unsigned long error = useWasapi ? (unsigned long)RunWasapi() : RunWaveOut();
    if (audioTask) AvRevertMmThreadCharacteristics(audioTask);
    g_outputReady.store(false, std::memory_order_release);
    if (!useWasapi) timeEndPeriod(1);
    Log("Audio output stopped (0x%08lX); using Retold audio", error);
}

// ---------------------------------------------------------------------------
// Voice management
// ---------------------------------------------------------------------------
bool IsSyntheticId(uint32_t id) { return (id & kSyntheticMask) == kSyntheticBase; }

uint32_t NextSyntheticId() {
    uint32_t id = kSyntheticBase | (g_pidCounter++ & 0x000FFFFFu);
    if (id == kSyntheticBase) id = kSyntheticBase | (g_pidCounter++ & 0x000FFFFFu);
    return id;
}

void BeginStopLocked(Voice& v, uint32_t transitionMs) {
    if (v.finished || v.stopping) return;
    if (v.paused) v.paused = false;
    // Retold can post a 100-second transition on release of the charged spin.
    // The dry 2013 loop should end at release, with a short de-click fade.
    if (v.eventId == kChargedSpinEvent && transitionMs > 10) transitionMs = 10;
    uint32_t frames;
    if (transitionMs > 0) {
        if (transitionMs > 3000) transitionMs = 3000;
        frames = (uint32_t)((uint64_t)transitionMs * g_outRate.load() / 1000ull);
    } else {
        // Click-free minimum: ~3 ms fade even for "immediate" Wwise stops.
        frames = g_outRate.load() / 330u;
    }
    if (frames < 1) frames = 1;
    v.fadeTotal = frames;
    v.fadeRemaining = frames;
    v.stopping = true;
}

void ApplyActionToVoiceLocked(Voice& v, uint32_t action, uint32_t transitionMs) {
    switch (action) {
        case 0:  // Stop
            BeginStopLocked(v, transitionMs);
            break;
        case 1:  // Pause
            if (!v.finished && !v.stopping) v.paused = true;
            break;
        case 2:  // Resume
            if (!v.finished) v.paused = false;
            break;
        case 3:  // Break (immediate stop)
        case 4:  // ReleaseEnvelope
            BeginStopLocked(v, 0);
            break;
        default:
            break;
    }
}

// Stop all synthetic voices started by targetEventId (optionally per object).
uint32_t StopVoicesByEventLocked(uint32_t targetEventId, uint64_t gameObjID) {
    uint32_t stopped = 0;
    for (Voice& v : g_voices) {
        if (v.finished || v.stopping) continue;
        if (v.eventId != targetEventId) continue;
        if (gameObjID != 0 && v.gameObjId != gameObjID) continue;
        BeginStopLocked(v, 0);
        ++stopped;
    }
    return stopped;
}

uint32_t StopAllSyntheticLocked(uint64_t gameObjID) {
    uint32_t stopped = 0;
    for (Voice& v : g_voices) {
        if (v.finished || v.stopping) continue;
        if (gameObjID != 0 && v.gameObjId != gameObjID) continue;
        BeginStopLocked(v, 0);
        ++stopped;
    }
    return stopped;
}

// ---------------------------------------------------------------------------
// Mapping lookup
// ---------------------------------------------------------------------------
thread_local uint32_t g_rngState = 0x9E3779B9u;

uint32_t NextRandom() {
    g_rngState ^= g_rngState << 13;
    g_rngState ^= g_rngState >> 17;
    g_rngState ^= g_rngState << 5;
    return g_rngState;
}

uint32_t PickVariant(uint32_t eventID, uint32_t keyCount) {
    if (keyCount <= 1) return 0;
    static thread_local std::unordered_map<uint32_t, uint32_t> lastPick;
    uint32_t v = NextRandom() % keyCount;
    auto it = lastPick.find(eventID);
    if (it != lastPick.end() && it->second == v) v = (v + 1) % keyCount;
    lastPick[eventID] = v;
    return v;
}

const RuleDef* FindRule(uint32_t eventID, uint32_t charId, uint32_t gmatId, uint32_t levelId = 0) {
    uint32_t lo = 0, hi = kRuleCount;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (kRules[mid].eventId < eventID) lo = mid + 1;
        else hi = mid;
    }
    const RuleDef* best = nullptr;
    int bestScore = -1;
    for (uint32_t i = lo; i < kRuleCount && kRules[i].eventId == eventID; ++i) {
        const RuleDef& r = kRules[i];
        if (r.charId != 0 && r.charId != charId) continue;
        if (r.gmatId != 0 && r.gmatId != gmatId) continue;
        if (r.levelId != 0 && r.levelId != levelId) continue;
        int score = (r.charId ? 4 : 0) + (r.gmatId ? 2 : 0) + (r.levelId ? 1 : 0);
        if (score > bestScore) {
            bestScore = score;
            best = &r;
        }
    }
    return best;
}

const StopPair* FindStopPair(uint32_t eventID) {
    for (uint32_t i = 0; i < kStopPairCount; ++i) {
        if (kStopPairs[i].stopEventId == eventID) return &kStopPairs[i];
    }
    return nullptr;
}

bool IsStopAllEvent(uint32_t eventID) {
    for (uint32_t i = 0; i < kStopAllEventCount; ++i) {
        if (kStopAllEvents[i] == eventID) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Event statistics (first occurrence of every event ID is logged once)
// ---------------------------------------------------------------------------
// kind: 1 = mapped (2013 substituted), 2 = unmapped (original Wwise plays),
//       3 = stop-action event, 4 = stop-all event
std::mutex g_statMu;
std::unordered_map<uint32_t, uint8_t> g_seenEvents;
std::atomic<uint32_t> g_mappedTotal{0};
std::atomic<uint32_t> g_unmappedTotal{0};
std::atomic<uint32_t> g_stopEventTotal{0};
std::atomic<uint32_t> g_stopHitTotal{0};
std::atomic<uint32_t> g_adoptedTotal{0};
std::atomic<uint32_t> g_stopLogDetail{0};

// Returns true the first time eventID is seen with this kind.
bool NoteEvent(uint32_t eventID, uint8_t kind) {
    std::lock_guard<std::mutex> lk(g_statMu);
    uint8_t& seen = g_seenEvents[eventID];
    const uint8_t bit = (uint8_t)(1u << kind);
    const bool first = !(seen & bit);
    seen |= bit;
    return first;
}

void LogSummary(const char* why) {
    size_t unique = 0;
    {
        std::lock_guard<std::mutex> lk(g_statMu);
        unique = g_seenEvents.size();
    }
    size_t active = 0;
    {
        std::lock_guard<std::mutex> lk(g_voiceMu);
        active = g_voices.size();
    }
    Log("stats[%s] mapped=%u unmapped=%u stops=%u stopHits=%u adopted=%u unique=%zu active=%zu decodes=%u underruns=%u",
        why, g_mappedTotal.load(), g_unmappedTotal.load(), g_stopEventTotal.load(),
        g_stopHitTotal.load(), g_adoptedTotal.load(),
        unique, active, g_decodeJobs.load(), g_audio.underruns.load());
}

void LogSwitch(uint32_t groupID, uint32_t stateID, uint64_t gameObjID) {
    if (g_setSwitchLogs.load(std::memory_order_relaxed) < kSetSwitchLogCap &&
        g_setSwitchLogs.fetch_add(1, std::memory_order_relaxed) < kSetSwitchLogCap) {
        Log("SetSwitch group=%u state=%u obj=0x%llX", groupID, stateID,
            (unsigned long long)gameObjID);
    }
}

// ---------------------------------------------------------------------------
// Detours
// ---------------------------------------------------------------------------
uint32_t __fastcall Hook_PostEvent(uint32_t eventID, uint64_t gameObjID, uint32_t flags,
                                   uint64_t callback, uint64_t a5, uint64_t a6, uint64_t a7) {
    if (!g_origPostEvent) return 0;

    // 1. Wwise Stop-action events ("..._Stop") have no media. Stop matching
    //    synthetic voices so looped 2013 substitutes end when the game says so.
    {
        const StopPair* sp = FindStopPair(eventID);
        if (sp) {
            uint32_t stopped = 0;
            {
                std::lock_guard<std::mutex> lk(g_voiceMu);
                stopped = StopVoicesByEventLocked(sp->targetEventId, gameObjID);
            }
            bool stopAll = IsStopAllEvent(eventID);
            if (stopAll) {
                std::lock_guard<std::mutex> lk(g_voiceMu);
                stopped += StopAllSyntheticLocked(0);
            }
            if (NoteEvent(eventID, stopAll ? 4 : 3)) {
                Log("evt stop%s id=%u target=%u obj=0x%llX stopped=%u", stopAll ? "_all" : "",
                    eventID, sp->targetEventId, (unsigned long long)gameObjID, stopped);
            }
            ++g_stopEventTotal;
            g_stopHitTotal += stopped;
            if (stopped && g_stopLogDetail++ < 80) {
                Log("stop event=%u target=%u stopped=%u", eventID, sp->targetEventId, stopped);
            }
            return g_origPostEvent(eventID, gameObjID, flags, callback, a5, a6, a7);
        }
    }
    if (IsStopAllEvent(eventID)) {
        uint32_t stopped = 0;
        {
            std::lock_guard<std::mutex> lk(g_voiceMu);
            stopped = StopAllSyntheticLocked(0);
        }
        if (NoteEvent(eventID, 4)) {
            Log("evt stop_all id=%u obj=0x%llX stopped=%u", eventID,
                (unsigned long long)gameObjID, stopped);
        }
        ++g_stopEventTotal;
        g_stopHitTotal += stopped;
        return g_origPostEvent(eventID, gameObjID, flags, callback, a5, a6, a7);
    }

    uint32_t charId = 0, gmatId = 0;
    GetSwitchState(gameObjID, charId, gmatId);
    const bool ready = g_outputReady.load(std::memory_order_acquire) &&
                       g_samplesReady.load(std::memory_order_acquire);
    const uint32_t levelId = ready ? QueryGameLevel(eventID) : 0;
    const RuleDef* r = FindRule(eventID, charId, gmatId, levelId);
    if (r && IsRuleEnabled(*r) && ready) {
        uint32_t variant = PickVariant(eventID, r->keyCount);
        uint32_t keyIdx = kRuleKeys[r->keyStart + variant];
        const auto& sample = g_samples[keyIdx];
        const bool hasOverlay = r->overlayKey != kNoOverlay;
        if (!sample || (hasOverlay && !g_samples[r->overlayKey])) {
            return g_origPostEvent(eventID, gameObjID, flags, callback, a5, a6, a7);
        }

        const bool loop = r->loopMode == 2 || (r->loopMode == 1 && (kKeys[keyIdx].flags & 1) != 0);
        bool adopted = false;
        uint32_t pid = 0;
        {
            std::lock_guard<std::mutex> lk(g_voiceMu);

            // A held-loop event often follows its one-shot "start" event with
            // the same 2013 recording (e.g. Spin_Start -> Spin_Play). Adopt
            // that already-playing voice instead of retriggering the sample.
            if (loop && !hasOverlay) {
                for (Voice& v : g_voices) {
                    if (v.finished || v.stopping || v.loop) continue;
                    if (v.gameObjId != gameObjID) continue;
                    bool keyInRule = false;
                    for (uint32_t i = 0; i < r->keyCount; ++i) {
                        if (kRuleKeys[r->keyStart + i] == v.keyIdx) {
                            keyInRule = true;
                            break;
                        }
                    }
                    if (!keyInRule) continue;
                    pid = NextSyntheticId();
                    keyIdx = v.keyIdx;
                    v.loop = true;
                    v.eventId = eventID;
                    v.playingId = pid;
                    v.loopFadeIn = 0;
                    adopted = true;
                    break;
                }
            }

            if (!adopted) {
                // Preserve active sounds. If the mixer is full, let Retold play this event.
                g_voices.erase(std::remove_if(g_voices.begin(), g_voices.end(),
                    [](const Voice& voice) { return voice.finished; }), g_voices.end());
                const size_t voiceCount = hasOverlay ? 2 : 1;
                if (g_voices.size() + voiceCount <= kMaxVoices) {
                    pid = NextSyntheticId();
                    const auto postVoice = [&](uint32_t key, bool repeat) {
                        Voice& voice = g_voices.emplace_back();
                        voice.keyIdx = key;
                        voice.sample = g_samples[key];
                        voice.eventId = eventID;
                        voice.gameObjId = gameObjID;
                        voice.loop = repeat;
                        voice.group = r->group;
                        voice.playingId = pid;
                    };
                    postVoice(keyIdx, loop);
                    if (hasOverlay) postVoice(r->overlayKey, false);
                }
            }
        }
        if (pid == 0) return g_origPostEvent(eventID, gameObjID, flags, callback, a5, a6, a7);

        ++g_mappedTotal;
        if (adopted) ++g_adoptedTotal;
        if (NoteEvent(eventID, 1)) {
            Log("evt mapped id=%u tier=%u char=%u gmat=%u level=%u key=%u loop=%d adopted=%d overlay=%d",
                eventID, (unsigned)r->tier, charId, gmatId, levelId, keyIdx, loop ? 1 : 0,
                adopted ? 1 : 0, hasOverlay ? (int)r->overlayKey : -1);
        }
        if ((g_mappedTotal % 250) == 0) LogSummary("progress");
        return pid;
    }

    ++g_unmappedTotal;
    if (NoteEvent(eventID, 2)) {
        Log("evt unmapped id=%u char=%u gmat=%u obj=0x%llX", eventID, charId, gmatId,
            (unsigned long long)gameObjID);
    }
    if ((g_unmappedTotal % 1000) == 0) LogSummary("progress");
    return g_origPostEvent(eventID, gameObjID, flags, callback, a5, a6, a7);
}

uint32_t __fastcall Hook_SetSwitch(uint32_t groupID, uint32_t stateID, uint64_t gameObjID) {
    LogSwitch(groupID, stateID, gameObjID);
    {
        std::lock_guard<std::mutex> lk(g_stateMu);
        if (groupID == kCharGroup) {
            g_charState[gameObjID] = stateID;
            g_lastChar = stateID;
        } else if (groupID == kGmatGroup) {
            g_gmatState[gameObjID] = stateID;
            g_lastGmat = stateID;
        }
    }
    return g_origSetSwitch ? g_origSetSwitch(groupID, stateID, gameObjID) : 0;
}

void __fastcall Hook_StopPlayingID(uint32_t playingID, uint32_t transitionMs, uint32_t curve) {
    if (IsSyntheticId(playingID)) {
        uint32_t hit = 0;
        {
            std::lock_guard<std::mutex> lk(g_voiceMu);
            for (Voice& voice : g_voices) {
                if (voice.playingId == playingID && !voice.finished) {
                    BeginStopLocked(voice, transitionMs);
                    ++hit;
                }
            }
        }
        g_stopHitTotal += hit;
        if (g_stopLogDetail++ < 80) {
            Log("stopPlayingID pid=0x%08X trans=%u curve=%u hit=%u", playingID, transitionMs, curve, hit);
        }
        return;
    }
    if (g_origStopPlayingID) g_origStopPlayingID(playingID, transitionMs, curve);
}

void __fastcall Hook_StopAll(uint64_t gameObjID) {
    uint32_t stopped = 0;
    {
        std::lock_guard<std::mutex> lk(g_voiceMu);
        stopped = StopAllSyntheticLocked(gameObjID);
    }
    g_stopHitTotal += stopped;
    if (g_stopLogDetail++ < 80) {
        Log("stopAll obj=0x%llX stopped=%u", (unsigned long long)gameObjID, stopped);
    }
    if (g_origStopAll) g_origStopAll(gameObjID);
}

uint32_t __fastcall Hook_ExecAction(uint32_t eventID, uint32_t actionType, uint64_t gameObjID,
                                    uint32_t transitionMs, uint32_t curve, uint32_t playingID) {
    if (IsSyntheticId(playingID)) {
        uint32_t hit = 0;
        {
            std::lock_guard<std::mutex> lk(g_voiceMu);
            for (Voice& voice : g_voices) {
                if (voice.playingId == playingID && !voice.finished) {
                    ApplyActionToVoiceLocked(voice, actionType, transitionMs);
                    ++hit;
                }
            }
        }
        if (g_stopLogDetail++ < 80) {
            Log("execAction event=%u action=%u obj=0x%llX trans=%u curve=%u pid=0x%08X synth=1 hit=%u",
                eventID, actionType, (unsigned long long)gameObjID, transitionMs, curve, playingID, hit);
        }
        return 1;
    }
    if (playingID == 0) {
        uint32_t hit = 0;
        {
            std::lock_guard<std::mutex> lk(g_voiceMu);
            for (Voice& voice : g_voices) {
                if (voice.eventId == eventID && !voice.finished &&
                    (gameObjID == 0 || voice.gameObjId == gameObjID)) {
                    ApplyActionToVoiceLocked(voice, actionType, transitionMs);
                    ++hit;
                }
            }
        }
        if (hit) {
            if (g_stopLogDetail++ < 80) {
                Log("execAction event=%u action=%u obj=0x%llX trans=%u curve=%u synth=0 hit=%u",
                    eventID, actionType, (unsigned long long)gameObjID, transitionMs, curve, hit);
            }
            g_stopHitTotal += hit;
            return 1;
        }
    }
    if (g_stopLogDetail++ < 80) {
        Log("execAction passthrough event=%u action=%u obj=0x%llX trans=%u curve=%u pid=0x%08X synth=0",
            eventID, actionType, (unsigned long long)gameObjID, transitionMs, curve, playingID);
    }
    return g_origExecAction ? g_origExecAction(eventID, actionType, gameObjID, transitionMs,
                                               curve, playingID)
                            : 0;
}

// ---------------------------------------------------------------------------
// Hooking
// ---------------------------------------------------------------------------
template <size_t N>
bool InstallHook(const char* name, uintptr_t rva, const uint8_t (&prologue)[N],
                 void* detour, void** orig) {
    uintptr_t addr = g_resolveTarget ? g_resolveTarget("RLR_SFX", rva, prologue, N) : 0;
    if (!addr) {
        Log("FAILED to resolve %s @ RVA 0x%llX", name, (unsigned long long)rva);
        return false;
    }
    if (!g_hook || !g_hook((void*)addr, detour, orig)) {
        Log("FAILED to hook %s @ 0x%llX", name, (unsigned long long)addr);
        return false;
    }
    Log("hooked %s @ 0x%llX", name, (unsigned long long)addr);
    return true;
}

}  // namespace

// ---------------------------------------------------------------------------
// Exports
// ---------------------------------------------------------------------------
extern "C" __declspec(dllexport) void RLMod_Init(void) {
    HMODULE ver = GetModuleHandleA("version.dll");
    if (!ver) {
        OutputDebugStringA("RLR_SFX: version.dll not loaded\n");
        return;
    }
    g_resolveTarget = (FnResolveTarget)GetProcAddress(ver, "RLMod_ResolveTarget");
    g_hook = (FnHook)GetProcAddress(ver, "RLMod_Hook");
    g_log = (FnLog)GetProcAddress(ver, "RLMod_Log");
    if (!g_resolveTarget || !g_hook || !g_log) {
        OutputDebugStringA("RLR_SFX: loader exports missing\n");
        return;
    }
    Log("init (TU2 target set, %u events, %u rules, %u keys, %u stop pairs)",
        kEventCount, kRuleCount, kKeyCount, kStopPairCount);
    LoadSoundGroups(GetModuleDir() + L"\\RLR_SFX_Restore.ini");
    if (g_enabledKeyCount == 0) return;
    g_queryState = reinterpret_cast<QueryStateFn>(GetProcAddress(GetModuleHandleW(nullptr),
        "?GetState@Query@SoundEngine@AK@@YA?AW4AKRESULT@@IAEAI@Z"));
    if (!g_queryState) Log("Wwise level state query unavailable");
    InstallHook("PostEvent.core", RVA_POST_EVENT, PROLOGUE_POST_EVENT,
                (void*)&Hook_PostEvent, (void**)&g_origPostEvent);
    InstallHook("SetSwitch.core", RVA_SET_SWITCH, PROLOGUE_SET_SWITCH,
                (void*)&Hook_SetSwitch, (void**)&g_origSetSwitch);
    InstallHook("StopPlayingID", RVA_STOP_PLAYING_ID, PROLOGUE_STOP_PLAYING_ID,
                (void*)&Hook_StopPlayingID, (void**)&g_origStopPlayingID);
    InstallHook("StopAll", RVA_STOP_ALL, PROLOGUE_STOP_ALL,
                (void*)&Hook_StopAll, (void**)&g_origStopAll);
    InstallHook("ExecuteActionOnEvent", RVA_EXEC_ACTION, PROLOGUE_EXEC_ACTION,
                (void*)&Hook_ExecAction, (void**)&g_origExecAction);
    if (g_origPostEvent) {
        HANDLE audioThread = CreateThread(nullptr, 0, AudioEngine::ThreadEntry, &g_audio, 0, nullptr);
        if (audioThread) CloseHandle(audioThread);
        else Log("Could not start audio output thread");
    }
}

BOOL APIENTRY DllMain(HMODULE hMod, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hmod = hMod;
        DisableThreadLibraryCalls(hMod);
    }
    return TRUE;
}
