// RA3 Access: speaks Command & Conquer Red Alert 3 menus through NVDA (Windows voice fallback).
// Loaded as winmm.dll from the game's Data folder. The game has no winmm.dll of its own (it loads Windows'
// copy), so the mod adds one new file and replaces nothing; every winmm call is passed on to the real DLL in
// the system folder. The game exports its APT (Flash-like UI) runtime by name, so the mod finds the UI
// through GetProcAddress on the game module and reads the live display tree.
#include <windows.h>
#include <sapi.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#define VERSION "0.5"

// ---------- winmm proxy ----------
// Each export (listed in winmm.def) is a jump through a table filled from the real winmm.dll when the mod loads.
static FARPROC realProcs[193];
#define PROXY_STUB(i) extern "C" __declspec(naked) void Proxy_##i() { __asm { jmp dword ptr [realProcs + 4 * i] } }
#include "winmm_proxy.inc"
static_assert(PROXY_COUNT == sizeof realProcs / sizeof realProcs[0], "run tools\\gen-proxy.ps1 and update realProcs");
static HMODULE realWinmm;
static bool LoadRealWinmm() {
    wchar_t sys[MAX_PATH]; UINT n = GetSystemDirectoryW(sys, MAX_PATH); // SysWOW64 for this 32-bit game
    if (!n || n >= MAX_PATH - 12) return false;
    realWinmm = LoadLibraryW((std::wstring(sys) + L"\\winmm.dll").c_str());
    if (!realWinmm) return false;
    for (int i = 0; i < PROXY_COUNT; i++)
        realProcs[i] = GetProcAddress(realWinmm, proxyNames[i] ? proxyNames[i] : (LPCSTR)(ULONG_PTR)proxyOrdinals[i]);
    return true;
}

static HMODULE self;
static std::wstring dllDir, modDir, dataDir; // Data folder, Data\RA3Access (the mod's own files), log folder

// ---------- logging ----------
static std::mutex logLock;
static void Log(const std::string& line) {
    std::lock_guard<std::mutex> guard(logLock);
    HANDLE f = CreateFileW((dataDir + L"ra3access.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    char stamp[32]; wsprintfA(stamp, "%010u ", (unsigned)GetTickCount());
    std::string s = stamp + line + "\r\n"; DWORD w; WriteFile(f, s.data(), (DWORD)s.size(), &w, nullptr); CloseHandle(f);
}
static std::string Fmt(const char* f, ...) {
    char b[1024]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return b;
}
static void RotateLogs() {
    std::wstring cur = dataDir + L"ra3access.log", p1 = dataDir + L"ra3access-previous.log";
    MoveFileExW(cur.c_str(), p1.c_str(), MOVEFILE_REPLACE_EXISTING);
}
// A crash is logged with its code and the module and offset it happened in.
static LPTOP_LEVEL_EXCEPTION_FILTER previousFilter;
static LONG WINAPI CrashFilter(EXCEPTION_POINTERS* e) {
    static volatile LONG once; if (InterlockedExchange(&once, 1)) return previousFilter ? previousFilter(e) : EXCEPTION_CONTINUE_SEARCH;
    void* at = e->ExceptionRecord->ExceptionAddress; HMODULE m = nullptr; char mod[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)at, &m) && m) {
        GetModuleFileNameA(m, mod, MAX_PATH); char* slash = strrchr(mod, '\\'); if (slash) memmove(mod, slash + 1, strlen(slash));
    }
    CONTEXT* c = e->ContextRecord;
    char s[400]; wsprintfA(s, "CRASH code=%08X at %08X (%s+%X) thread=%u eax=%08X ecx=%08X edx=%08X esp=%08X", e->ExceptionRecord->ExceptionCode, (DWORD)at, mod,
        (DWORD)at - (DWORD)m, GetCurrentThreadId(), c->Eax, c->Ecx, c->Edx, c->Esp);
    HANDLE f = CreateFileW((dataDir + L"ra3access.log").c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, 0, nullptr);
    if (f != INVALID_HANDLE_VALUE) { DWORD w; lstrcatA(s, "\r\n"); WriteFile(f, s, lstrlenA(s), &w, nullptr); CloseHandle(f); }
    return previousFilter ? previousFilter(e) : EXCEPTION_CONTINUE_SEARCH;
}
static std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0'); MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n); return w;
}

// ---------- speech ----------
static std::mutex speechLock;
static HANDLE wake;
static std::wstring pendingSpeech;
static bool pendingInterrupt;
static void Speak(const std::string& utf8, bool interrupt = true) {
    if (utf8.empty()) return;
    { std::lock_guard<std::mutex> guard(speechLock);
      if (interrupt || pendingSpeech.empty()) { pendingSpeech = Wide(utf8); pendingInterrupt = interrupt; }
      else { pendingSpeech += L", " + Wide(utf8); } }
    SetEvent(wake);
}
static DWORD WINAPI SpeechWorker(void*) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HMODULE nvda = LoadLibraryW((modDir + L"nvdaControllerClient.dll").c_str());
    using SpeakFn = long(WINAPI*)(const wchar_t*); using VoidFn = long(WINAPI*)();
    auto speak = nvda ? (SpeakFn)GetProcAddress(nvda, "nvdaController_speakText") : nullptr;
    auto cancel = nvda ? (VoidFn)GetProcAddress(nvda, "nvdaController_cancelSpeech") : nullptr;
    auto running = nvda ? (VoidFn)GetProcAddress(nvda, "nvdaController_testIfRunning") : nullptr;
    ISpVoice* voice = nullptr;
    CoCreateInstance(CLSID_SpVoice, nullptr, CLSCTX_ALL, IID_ISpVoice, (void**)&voice);
    Log(speak ? "NVDA client loaded" : "NVDA client missing, Windows voice only");
    for (;;) {
        WaitForSingleObject(wake, INFINITE);
        std::wstring text; bool interrupt;
        { std::lock_guard<std::mutex> guard(speechLock); text.swap(pendingSpeech); interrupt = pendingInterrupt; }
        if (text.empty()) continue;
        { int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr); std::string u(n, '\0');
          WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &u[0], n, nullptr, nullptr); Log(std::string("SPOKEN") + (interrupt ? "! " : " ") + u); }
        if (speak && (!running || running() == 0)) {
            if (interrupt && cancel) cancel();
            if (speak(text.c_str()) == 0) continue;
        }
        if (voice) voice->Speak(text.c_str(), SPF_ASYNC | SPF_IS_NOT_XML | (interrupt ? SPF_PURGEBEFORESPEAK : 0), nullptr);
    }
}

// ---------- safe memory reads ----------
static bool ReadMem(DWORD addr, void* out, size_t n) {
    if (addr < 0x10000) return false;
    __try { memcpy(out, (const void*)addr, n); return true; } __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}
static DWORD D(DWORD addr) { DWORD v = 0; ReadMem(addr, &v, 4); return v; }
static float F(DWORD addr) { float v = 0; ReadMem(addr, &v, 4); return v; }
// EAStringC holds one pointer to a block: +0 refcount (word), +2 length (word), +4 capacity, +6 hash, +8 UTF-8 text.
static std::string EAStr(DWORD field) {
    DWORD p = D(field); WORD len = 0;
    if (!p || !ReadMem(p + 2, &len, 2) || len == 0 || len > 4000) return "";
    std::string s(len, '\0');
    if (!ReadMem(p + 8, &s[0], len)) return "";
    size_t z = s.find('\0'); if (z != std::string::npos) s.resize(z);
    return s;
}

// ---------- APT layout, decoded from the game's exported accessors ----------
// AptCIH (a display list entry): +8 instance name, +0C flags, +14 previous, +18 next, +1C parent, +20 character inst.
// AptCharacterInst: +4 render item, +8 type in the low 6 bits.
// AptRenderItem: +8 position matrix (null = identity), +18 depth, +1C flags (bit 0 visible).
// Dynamic text render item: +28 text, +2C variable name, +44 bounds (4 floats).
enum { T_SHAPE = 1, T_TEXT = 2, T_BUTTON = 4, T_SPRITE = 5, T_MORPH = 8, T_ANIM = 9, T_STATICTEXT = 10, T_LEVEL = 15, T_CUSTOM = 16 };
struct Layout {
    DWORD simGlobal = 0, mouseX = 0, mouseY = 0;
    int animTarget = 0x18, displayList = 0x20, onPress = 0x30, rollOver = 0x34, topMost = 0x38, focus = 0x58, buttonSet = 0x60;
    bool ok = false;
} L;
static FARPROC GameProc(const char* name) { return GetProcAddress(GetModuleHandleW(nullptr), name); }
static bool DecodeGlobal(const char* name, DWORD& out) { // mov eax,[imm32]; ret
    BYTE* p = (BYTE*)GameProc(name); BYTE b[6];
    if (!p || !ReadMem((DWORD)p, b, 6) || b[0] != 0xA1 || b[5] != 0xC3) { Log(Fmt("APT accessor %s not decoded", name)); return false; }
    out = *(DWORD*)(b + 1); return true;
}
static void DecodeField(const char* name, int& out) { // mov eax,[ecx+imm8] / lea eax,[ecx+imm8]; ret
    BYTE* p = (BYTE*)GameProc(name); BYTE b[4];
    if (p && ReadMem((DWORD)p, b, 4) && (b[0] == 0x8B || b[0] == 0x8D) && b[1] == 0x41 && b[3] == 0xC3) out = b[2];
    else Log(Fmt("APT accessor %s not decoded, using +%X", name, out));
}
static void ResolveApt() {
    bool a = DecodeGlobal("?GetTargetSim@@YAPAVAptTarget@@XZ", L.simGlobal);
    DecodeGlobal("?GetXMousePos@AptAnimationTarget@@QAEHXZ", L.mouseX);
    DecodeGlobal("?GetYMousePos@AptAnimationTarget@@QAEHXZ", L.mouseY);
    DecodeField("?GetAnimationTarget@AptTarget@@QAEPAVAptAnimationTarget@@XZ", L.animTarget);
    DecodeField("?GetDisplayList@AptAnimationTarget@@QAEPAUAptDisplayList@@XZ", L.displayList);
    DecodeField("?GetOnPressObject@AptAnimationTarget@@QAEPAVAptValue@@XZ", L.onPress);
    DecodeField("?GetOnRollOverObject@AptAnimationTarget@@QAEPAVAptValue@@XZ", L.rollOver);
    DecodeField("?GetTopMostSprite@AptAnimationTarget@@QAEPAVAptValue@@XZ", L.topMost);
    DecodeField("?GetFocusButton@AptAnimationTarget@@QAEPAVAptCIH@@XZ", L.focus);
    DecodeField("?GetButtonSet@AptAnimationTarget@@QAEPAV?$AptValueSet@PAVAptCIH@@@@XZ", L.buttonSet);
    L.ok = a;
    Log(Fmt("APT sim=%08X mouse=%08X,%08X animTarget=+%X list=+%X press=+%X roll=+%X top=+%X focus=+%X buttons=+%X",
        L.simGlobal, L.mouseX, L.mouseY, L.animTarget, L.displayList, L.onPress, L.rollOver, L.topMost, L.focus, L.buttonSet));
}
static DWORD AnimTarget() { DWORD sim = D(L.simGlobal); return sim ? D(sim + L.animTarget) : 0; }

// ---------- display tree ----------
static int CiType(DWORD cih) { DWORD ci = D(cih + 0x20); return ci ? (int)(D(ci + 8) & 0x3F) : 0; }
// Where a container keeps its first child isn't exported, so it's learned: the field of the character inst
// that points at an entry whose parent is this container and that has no previous sibling.
static int childOffset[64];
static DWORD FirstChild(DWORD cih) {
    DWORD ci = D(cih + 0x20); if (!ci) return 0;
    int t = (int)(D(ci + 8) & 0x3F);
    if (t == T_SHAPE || t == T_TEXT || t == T_STATICTEXT || t == T_MORPH) return 0;
    // Clips: inst+1C points at the display list state, whose first dword is the first child.
    { DWORD p = D(D(ci + 0x1C)); if (p && D(p + 0x1C) == cih && D(p + 0x14) == 0) return p; }
    if (childOffset[t] > 0) { DWORD p = D(ci + childOffset[t]); if (p && D(p + 0x1C) == cih && D(p + 0x14) == 0) return p; }
    // Not at the learned field (or nothing learned yet): look through the whole inst. The movie root (type 9)
    // showed two candidate fields in different runs, so a miss here doesn't overwrite what was learned.
    DWORD buf[0x100];
    if (!ReadMem(ci, buf, sizeof buf)) return 0;
    for (int i = 1; i < 0x100; i++) {
        DWORD p = buf[i];
        if (p > 0x10000 && (p & 3) == 0 && D(p + 0x1C) == cih && D(p + 0x14) == 0 && D(p + 0x20)) {
            if (childOffset[t] <= 0) { childOffset[t] = i * 4; Log(Fmt("TREE learned first child of type %d at +%X", t, i * 4)); }
            return p;
        }
    }
    return 0;
}
struct Matrix { float a, b, c, d, x, y; };
static Matrix LocalMatrix(DWORD cih) {
    Matrix m{ 1, 0, 0, 1, 0, 0 }; DWORD ci = D(cih + 0x20), ri = ci ? D(ci + 4) : 0, mp = ri ? D(ri + 8) : 0;
    if (mp) ReadMem(mp, &m, sizeof m);
    return m;
}
static bool Visible(DWORD cih) { DWORD ci = D(cih + 0x20), ri = ci ? D(ci + 4) : 0; return ri && (D(ri + 0x1C) & 1); }
static std::string Name(DWORD cih) { return EAStr(cih + 8); }
static std::string Text(DWORD cih) { DWORD ci = D(cih + 0x20), ri = ci ? D(ci + 4) : 0; return ri ? EAStr(ri + 0x28) : ""; }
static std::string VarName(DWORD cih) { DWORD ci = D(cih + 0x20), ri = ci ? D(ci + 4) : 0; return ri ? EAStr(ri + 0x2C) : ""; }

template <class Fn> static void Walk(DWORD first, int depth, int& budget, Fn&& fn) {
    for (DWORD c = first; c && budget > 0; c = D(c + 0x18)) {
        budget--;
        if (!fn(c, depth)) continue; // false: skip children
        if (depth < 40) Walk(FirstChild(c), depth + 1, budget, fn);
    }
}
// ---------- game strings ----------
// Menu texts hold codes such as "$Versus_MenuButton" or "$GUI:OK&Outline". The words are in
// data\gamestrings.csf inside Lang-English*.big (RefPack compressed); a code without a category is "APT:".
static std::map<std::string, std::string> strings;
static std::string Lower(std::string s) { for (auto& c : s) c = (char)tolower((unsigned char)c); return s; }
static bool RefPack(const BYTE* d, size_t n, std::vector<BYTE>& out) {
    if (n < 5 || d[1] != 0xFB) return false;
    size_t w = (d[0] & 0x80) ? 4 : 3, i = 2; if (d[0] & 1) i += w;
    size_t size = 0; for (size_t k = 0; k < w; k++) size = (size << 8) | d[i + k]; i += w;
    out.clear(); out.reserve(size);
    while (i < n) {
        BYTE b0 = d[i]; size_t plain, len = 0, off = 0;
        if (b0 < 0x80) { if (i + 1 >= n) return false; BYTE b1 = d[i + 1]; plain = b0 & 3; len = ((b0 & 0x1C) >> 2) + 3; off = ((b0 & 0x60) << 3) + b1 + 1; i += 2; }
        else if (b0 < 0xC0) { if (i + 2 >= n) return false; BYTE b1 = d[i + 1], b2 = d[i + 2]; plain = b1 >> 6; len = (b0 & 0x3F) + 4; off = ((b1 & 0x3F) << 8) + b2 + 1; i += 3; }
        else if (b0 < 0xE0) { if (i + 3 >= n) return false; BYTE b1 = d[i + 1], b2 = d[i + 2], b3 = d[i + 3]; plain = b0 & 3; len = ((b0 & 0x0C) << 6) + b3 + 5; off = ((b0 & 0x10) << 12) + (b1 << 8) + b2 + 1; i += 4; }
        else if (b0 < 0xFC) { plain = ((b0 & 0x1F) << 2) + 4; i += 1; }
        else { plain = b0 & 3; i += 1; if (i + plain > n) return false; out.insert(out.end(), d + i, d + i + plain); break; }
        if (i + plain > n) return false;
        out.insert(out.end(), d + i, d + i + plain); i += plain;
        if (off > out.size()) return false;
        for (size_t k = 0; k < len; k++) out.push_back(out[out.size() - off]);
    }
    return out.size() == size;
}
static DWORD BE(const BYTE* p) { return (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static bool LoadCsfFromBig(const std::wstring& path) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD size = GetFileSize(f, nullptr), got = 0; std::vector<BYTE> big(size);
    BOOL ok = size > 16 && ReadFile(f, big.data(), size, &got, nullptr) && got == size; CloseHandle(f);
    if (!ok || memcmp(big.data(), "BIG", 3)) return false;
    DWORD count = BE(&big[8]), o = 16;
    for (DWORD k = 0; k < count && o + 9 < size; k++) {
        DWORD off = BE(&big[o]), len = BE(&big[o + 4]); o += 8;
        std::string name((char*)&big[o]); o += (DWORD)name.size() + 1;
        if (Lower(name).find("gamestrings.csf") == std::string::npos || off + len > size) continue;
        std::vector<BYTE> csf;
        if (!RefPack(&big[off], len, csf)) csf.assign(&big[off], &big[off] + len);
        if (csf.size() < 24 || memcmp(csf.data(), " FSC", 4)) return false;
        DWORD labels = *(DWORD*)&csf[8]; size_t p = 24, n = csf.size(), loaded = 0;
        for (DWORD l = 0; l < labels && p + 12 <= n; l++) {
            DWORD parts = *(DWORD*)&csf[p + 4], ln = *(DWORD*)&csf[p + 8]; p += 12;
            if (p + ln > n) break;
            std::string label((char*)&csf[p], ln); p += ln;
            std::wstring value;
            for (DWORD s = 0; s < parts && p + 8 <= n; s++) {
                bool wide = !memcmp(&csf[p], "WRTS", 4); DWORD cl = *(DWORD*)&csf[p + 4]; p += 8;
                if (p + cl * 2 > n) break;
                value.resize(cl); for (DWORD c = 0; c < cl; c++) value[c] = (wchar_t)(~*(WORD*)&csf[p + c * 2] & 0xFFFF);
                p += cl * 2;
                if (wide && p + 4 <= n) p += 4 + *(DWORD*)&csf[p];
            }
            int u = WideCharToMultiByte(CP_UTF8, 0, value.c_str(), (int)value.size(), nullptr, 0, nullptr, nullptr);
            std::string utf(u, '\0'); WideCharToMultiByte(CP_UTF8, 0, value.c_str(), (int)value.size(), &utf[0], u, nullptr, nullptr);
            strings[Lower(label)] = utf; loaded++;
        }
        std::string np(path.begin(), path.end());
        Log(Fmt("Strings: %u from %s", (unsigned)loaded, np.c_str()));
        return loaded > 0;
    }
    return false;
}
static void LoadStrings() {
    // The newest Lang-English<N>.big wins (the patches add one each); English.big is the original.
    int best = -1;
    WIN32_FIND_DATAW fd; HANDLE h = FindFirstFileW((dllDir + L"Lang-English*.big").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) { do { int n = _wtoi(fd.cFileName + 12); if (n > best) best = n; } while (FindNextFileW(h, &fd)); FindClose(h); }
    if (best >= 0 && LoadCsfFromBig(dllDir + L"Lang-English" + std::to_wstring(best) + L".big")) return;
    if (!LoadCsfFromBig(dllDir + L"English.big")) Log("Strings: none loaded");
}
// Codes the game fills while it runs (map names, player names, "MP_MAP_LIST_3"...) aren't in the CSF. The UI
// string manager keeps them: the code that resolves "$X" pushes "APT:%s" and then calls a method on the
// manager held in a global ("mov ecx,[global]" a little further on). Its table at +A4 is a hash map:
// +4 buckets, +8 bucket count; node +18 code (char*, length word at -4), +1C value (wchar_t*, length word at
// -4), +24 next node.
static DWORD stringMgrGlobal;
static std::map<std::string, std::string> runtimeStrings;
static void FindStringManager() {
    BYTE* base = (BYTE*)GetModuleHandleW(nullptr); auto nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    DWORD size = nt->OptionalHeader.SizeOfImage, textLo = 0, textHi = 0;
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (int i = 0; i < nt->FileHeader.NumberOfSections; i++) if (!memcmp(sec[i].Name, ".text", 5)) { textLo = sec[i].VirtualAddress; textHi = textLo + sec[i].Misc.VirtualSize; }
    static const char fmt[] = "APT:%s";
    for (DWORD s = textHi; s + sizeof fmt < size; s++) {
        if (memcmp(base + s, fmt, sizeof fmt)) continue;
        BYTE push[5] = { 0x68 }; *(DWORD*)(push + 1) = (DWORD)base + s;
        for (DWORD c = textLo; c + 5 < textHi; c++) {
            if (memcmp(base + c, push, 5)) continue;
            for (DWORD k = c + 5; k < c + 0x120 && k + 7 < textHi; k++)
                if (base[k] == 0x8B && base[k + 1] == 0x0D && base[k + 6] == 0xE8) {
                    stringMgrGlobal = *(DWORD*)(base + k + 2); Log(Fmt("Runtime strings: manager at [%08X]", stringMgrGlobal)); return;
                }
        }
    }
    Log("Runtime strings: manager not found");
}
static std::string ReadPrefixed(DWORD p, bool wide) {
    WORD len = 0; if (!p || !ReadMem(p - 4, &len, 2) || len == 0 || len > 2000) return "";
    if (!wide) { std::string s(len, '\0'); return ReadMem(p, &s[0], len) ? s : ""; }
    std::wstring w(len, L'\0'); if (!ReadMem(p, &w[0], len * 2)) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), len, nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0'); WideCharToMultiByte(CP_UTF8, 0, w.c_str(), len, &s[0], n, nullptr, nullptr); return s;
}
static void LoadRuntimeStrings() {
    if (!stringMgrGlobal) return;
    DWORD mgr = D(stringMgrGlobal); if (!mgr) return;
    DWORD buckets = D(mgr + 0xA4 + 4), count = D(mgr + 0xA4 + 8);
    if (!buckets || count == 0 || count > 100000) return;
    runtimeStrings.clear(); int guard = 0;
    for (DWORD i = 0; i < count; i++)
        for (DWORD n = D(buckets + i * 4); n && guard < 20000; n = D(n + 0x24), guard++) {
            std::string code = ReadPrefixed(D(n + 0x18), false);
            if (!code.empty()) runtimeStrings[Lower(code)] = ReadPrefixed(D(n + 0x1C), true);
        }
}
// One code to words: what the game set while running, else the CSF. Unknown codes lose the $ and
// underscores so they're still sayable.
static std::string Resolve(std::string t) {
    // Some fields hold the code with its category already, e.g. "APT:COMMPANELTITLEBARTOKEN".
    if (t.size() > 4 && !_strnicmp(t.c_str(), "APT:", 4)) { auto it = strings.find(Lower(t)); return it != strings.end() ? it->second : ""; }
    if (t.empty() || t[0] != '$') return t;
    std::string code = t.substr(1); size_t amp = code.find('&'); if (amp != std::string::npos) code.resize(amp);
    std::string key = Lower(code.find(':') == std::string::npos ? "APT:" + code : code);
    auto r = runtimeStrings.find(key);
    if (r != runtimeStrings.end() && !r->second.empty()) {
        if (r->second[0] != '$') return r->second;
        auto s = strings.find(Lower("APT:" + r->second.substr(1))); if (s != strings.end()) return s->second;
    }
    auto it = strings.find(key);
    if (it != strings.end()) return it->second;
    for (auto& c : code) if (c == '_') c = ' ';
    return code;
}
static std::string Clean(const std::string& raw) {
    std::string in = Resolve(raw), out;
    for (char ch : in) { if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' '; if (ch == ' ' && (out.empty() || out.back() == ' ')) continue; out += ch; }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    // Placeholder words the artists left in fields the game fills (or never fills), and bare style codes.
    static const char* junk[] = { "text here.", "text here", "button", "dropdown menu", "nn", "label", "text", "title" };
    std::string l = Lower(out);
    if (!l.empty() && l[0] == '&') return "";
    if (l == "-") return "none"; // e.g. no team
    for (const char* j : junk) if (l == j) return "";
    return out;
}

// ---------- geometry ----------
static Matrix Mul(const Matrix& p, const Matrix& c) {
    return { p.a * c.a + p.c * c.b, p.b * c.a + p.d * c.b, p.a * c.c + p.c * c.d, p.b * c.c + p.d * c.d,
             p.a * c.x + p.c * c.y + p.x, p.b * c.x + p.d * c.y + p.y };
}
static void Apply(const Matrix& m, float x, float y, float& ox, float& oy) { ox = m.a * x + m.c * y + m.x; oy = m.b * x + m.d * y + m.y; }
static Matrix World(DWORD cih) {
    std::vector<DWORD> chain; for (DWORD c = cih; c && chain.size() < 64; c = D(c + 0x1C)) chain.push_back(c);
    Matrix m{ 1, 0, 0, 1, 0, 0 }; for (size_t i = chain.size(); i-- > 0;) m = Mul(m, LocalMatrix(chain[i]));
    return m;
}
static bool ShownToRoot(DWORD cih) { for (DWORD c = cih; c; c = D(c + 0x1C)) if (!Visible(c)) return false; return true; }

// ActionScript properties of a clip: inst+C is its native hash, +0 slot count, +4 slots of (key, value).
// Keys are EAStringC blocks (+2 length, +8 text); a string value keeps its EAStringC block at +8.
static std::string BlockText(DWORD block) {
    WORD len = 0; if (!block || !ReadMem(block + 2, &len, 2) || !len || len > 400) return "";
    std::string s(len, '\0'); if (!ReadMem(block + 8, &s[0], len)) return "";
    for (char c : s) if ((unsigned char)c < 32) return "";
    return s;
}
static std::vector<std::pair<std::string, std::string>> Props(DWORD cih) {
    std::vector<std::pair<std::string, std::string>> out;
    DWORD hash = D(D(cih + 0x20) + 0xC), n = D(hash), e = D(hash + 4);
    if (!hash || !e || n == 0 || n > 256) return out;
    for (DWORD i = 0; i < n; i++) {
        DWORD k = D(e + i * 8), v = D(e + i * 8 + 4);
        if (!k || !v) continue;
        std::string key = BlockText(k); if (key.empty()) continue;
        std::string val = BlockText(D(v + 8));
        if (val.empty()) val = Fmt("#%08X:%08X", D(v + 4), D(v + 8)); // not a string: type word and raw value
        out.push_back({ key, val });
    }
    return out;
}
static std::string Prop(DWORD cih, const char* key) {
    for (auto& p : Props(cih)) if (p.first == key) return p.second;
    return "";
}
// Pictures that stand for words: army flags ("GameSetup_flag_Soviet") in the skirmish setup.
static std::string ImageWord(DWORD cih) {
    std::string img = Prop(cih, "_imageMap"); if (img.empty() || img[0] == '#') return ""; // '#': not a picture name
    static const std::map<std::string, std::string> words = {
        { "random", "Random" }, { "allies", "Allies" }, { "allied", "Allies" }, { "soviet", "Soviets" }, { "soviets", "Soviets" },
        { "japan", "Empire of the Rising Sun" }, { "empire", "Empire of the Rising Sun" }, { "observer", "Observer" } };
    std::string tail = img.substr(img.find_last_of('_') + 1);
    auto it = words.find(Lower(tail)); return it != words.end() ? it->second : tail;
}
// Player colour swatches: _colorIndex is an integer (the value keeps it at +8). The names were read off the
// swatches in the skirmish colour list: -1 is the "?" for random.
static std::string ColorWord(DWORD cih) {
    DWORD hash = D(D(cih + 0x20) + 0xC), n = D(hash), e = D(hash + 4);
    if (!hash || !e || n == 0 || n > 256) return "";
    for (DWORD i = 0; i < n; i++) {
        DWORD k = D(e + i * 8), v = D(e + i * 8 + 4);
        if (!k || !v || BlockText(k) != "_colorIndex") continue;
        static const char* names[] = { "Blue", "Yellow", "Green", "Orange", "Purple", "Red", "Light blue" };
        int idx = (int)D(v + 8);
        if (idx == -1) return "Random";
        return idx >= 0 && idx < 7 ? names[idx] : Fmt("color %d", idx + 1);
    }
    return "";
}
struct TextAt { std::string text; float x, y; bool pos; };
static void CollectText(DWORD cih, std::vector<TextAt>& out) {
    auto add = [&](DWORD c) {
        std::string t = Clean(Text(c)); if (t.empty()) return;
        for (auto& o : out) if (o.text == t) return; // buttons keep a copy of the caption per state
        DWORD ri = D(D(c + 0x20) + 4); float l = F(ri + 0x44), tp = F(ri + 0x48), r = F(ri + 0x4C), b = F(ri + 0x50);
        TextAt a{ t, 0, 0, false };
        if (r > l && b > tp && r - l < 5000) { Apply(World(c), (l + r) / 2, (tp + b) / 2, a.x, a.y); a.pos = true; }
        out.push_back(a);
    };
    if (CiType(cih) == T_TEXT) { add(cih); return; }
    int budget = 400;
    Walk(FirstChild(cih), 0, budget, [&](DWORD c, int) {
        if (!Visible(c)) return false;
        int t = CiType(c);
        if (t == T_TEXT) add(c);
        else if (t == T_SPRITE && Lower(Name(c)).find("customrender") != std::string::npos) {
            std::string w = ImageWord(c); if (w.empty()) w = ColorWord(c);
            bool dup = false;
            for (auto& o : out) if (o.text == w) dup = true;
            if (!w.empty() && !dup) out.push_back({ w, 0, 0, false });
            return false;
        }
        return true;
    });
}
static std::string Join(const std::vector<TextAt>& parts) {
    std::string s; for (auto& p : parts) { if (!s.empty()) s += ", "; s += p.text; if (s.size() > 300) break; }
    return s;
}
static std::string Label(DWORD cih) {
    std::vector<TextAt> parts; CollectText(cih, parts);
    // A plain button rarely holds its caption; the caption is a sibling text in the same clip.
    if (parts.empty() && D(cih + 0x1C)) CollectText(D(cih + 0x1C), parts);
    std::string s = Join(parts);
    return s.empty() ? Name(cih) : s;
}

static DWORD RootFirst();
static bool ButtonBoxW(DWORD cih, float& x, float& y);
static void DumpTree() {
    DWORD sim = D(L.simGlobal), at = AnimTarget();
    Log(Fmt("DUMP sim=%08X at=%08X focus=%08X roll=%08X press=%08X top=%08X mouse=%d,%d", sim, at,
        at ? D(at + L.focus) : 0, at ? D(at + L.rollOver) : 0, at ? D(at + L.onPress) : 0, at ? D(at + L.topMost) : 0,
        (int)D(L.mouseX), (int)D(L.mouseY)));
    if (!at) return;
    { std::string h; for (int i = 0; i < 0x80; i += 4) h += Fmt("%08X ", D(at + i)); Log("DUMP animTarget " + h); }
    DWORD bs = at + L.buttonSet;
    Log(Fmt("DUMP buttonSet %08X %08X %08X %08X", D(bs), D(bs + 4), D(bs + 8), D(bs + 12)));
    int budget = 5000, n = 0;
    Walk(RootFirst(), 0, budget, [&](DWORD c, int depth) {
        n++;
        int t = CiType(c); Matrix m = LocalMatrix(c);
        std::string line = Fmt("NODE %*s%08X t=%d %s name=\"%s\" m=[%.2f %.2f %.2f %.2f %.1f %.1f]", depth * 2, "", c, t,
            Visible(c) ? "vis" : "hid", Name(c).c_str(), m.a, m.b, m.c, m.d, m.x, m.y);
        { DWORD ri = D(D(c + 0x20) + 4); WORD clip = 0; ReadMem(ri + 0x1A, &clip, 2);
          DWORD fl = D(ri + 0x1C); line += Fmt(" depth=%d clip=%d fl=%X mask=%08X", (short)D(ri + 0x18), (short)clip, fl, D(ri + 0x20)); }
        if (t == T_SPRITE && Lower(Name(c)).find("customrender") != std::string::npos) {
            line += " props:"; for (auto& p : Props(c)) line += " " + p.first + "=" + p.second;
        }
        if (t == T_BUTTON) {
            float x = 0, y = 0; bool ok = ButtonBoxW(c, x, y);
            line += ok ? Fmt(" world=%.0f,%.0f", x, y) : " world=?";
        }
        if (t == T_TEXT) {
            DWORD ri = D(D(c + 0x20) + 4);
            line += Fmt(" var=\"%s\" bounds=[%.1f %.1f %.1f %.1f] text=\"%s\"", VarName(c).c_str(), F(ri + 0x44), F(ri + 0x48), F(ri + 0x4C), F(ri + 0x50), Resolve(Text(c)).substr(0, 200).c_str());
        }
        Log(line);
        return true;
    });
    Log(Fmt("DUMP %d nodes", n));
}

// ---------- main-thread tick ----------
static DWORD mainThread;
static HWND gameWindow;
static BOOL CALLBACK FindOwnWindow(HWND h, LPARAM) { if (IsWindowVisible(h)) { gameWindow = h; return FALSE; } return TRUE; }
static bool KeyPressed(int vk) {
    static bool down[256]; bool d = (GetAsyncKeyState(vk) & 0x8000) != 0; bool p = d && !down[vk]; down[vk] = d; return p;
}
// ---------- stage to window mapping ----------
// APT keeps the mouse in stage units ([mouseX], [mouseY]); the window is in pixels. The two are compared
// while the cursor rests, and a scale and offset per axis is fitted from two resting points far apart.
struct Fit { float sx = 1, ox = 0, sy = 1, oy = 0; bool ok = false; } fit;
struct Sample { float ax, ay; int cx, cy; };
static bool havePrev; static Sample prevSample;
static bool ClientCursor(POINT& p) {
    if (!GetCursorPos(&p) || !ScreenToClient(gameWindow, &p)) return false;
    RECT r; GetClientRect(gameWindow, &r); return p.x >= 0 && p.y >= 0 && p.x < r.right && p.y < r.bottom;
}
static void Calibrate() {
    static POINT lastPt{ -1, -1 }; static int still;
    POINT p; if (!ClientCursor(p)) { still = 0; return; }
    if (p.x != lastPt.x || p.y != lastPt.y) { lastPt = p; still = 0; return; }
    if (++still != 3) return; // resting for 3 ticks: APT has seen the move
    Sample s{ (float)(int)D(L.mouseX), (float)(int)D(L.mouseY), p.x, p.y };
    if (havePrev && fabsf(s.ax - prevSample.ax) > 20 && fabsf(s.ay - prevSample.ay) > 20) {
        Fit f; f.sx = (s.cx - prevSample.cx) / (s.ax - prevSample.ax); f.ox = s.cx - f.sx * s.ax;
        f.sy = (s.cy - prevSample.cy) / (s.ay - prevSample.ay); f.oy = s.cy - f.sy * s.ay;
        // Only a fit near the expected scale is trusted (a background window gives nonsense).
        RECT r; GetClientRect(gameWindow, &r); float expect = r.bottom / 768.0f;
        f.ok = expect > 0 && fabsf(f.sx / expect - 1) < 0.15f && fabsf(f.sy / expect - 1) < 0.15f;
        if (f.ok && (!fit.ok || fabsf(f.sx - fit.sx) > 0.01f || fabsf(f.ox - fit.ox) > 2 || fabsf(f.sy - fit.sy) > 0.01f || fabsf(f.oy - fit.oy) > 2)) {
            fit = f; Log(Fmt("MAP stage->window x*%.4f%+.1f y*%.4f%+.1f", fit.sx, fit.ox, fit.sy, fit.oy));
        }
    }
    prevSample = s; havePrev = true;
}
// Until the mouse has been seen at rest twice: the shell stage is 1366 x 768, scaled to the window height and
// centred (in an 800 x 600 window that's x*0.781-133, which the fitted mapping confirmed).
static void DefaultFit() {
    if (fit.ok) return;
    RECT r; if (!GetClientRect(gameWindow, &r) || r.bottom <= 0) return;
    float s = r.bottom / 768.0f;
    fit.sx = fit.sy = s; fit.ox = (r.right - 1366 * s) / 2; fit.oy = 0;
}
static bool OnScreen(float sx, float sy) {
    RECT r; GetClientRect(gameWindow, &r);
    float x = sx * fit.sx + fit.ox, y = sy * fit.sy + fit.oy;
    return x >= 0 && y >= 0 && x < r.right && y < r.bottom;
}
static POINT ToScreen(float sx, float sy) {
    POINT p{ (LONG)(sx * fit.sx + fit.ox + 0.5f), (LONG)(sy * fit.sy + fit.oy + 0.5f) };
    ClientToScreen(gameWindow, &p); return p;
}

// ---------- menu items ----------
// What can be pressed on screen, one item per control. "cih" is the control (a list row, dropdown, checkbox
// clip) or the button itself; "owner" is the dropdown a list row belongs to.
enum Kind { K_BUTTON, K_ROW, K_COMBO, K_CHECK, K_SCROLLUP, K_SCROLLDOWN, K_SKIP };
// group: the section it's in ("Player 2", "Rules"...), said when the selection moves into it; Tab moves
// between sections. value: a dropdown's current choice. slot: player number on the skirmish screens.
struct Item { DWORD cih, owner; Kind kind; std::string label; float x, y; bool pos; std::string group, value; int slot = 0; std::string column; };
static std::vector<Item> items;
static int current = -1;
static bool ButtonBox(DWORD cih, const Matrix& w, float& x, float& y) {
    // Button character: +20 vertex count, +24 vertices (x, y floats) of its hit area.
    DWORD ri = D(D(cih + 0x20) + 4), ch = ri ? D(ri + 4) : 0; if (!ch) return false;
    DWORD n = D(ch + 0x20), v = D(ch + 0x24);
    if (n < 3 || n > 1024 || !v) return false;
    std::vector<float> xy(n * 2); if (!ReadMem(v, xy.data(), n * 8)) return false;
    float l = 1e9f, t = 1e9f, r = -1e9f, b = -1e9f;
    for (DWORD i = 0; i < n; i++) { float px = xy[i * 2], py = xy[i * 2 + 1]; if (!(px == px) || fabsf(px) > 1e5f || fabsf(py) > 1e5f) return false; l = min(l, px); r = max(r, px); t = min(t, py); b = max(b, py); }
    if (r - l < 1 || b - t < 1) return false;
    Apply(w, (l + r) / 2, (t + b) / 2, x, y); return true;
}
static bool ButtonBoxW(DWORD cih, float& x, float& y) { return ButtonBox(cih, World(cih), x, y); }
// A button without any text is named after the nearest clip with a real instance name, in words
// ("expandButton" is the ComLink star at the top right).
static std::string NameFromClips(DWORD cih) {
    static const std::map<std::string, std::string> known = { { "expandbutton", "ComLink" }, { "defaultrules", "Default rules" } };
    int levels = 0;
    for (DWORD c = cih; c && levels < 6; c = D(c + 0x1C), levels++) {
        std::string l = Lower(Name(c));
        auto k = known.find(l); if (k != known.end()) return k->second;
        if (!l.compare(0, 13, "startposition") && isdigit((unsigned char)l[13])) return Fmt("Start position %d", atoi(l.c_str() + 13) + 1);
    }
    for (DWORD c = cih; c; c = D(c + 0x1C)) {
        std::string n = Name(c), l = Lower(n);
        if (n.empty() || l == "hitregion" || l.rfind("instance", 0) == 0 || l == "button" || l == "contentclip" || l == "visrefmc") continue;
        std::string words;
        for (size_t i = 0; i < n.size(); i++) {
            char ch = n[i];
            if (ch == '_') ch = ' ';
            if (i && isupper((unsigned char)ch) && islower((unsigned char)n[i - 1])) words += ' ';
            if (i && isdigit((unsigned char)ch) && isalpha((unsigned char)n[i - 1])) words += ' ';
            words += (char)tolower((unsigned char)ch);
        }
        // "holdFireStanceButton" is "hold fire stance button", not "... button button".
        for (const char* tail : { " mc", " btn", " button" }) {
            size_t n = strlen(tail);
            if (words.size() > n && !words.compare(words.size() - n, n, tail)) words.resize(words.size() - n);
        }
        return words + " button";
    }
    return "button";
}
static int scanNodes, scanButtons, scanHidden;
// What the last walk saw of a battle: buttons on the battle HUD, and whether a full-screen guard (a popup or
// the pause menu) covers everything drawn before it.
static int hudButtons; static bool sawGuard;
// The walk collects every button that can take a click and every shown text, in drawing order.
struct Rect { float l, t, r, b; bool Has(float x, float y) const { return x >= l && x <= r && y >= t && y <= b; } };
static Rect Intersect(const Rect& a, const Rect& b) { return { max(a.l, b.l), max(a.t, b.t), min(a.r, b.r), min(a.b, b.b) }; }
struct RawButton { DWORD cih; float x, y; };
struct ShownText { DWORD cih; std::string text; float l, r, y; };
static short Depth(DWORD cih) { DWORD ri = D(D(cih + 0x20) + 4); short d = 0; ReadMem(ri + 0x18, &d, 2); return d; }
static short ClipDepth(DWORD cih) { DWORD ri = D(D(cih + 0x20) + 4); short d = 0; ReadMem(ri + 0x1A, &d, 2); return d; }
// A mask's area: its shape (or the first shape inside it); shape characters keep left, top, right, bottom at +8.
static bool MaskRect(DWORD cih, const Matrix& w, Rect& out) {
    DWORD shape = CiType(cih) == T_SHAPE ? cih : 0; Matrix m = w;
    for (DWORD c = shape ? 0 : FirstChild(cih); c && !shape; c = D(c + 0x18)) if (CiType(c) == T_SHAPE) { shape = c; m = Mul(w, LocalMatrix(c)); }
    if (!shape) return false;
    DWORD ch = D(D(D(shape + 0x20) + 4) + 4); float b[4]; if (!ch || !ReadMem(ch + 8, b, sizeof b)) return false;
    if (!(b[2] > b[0] && b[3] > b[1]) || b[2] - b[0] > 1e5f) return false;
    float x0, y0, x1, y1; Apply(m, b[0], b[1], x0, y0); Apply(m, b[2], b[3], x1, y1);
    out = { min(x0, x1), min(y0, y1), max(x0, x1), max(y0, y1) }; return true;
}
static void Gather(DWORD first, const Matrix& parent, const Rect& clip, int depth, int& budget,
                   std::vector<RawButton>& buttons, std::vector<ShownText>& texts) {
    struct Mask { short from, to; Rect r; }; std::vector<Mask> masks;
    for (DWORD c = first; c && budget > 0; c = D(c + 0x18)) {
        budget--; scanNodes++;
        int type = CiType(c);
        // Movie roots and levels don't carry the visible bit; only clips and buttons are checked.
        if (type != T_ANIM && type != T_LEVEL && !Visible(c)) { scanHidden++; continue; }
        Matrix w = Mul(parent, LocalMatrix(c));
        // The battle HUD (sidebar, unit commands) isn't a menu: during a battle the keys stay with the game.
        // Its buttons are only counted, to know a battle is on.
        if (!_stricmp(Name(c).c_str(), "hud")) {
            std::vector<RawButton> hb; std::vector<ShownText> ht; bool guard = sawGuard;
            Gather(FirstChild(c), w, clip, depth + 1, budget, hb, ht);
            hudButtons += (int)hb.size(); sawGuard = guard;
            continue;
        }
        short d = Depth(c), cd = ClipDepth(c);
        if (cd > 0) { Rect r; if (MaskRect(c, w, r)) masks.push_back({ d, cd, r }); continue; } // masks aren't drawn
        Rect here = clip;
        for (auto& m : masks) if (d > m.from && d <= m.to) here = Intersect(here, m.r);
        if (type == T_BUTTON) {
            scanButtons++;
            std::string name = Lower(Name(c));
            // A shown guard (a button stretched over the whole screen, under a popup or during a transition)
            // takes every click, so nothing drawn before it can be pressed.
            bool guard = name.find("guard") != std::string::npos || name.find("shade") != std::string::npos;
            if (guard && fabsf(w.a) > 3 && fabsf(w.d) > 3) { buttons.clear(); texts.clear(); sawGuard = true; }
            float x, y;
            if (!guard && ButtonBox(c, w, x, y) && here.Has(x, y) && OnScreen(x, y)) buttons.push_back({ c, x, y });
        } else if (type == T_TEXT) {
            std::string t = Clean(Text(c));
            DWORD ri = D(D(c + 0x20) + 4); float l = F(ri + 0x44), tp = F(ri + 0x48), r = F(ri + 0x4C), b = F(ri + 0x50);
            if (!t.empty() && r > l && b > tp && r - l < 5000) {
                float x0, y0, x1, y1; Apply(w, l, tp, x0, y0); Apply(w, r, b, x1, y1);
                float cy = (y0 + y1) / 2;
                // Panels slid off the screen (the ComLink's account and chat panels) keep their texts shown.
                bool shown = OnScreen((x0 + x1) / 2, cy) || OnScreen(x0 + 4, cy);
                if (shown && (here.Has((x0 + x1) / 2, cy) || here.Has(x0 + 4, cy))) texts.push_back({ c, t, min(x0, x1), max(x0, x1), cy });
            }
        }
        if (depth < 40) Gather(FirstChild(c), w, here, depth + 1, budget, buttons, texts);
    }
}
// Which control a button belongs to, from the instance names of the clips above it.
static Kind ControlOf(DWORD button, DWORD& control, int& slot, std::string& column) {
    Kind kind = K_BUTTON; control = button; slot = 0; column.clear(); bool found = false;
    int levels = 0;
    for (DWORD a = D(button + 0x1C); a && levels < 12; a = D(a + 0x1C), levels++) {
        std::string n = Lower(Name(a));
        if (!n.compare(0, 7, "slotmc_")) { slot = atoi(n.c_str() + 7); break; }
        if (found) continue;
        if (n == "thumbmc" || !n.compare(0, 5, "track")) { kind = K_SKIP; found = true; }
        else if (n == "arrowtopmc") { kind = K_SCROLLUP; control = a; found = true; }
        else if (n == "arrowbottommc") { kind = K_SCROLLDOWN; control = a; found = true; }
        else if (!n.compare(0, 13, "listboxentity")) { kind = K_ROW; control = a; found = true; }
        else if (n.find("checkbox") != std::string::npos) { kind = K_CHECK; control = a; found = true; }
        else if (n.size() > 7 && (!n.compare(n.size() - 7, 7, "options") || !n.compare(n.size() - 8, 8, "dropdown"))) {
            kind = K_COMBO; control = a; found = true; column = n;
        }
    }
    return kind;
}
// A shown clip of that name up to three levels down (dropdowns wrap their parts in a contentClip).
static DWORD ChildNamed(DWORD cih, const char* name, int levels = 3) {
    for (DWORD c = FirstChild(cih); c; c = D(c + 0x18)) {
        if (!Visible(c)) continue;
        if (!_stricmp(Name(c).c_str(), name)) return c;
        if (levels > 1) if (DWORD f = ChildNamed(c, name, levels - 1)) return f;
    }
    return 0;
}
static bool Inside(DWORD node, DWORD ancestor) { for (DWORD c = node; c; c = D(c + 0x1C)) if (c == ancestor) return true; return false; }
// The caption of an unlabelled control: the closest shown text on the same line, not inside another control.
static std::string NearbyText(float x, float y, DWORD control, const std::vector<ShownText>& texts, const std::vector<DWORD>& controls) {
    const ShownText* best = nullptr; float bestDist = 420;
    for (auto& t : texts) {
        if (fabsf(t.y - y) > 16) continue;
        bool other = false; for (DWORD k : controls) if (k != control && Inside(t.cih, k)) { other = true; break; }
        if (other || Inside(t.cih, control)) continue;
        float dist = x < t.l ? t.l - x : x > t.r ? x - t.r : 0;
        if (dist < bestDist) { bestDist = dist; best = &t; }
    }
    return best ? best->text : "";
}
static std::string ColumnName(const std::string& clip) {
    static const std::map<std::string, std::string> names = {
        { "playerslotoptions", "slot" }, { "factionoptions", "army" }, { "personalityoptions", "computer opponent" },
        { "teamoptions", "team" }, { "coloroptions", "color" } };
    auto it = names.find(clip); return it == names.end() ? "" : it->second;
}
static std::string Texts(DWORD cih) { std::vector<TextAt> t; CollectText(cih, t); return Join(t); }
// The first top-level entry. The display list field holds a list state whose first dword is the first item;
// as a fallback, climb from the focused button to the top and back to the first sibling.
static bool LooksLikeCih(DWORD p) { int t = p ? CiType(p) : 0; return t >= 1 && t <= 16; }
static DWORD RootFirst() {
    DWORD at = AnimTarget(); if (!at) return 0;
    DWORD list = D(at + L.displayList);
    for (DWORD cand : { D(list), list })
        if (LooksLikeCih(cand) && D(cand + 0x14) == 0 && D(cand + 0x1C) == 0) return cand;
    DWORD c = D(at + L.focus); int guard = 0;
    while (c && D(c + 0x1C) && guard++ < 64) c = D(c + 0x1C);
    while (c && D(c + 0x14) && guard++ < 4096) c = D(c + 0x14);
    return LooksLikeCih(c) ? c : 0;
}
// Battle HUD controls, by the instance names of the clips they sit in. They're left out even when the HUD
// isn't inside the clip named "hud".
static bool HudButton(DWORD cih) {
    static const char* marks[] = { "stance", "sidebar", "commandbar", "techstore", "threatmeter", "exppanel", "coopcontrol",
        "hittest", "unitintro", "selectiondetails", "forcemove", "attackmove", "reversemove", "forceattack", "waypointmode",
        "planningmode", "advancedcommands", "radar", "minimap", "powermeter", "unitpanel", "hitarea" };
    int lv = 0;
    for (DWORD c = cih; c && lv < 16; c = D(c + 0x1C), lv++) {
        std::string n = Lower(Name(c));
        for (const char* m : marks) if (n.find(m) != std::string::npos) return true;
    }
    return false;
}
// The clip just under the movie root that holds a node: "gShellScreen", "gMessageBox", "hud"...
static std::string TopClip(DWORD cih) {
    DWORD below = cih; int lv = 0;
    for (DWORD c = cih; c && D(c + 0x1C) && lv < 64; c = D(c + 0x1C), lv++) below = c;
    return Lower(Name(below));
}
static bool ShellClip(const std::string& top) { return top == "gshellscreen" || top == "gmessagebox" || top == "gdisconnect"; }
// What the screen says besides its controls: its title, and a popup's message or a description.
static std::string screenHeader, screenText;
static bool inBattle, hasGroups;
// The section a control is in, by the clips above it (skirmish setup; other screens have none yet).
static std::string GroupOf(DWORD cih, int slot) {
    if (slot) return Fmt("Player %d", slot);
    int lv = 0;
    for (DWORD a = cih; a && lv < 14; a = D(a + 0x1C), lv++) {
        std::string n = Lower(Name(a));
        if (n == "rulespanel") return "Rules";
        if (n == "mappanel") return "Map";
        // Back, Load and Begin: a section for Tab, but with no name to say (a leading '_').
        if (n == "backbutton" || n == "playbutton" || n == "loadbutton") return "_buttons";
    }
    return "";
}
static std::vector<Item> BuildItems() {
    std::vector<Item> out; DWORD at = AnimTarget(); if (!at) return out;
    scanNodes = scanButtons = scanHidden = 0; hudButtons = 0; sawGuard = false;
    LoadRuntimeStrings();
    std::vector<RawButton> raw; std::vector<ShownText> texts;
    int budget = 8000; Gather(RootFirst(), Matrix{ 1, 0, 0, 1, 0, 0 }, Rect{ -1e9f, -1e9f, 1e9f, 1e9f }, 0, budget, raw, texts);
    // In a battle only menus count: a popup or the pause menu over the battle, or the shell's own screens.
    int markers = 0;
    { std::vector<RawButton> keep;
      for (auto& b : raw) { if (HudButton(b.cih)) { markers++; continue; } keep.push_back(b); }
      raw.swap(keep); }
    bool battle = hudButtons > 0 || markers > 0;
    if (battle != inBattle) { inBattle = battle; Log(battle ? Fmt("BATTLE on (%d HUD buttons, %d marked)", hudButtons, markers) : std::string("BATTLE off")); }
    if (battle && !sawGuard) {
        std::vector<RawButton> keep;
        for (auto& b : raw) if (ShellClip(TopClip(b.cih))) keep.push_back(b);
        static std::string loggedTops;
        for (auto& b : raw) { std::string t = TopClip(b.cih); if (!ShellClip(t) && loggedTops.find("|" + t + "|") == std::string::npos && loggedTops.size() < 400) {
            loggedTops += "|" + t + "|"; std::string chain; int lv = 0;
            for (DWORD c = b.cih; c && lv < 16; c = D(c + 0x1C), lv++) chain += Name(c) + "<";
            Log("BATTLE skipping buttons under \"" + t + "\": " + chain); } }
        raw.swap(keep);
    }
    // The message box and the network disconnect menu are always "shown" but stay empty until used: they
    // only count while they hold text besides their title (a message, a player name).
    for (const char* box : { "gmessagebox", "gdisconnect" }) {
        bool any = false, has = false;
        for (auto& b : raw) if (TopClip(b.cih) == box) { any = true; break; }
        if (!any) continue;
        for (auto& t : texts) if (TopClip(t.cih) == box && Lower(Name(t.cih)).find("title") == std::string::npos) { has = true; break; }
        if (has) continue;
        std::vector<RawButton> kb; for (auto& b : raw) if (TopClip(b.cih) != box) kb.push_back(b); raw.swap(kb);
        std::vector<ShownText> kt; for (auto& t : texts) if (TopClip(t.cih) != box) kt.push_back(t); texts.swap(kt);
    }
    // Group the buttons into controls, in drawing order (an open dropdown's choices follow the dropdown).
    struct Pending { Kind kind; DWORD control; int slot; std::string column; RawButton b; };
    std::vector<Pending> list; std::vector<DWORD> controls;
    for (auto& b : raw) {
        Pending p{ K_BUTTON, 0, 0, "", b };
        p.kind = ControlOf(b.cih, p.control, p.slot, p.column);
        if (p.kind == K_SKIP) continue;
        bool seen = false; for (auto& q : list) if (q.control == p.control) { seen = true; break; }
        if (seen) continue;
        list.push_back(p); controls.push_back(p.control);
    }
    // Texts outside every control: the title and message first (titleTF, titleBar, messageTF,
    // descriptionText...), then the rest for F9. In a battle only popups and menus over it.
    { std::string title, body, rest; std::vector<std::string> seenTexts;
      for (auto& t : texts) {
          bool inControl = false; for (DWORD k : controls) if (Inside(t.cih, k)) { inControl = true; break; }
          if (inControl || (battle && !sawGuard && !ShellClip(TopClip(t.cih)))) continue;
          if (std::find(seenTexts.begin(), seenTexts.end(), t.text) != seenTexts.end()) continue;
          seenTexts.push_back(t.text);
          std::string n = Lower(Name(t.cih)); if (n.empty()) n = Lower(Name(D(t.cih + 0x1C)));
          std::string& to = (n.find("title") != std::string::npos || n.find("header") != std::string::npos) ? title
              : (n.find("message") != std::string::npos || n.find("desc") != std::string::npos) ? body : rest;
          if (!to.empty()) to += ". ";
          to += t.text;
      }
      screenHeader = title; if (!body.empty()) screenHeader += (screenHeader.empty() ? "" : ". ") + body;
      screenText = screenHeader; if (!rest.empty()) screenText += (screenText.empty() ? "" : ". ") + rest;
      if (screenHeader.size() > 1200) screenHeader.resize(1200);
      if (screenText.size() > 3000) screenText.resize(3000); }
    for (auto& p : list) {
        Item it{ p.control, 0, p.kind, "", p.b.x, p.b.y, true };
        it.slot = p.slot; it.column = p.column; it.group = GroupOf(p.control, p.slot);
        for (DWORD a = D(p.control + 0x1C); a; a = D(a + 0x1C))
            for (auto& q : list) if (q.kind == K_COMBO && q.control == a) { it.owner = a; break; }
        // Inside a section the section's name is said on entering it, so labels don't repeat it.
        std::string slot = p.slot && it.group.empty() ? Fmt("Player %d ", p.slot) : "";
        switch (p.kind) {
        case K_ROW: {
            std::vector<TextAt> t; CollectText(p.control, t);
            bool mapRow = false; for (DWORD a = D(p.control + 0x1C); a && !mapRow; a = D(a + 0x1C)) mapRow = !_stricmp(Name(a).c_str(), "mapList");
            if (mapRow && t.size() == 2 && isdigit((unsigned char)t[1].text[0])) t[1].text += " players";
            it.label = Join(t); if (it.label.empty()) it.label = "empty row"; break;
        }
        case K_SCROLLUP: it.label = "scroll up"; break;
        case K_SCROLLDOWN: it.label = "scroll down"; break;
        case K_CHECK: {
            std::string cap = Texts(p.control);
            if (cap.empty()) cap = NearbyText(p.b.x, p.b.y, p.control, texts, controls);
            if (cap.empty()) cap = NameFromClips(p.b.cih);
            // The check mark clip's frame (inst+10): 7 empty, 15 ticked, seen on the crates checkbox.
            // Other frames are the hover animation; the state last seen still holds then.
            static std::map<DWORD, std::string> lastState; std::string state;
            if (DWORD mark = ChildNamed(p.control, "checkBoxMC")) {
                DWORD f = D(D(mark + 0x20) + 0x10);
                state = f == 15 ? ", checked" : f == 7 ? ", not checked" : "";
                if (!state.empty()) lastState[p.control] = state;
                else { state = lastState[p.control]; static int logged; if (logged++ < 20) Log(Fmt("CHECKBOX %s frame %u", cap.c_str(), f)); }
            }
            it.label = slot + cap + ", checkbox" + state; break;
        }
        case K_COMBO: {
            // Pressing the current choice opens the list; its value is the text inside it.
            DWORD sel = ChildNamed(p.control, "currentSelection"); std::string value = sel ? Texts(sel) : "";
            static std::vector<DWORD> logged;
            if (value.empty() && std::find(logged.begin(), logged.end(), p.control) == logged.end() && logged.size() < 20) {
                logged.push_back(p.control); std::string kids;
                for (DWORD c = FirstChild(p.control); c && kids.size() < 300; c = D(c + 0x18)) kids += Fmt("%s(%d,%s) ", Name(c).c_str(), CiType(c), Visible(c) ? "v" : "h");
                Log(Fmt("COMBO %08X %s sel=%08X kids: %s", p.control, Name(p.control).c_str(), sel, kids.c_str()));
            }
            if (sel) for (auto& b : raw) if (Inside(b.cih, sel)) { it.x = b.x; it.y = b.y; break; }
            std::string col = ColumnName(p.column);
            if (col.empty()) col = NearbyText(p.b.x, p.b.y, p.control, texts, controls);
            if (col.empty()) { col = NameFromClips(p.control); if (col.size() > 7) col.resize(col.size() - 7); }
            it.value = value;
            it.label = slot + col + (value.empty() ? "" : ": " + value) + ", dropdown"; break;
        }
        default: {
            std::vector<TextAt> t; CollectText(p.b.cih, t);
            if (t.empty() && D(p.b.cih + 0x1C)) CollectText(D(p.b.cih + 0x1C), t);
            it.label = Join(t);
            // Captions that don't say what the button does, by the clip they're in.
            static const std::map<std::string, std::string> renames = { { "defaultrules", "Default rules" } };
            int lv = 0;
            for (DWORD a = p.b.cih; a && lv < 4; a = D(a + 0x1C), lv++) { auto r = renames.find(Lower(Name(a))); if (r != renames.end()) { it.label = r->second; break; } }
            if (it.label.empty()) it.label = NameFromClips(p.b.cih);
        }
        }
        out.push_back(it);
    }
    // A closed or open player slot only needs its slot choice; a human player has no computer opponent.
    { std::vector<int> emptySlots;
      for (auto& it : out) if (it.slot && it.column == "playerslotoptions") {
          std::string v = Lower(it.value); if (v == "closed" || v == "open") emptySlots.push_back(it.slot); }
      std::vector<DWORD> dropped;
      auto open = [&](const Item& c) { for (auto& o : out) if (o.owner == c.cih) return true; return false; };
      std::vector<Item> keep;
      for (auto& it : out) {
          bool drop = false;
          if (it.kind == K_COMBO && it.slot && it.column != "playerslotoptions" && !open(it)) {
              if (std::find(emptySlots.begin(), emptySlots.end(), it.slot) != emptySlots.end()) drop = true;
              if (it.column == "personalityoptions" && it.value.empty()) drop = true;
          }
          if (drop) dropped.push_back(it.cih); else keep.push_back(it);
      }
      out.clear();
      for (auto& it : keep) if (std::find(dropped.begin(), dropped.end(), it.owner) == dropped.end()) out.push_back(it); }
    // Sections in reading order: rules, map, players 1 to 6 (each left to right; they're drawn last to first),
    // then the screen's own buttons. A dropdown's open choices stay right after it.
    hasGroups = false; for (auto& it : out) if (!it.group.empty()) hasGroups = true;
    if (hasGroups) {
        auto rank = [](const Item& it) {
            if (it.group == "Rules") return 1; if (it.group == "Map") return 2; if (it.slot) return 3;
            if (it.group == "_buttons") return 4; return 5; };
        std::vector<size_t> primary; for (size_t i = 0; i < out.size(); i++) if (!out[i].owner) primary.push_back(i);
        std::stable_sort(primary.begin(), primary.end(), [&](size_t a, size_t b) {
            int ra = rank(out[a]), rb = rank(out[b]); if (ra != rb) return ra < rb;
            if (ra == 3) { if (out[a].slot != out[b].slot) return out[a].slot < out[b].slot; return out[a].x < out[b].x; }
            return false; });
        std::vector<Item> sorted;
        for (size_t i : primary) { sorted.push_back(out[i]); for (auto& o : out) if (o.owner == out[i].cih) sorted.push_back(o); }
        for (auto& o : out) if (o.owner && std::find_if(sorted.begin(), sorted.end(), [&](const Item& s) { return s.cih == o.cih; }) == sorted.end()) sorted.push_back(o);
        out.swap(sorted);
    }
    return out;
}

// ---------- input ----------
static void MoveTo(const Item& it) { POINT p = ToScreen(it.x, it.y); SetCursorPos(p.x, p.y); }
static void MouseButton(bool down) {
    INPUT in{}; in.type = INPUT_MOUSE; in.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP; SendInput(1, &in, sizeof in);
}
enum Act { A_NONE, A_UP, A_DOWN, A_ENTER, A_HOME, A_END, A_NEXTGROUP, A_PREVGROUP, A_LEFT, A_RIGHT };
static std::atomic<int> pendingKey{ A_NONE };
static DWORD clickDownAt, clickUpAt;
static void Click(const Item& it) { MoveTo(it); clickDownAt = GetTickCount() + 60; clickUpAt = clickDownAt + 60; }
// What was last announced as the screen, so a change the mod made itself isn't announced again.
static std::string seenKey, announcedKey, announcedHeader; static DWORD changedAt;
static std::string ScreenKey(const std::vector<Item>& v) { std::string key; for (auto& it : v) key += it.label + "|"; return key + "#" + screenHeader; }
static void MarkAnnounced() { seenKey = announcedKey = ScreenKey(items); announcedHeader = screenHeader; changedAt = GetTickCount(); }
// Which keys the mod takes besides Up, Down, Home, End and Enter (read by the message hook).
static std::atomic<bool> comboSelected{ false }, groupsShown{ false };
static void UpdateKeyFlags() {
    comboSelected = current >= 0 && current < (int)items.size() && items[current].kind == K_COMBO;
    groupsShown = hasGroups;
}
// The list box a row or scroll arrow belongs to: the nearest clip above it that holds the scroll arrows.
static DWORD ListOf(const Item& it) {
    if (it.kind != K_ROW && it.kind != K_SCROLLUP && it.kind != K_SCROLLDOWN) return 0;
    int lv = 0;
    for (DWORD a = D(it.cih + 0x1C); a && lv < 6; a = D(a + 0x1C), lv++)
        if (ChildNamed(a, "arrowBottomMC", 4) || ChildNamed(a, "arrowTopMC", 4)) return a;
    return 0;
}
// A list scrolled by the mod: once the game has moved it, the first row that wasn't shown before is selected.
struct PendingScroll { DWORD list = 0; bool down = false; DWORD at = 0; std::vector<std::string> before; std::string from; } scroll;
static std::string endOfList; // the row where the last scroll found nothing more, so the next press moves on
// The row last pressed in each list (the chosen map), said as "selected".
static std::map<DWORD, std::string> chosenRow;
// Up and Down move among these: while a dropdown is open, only it and its choices.
static std::vector<int> NavSet() {
    std::vector<int> nav; DWORD open = 0;
    if (current >= 0 && current < (int)items.size()) {
        const Item& c = items[current];
        if (c.owner) open = c.owner;
        else for (auto& it : items) if (it.owner == c.cih) { open = c.cih; break; }
    }
    for (int i = 0; i < (int)items.size(); i++) if (!open || items[i].cih == open || items[i].owner == open) nav.push_back(i);
    return nav;
}
static std::vector<std::string> RowsOf(DWORD list, std::vector<int>* at = nullptr) {
    std::vector<std::string> rows;
    for (int i = 0; i < (int)items.size(); i++) if (items[i].kind == K_ROW && ListOf(items[i]) == list) { rows.push_back(items[i].label); if (at) at->push_back(i); }
    return rows;
}
static std::vector<int> ChoicesOf(DWORD combo) {
    std::vector<int> rows; for (int i = 0; i < (int)items.size(); i++) if (items[i].owner == combo && items[i].kind == K_ROW) rows.push_back(i);
    return rows;
}
// Down on the last shown row of a list (or Up on the first) presses its scroll arrow instead.
static bool ScrollInstead(bool down) {
    if (current < 0 || items[current].kind != K_ROW) return false;
    if (endOfList == items[current].label) { endOfList.clear(); return false; }
    DWORD list = ListOf(items[current]); if (!list) return false;
    std::vector<int> rows; std::vector<std::string> labels = RowsOf(list, &rows);
    if (rows.empty() || (down ? rows.back() : rows.front()) != current) return false;
    for (auto& it : items)
        if (it.kind == (down ? K_SCROLLDOWN : K_SCROLLUP) && ListOf(it) == list) {
            Click(it); scroll.list = list; scroll.down = down; scroll.at = GetTickCount() + 350; scroll.before = labels; scroll.from = items[current].label;
            Log(Fmt("SCROLL %s from \"%s\"", down ? "down" : "up", scroll.from.c_str()));
            return true;
        }
    return false;
}
static std::string spokenGroup; // the section last said, so it's said again only on entering another
static void Say(int i) {
    const Item& it = items[i];
    std::string sel;
    if (it.kind == K_ROW && !it.owner) { auto c = chosenRow.find(ListOf(it)); if (c != chosenRow.end() && c->second == it.label) sel = ", selected"; }
    // Inside an open dropdown the position counts that list's choices (the scroll arrows aren't choices).
    if (it.owner && it.kind == K_ROW) {
        int n = 0, at = 0;
        for (int k = 0; k < (int)items.size(); k++) if (items[k].owner == it.owner && items[k].kind == K_ROW) { n++; if (k == i) at = n; }
        Speak(Fmt("%s, %d of %d", it.label.c_str(), at, n));
    } else {
        // In a screen with sections the position counts the section: "Player 2, army: Soviets, dropdown, 2 of 5".
        std::string prefix;
        if (hasGroups && it.group != spokenGroup && !it.group.empty() && it.group[0] != '_') prefix = it.group + ", ";
        if (!it.owner) spokenGroup = it.group;
        int n = 0, at = 0;
        if (hasGroups) { for (int k = 0; k < (int)items.size(); k++) if (!items[k].owner && items[k].group == it.group) { n++; if (k == i) at = n; } }
        else { n = (int)items.size(); at = i + 1; }
        Speak(Fmt("%s%s%s, %d of %d", prefix.c_str(), it.label.c_str(), sel.c_str(), at, n));
    }
    Log(Fmt("NAV %d/%d \"%s\" stage %.0f,%.0f", i + 1, (int)items.size(), it.label.c_str(), it.x, it.y));
}
// Left and Right on a closed dropdown: the mod opens it, presses the next or previous choice and says the
// dropdown's new value. Past the shown choices it scrolls the list; at the end it closes it again.
struct PendingChange { DWORD combo = 0; int dir = 0, stage = 0, tries = 0; DWORD at = 0; std::string from; std::vector<std::string> lastRows; } change;
static bool StartChange(int dir) {
    if (current < 0 || items[current].kind != K_COMBO) return false;
    if (!ChoicesOf(items[current].cih).empty()) return false; // already open: Up and Down pick
    change = PendingChange{}; change.combo = items[current].cih; change.dir = dir; change.stage = 1; change.at = GetTickCount() + 450; change.from = items[current].value;
    Click(items[current]);
    Log(Fmt("CHANGE %s \"%s\" from \"%s\"", dir > 0 ? "next" : "previous", items[current].label.c_str(), change.from.c_str()));
    return true;
}
static void EndChange() { change.combo = 0; MarkAnnounced(); UpdateKeyFlags(); }
static void StepChange(DWORD now) {
    items = BuildItems(); current = -1;
    for (int i = 0; i < (int)items.size(); i++) if (items[i].cih == change.combo) current = i;
    std::vector<int> rows = ChoicesOf(change.combo);
    if (change.stage == 1) {
        if (rows.empty()) {
            if (++change.tries < 3) { change.at = now + 300; return; } // the list hasn't opened yet
            Speak(current >= 0 ? items[current].label : "Dropdown did not open"); EndChange(); return;
        }
        std::vector<std::string> labels; for (int r : rows) labels.push_back(items[r].label);
        int idx = -1; for (int k = 0; k < (int)rows.size(); k++) if (!_stricmp(labels[k].c_str(), change.from.c_str())) idx = k;
        int target = idx < 0 ? (change.dir > 0 ? 0 : (int)rows.size() - 1) : idx + change.dir;
        if (target >= 0 && target < (int)rows.size()) {
            Click(items[rows[target]]); change.stage = 2; change.tries = 0; change.at = now + 450;
            Log(Fmt("CHANGE pick \"%s\"", labels[target].c_str()));
            return;
        }
        // Past the shown choices: scroll, unless the last scroll didn't move the list.
        if (labels != change.lastRows && change.tries < 12)
            for (auto& it : items) if (it.owner == change.combo && it.kind == (change.dir > 0 ? K_SCROLLDOWN : K_SCROLLUP)) {
                change.lastRows = labels; change.tries++; Click(it); change.at = now + 350; return;
            }
        if (current >= 0) Click(items[current]); // nothing further: close the list
        change.stage = 3; change.tries = 0; change.at = now + 450;
        return;
    }
    if (!rows.empty() && change.tries++ < 2) { change.at = now + 300; return; } // still closing
    if (current >= 0) {
        MoveTo(items[current]);
        Speak((change.stage == 3 ? std::string(change.dir > 0 ? "Last choice. " : "First choice. ") : std::string()) + items[current].label);
    }
    EndChange();
}
static void DoKey(int key) {
    // The same control is found again after a rescan (the list can change between key presses).
    DWORD keep = current >= 0 && current < (int)items.size() ? items[current].cih : 0;
    items = BuildItems(); current = -1;
    for (int i = 0; i < (int)items.size(); i++) if (items[i].cih == keep) current = i;
    if (items.empty()) { Speak("No buttons"); return; }
    if (key == A_ENTER) {
        if (current < 0) { Speak("Nothing selected"); return; }
        const Item& it = items[current];
        Click(it); endOfList.clear();
        Log(Fmt("CLICK \"%s\"", it.label.c_str()));
        if (it.kind == K_ROW && !it.owner) { chosenRow[ListOf(it)] = it.label; Speak(it.label + ", selected"); }
        return;
    }
    if (key == A_LEFT || key == A_RIGHT) { if (!StartChange(key == A_RIGHT ? 1 : -1)) Say(current); return; }
    if (key == A_NEXTGROUP || key == A_PREVGROUP) {
        // The first control of each section, in order.
        std::vector<int> heads; std::string last = "\x01";
        for (int i = 0; i < (int)items.size(); i++) if (!items[i].owner && items[i].group != last) { heads.push_back(i); last = items[i].group; }
        if (heads.empty()) return;
        int h = -1; for (int k = 0; k < (int)heads.size(); k++) if (current >= heads[k]) h = k;
        int n = (int)heads.size();
        h = key == A_NEXTGROUP ? (h + 1) % n : h < 0 ? n - 1 : (h + n - 1) % n;
        current = heads[h]; spokenGroup.clear(); endOfList.clear();
        MoveTo(items[current]); Say(current);
        return;
    }
    if ((key == A_DOWN || key == A_UP) && ScrollInstead(key == A_DOWN)) return;
    std::vector<int> nav = NavSet(); int n = (int)nav.size();
    int at = -1; for (int k = 0; k < n; k++) if (nav[k] == current) at = k;
    if (key == A_HOME) at = 0;
    else if (key == A_END) at = n - 1;
    else if (key == A_DOWN) at = at < 0 ? 0 : (at + 1) % n;
    else if (key == A_UP) at = at < 0 ? n - 1 : (at + n - 1) % n;
    current = nav[at]; endOfList.clear();
    MoveTo(items[current]); Say(current);
}
// After the mod pressed a scroll arrow: the row that came into view, or "end of list".
static void FinishScroll() {
    items = BuildItems(); current = -1;
    std::vector<int> rows; std::vector<std::string> labels = RowsOf(scroll.list, &rows);
    int pick = -1;
    if (scroll.down) { for (size_t k = 0; k < rows.size() && pick < 0; k++) if (std::find(scroll.before.begin(), scroll.before.end(), labels[k]) == scroll.before.end()) pick = rows[k]; }
    else { for (size_t k = rows.size(); k-- > 0 && pick < 0;) if (std::find(scroll.before.begin(), scroll.before.end(), labels[k]) == scroll.before.end()) pick = rows[k]; }
    if (pick >= 0) { current = pick; MoveTo(items[current]); Say(current); }
    else {
        for (int i = 0; i < (int)items.size(); i++) if (items[i].kind == K_ROW && items[i].label == scroll.from && ListOf(items[i]) == scroll.list) current = i;
        if (current >= 0) MoveTo(items[current]);
        endOfList = scroll.from;
        Speak(scroll.down ? "End of list" : "Top of list");
    }
    scroll.list = 0; MarkAnnounced();
}
static void NavTick(DWORD now) {
    if (clickDownAt && now >= clickDownAt) { MouseButton(true); clickDownAt = 0; }
    if (clickUpAt && now >= clickUpAt) { MouseButton(false); clickUpAt = 0; }
    if (scroll.list && !clickUpAt && now >= scroll.at) FinishScroll();
    if (change.combo && !clickUpAt && now >= change.at) StepChange(now);
    int key = pendingKey.exchange(A_NONE);
    if (key && !scroll.list && !change.combo) { DoKey(key); UpdateKeyFlags(); }
}
// The menus are mouse only, so Up, Down, Home, End and Enter are taken from the game while it shows a menu;
// Tab, Shift+Tab, Page Up and Page Down too on screens with sections, and Left and Right on a dropdown.
// Scroll Lock turns that off and on, for any screen where the game needs those keys itself.
static std::atomic<bool> navActive{ false }, navEnabled{ true };
static bool FilterKey(MSG* m, bool removing) {
    if (!navActive || !navEnabled || !m) return false;
    UINT msg = m->message; WPARAM k = m->wParam;
    bool down = msg == WM_KEYDOWN, up = msg == WM_KEYUP;
    int act = A_NONE;
    switch (k) {
    case VK_UP: act = A_UP; break; case VK_DOWN: act = A_DOWN; break; case VK_RETURN: act = A_ENTER; break;
    case VK_HOME: act = A_HOME; break; case VK_END: act = A_END; break;
    case VK_TAB: if (groupsShown) act = GetKeyState(VK_SHIFT) < 0 ? A_PREVGROUP : A_NEXTGROUP; break;
    case VK_NEXT: if (groupsShown) act = A_NEXTGROUP; break; case VK_PRIOR: if (groupsShown) act = A_PREVGROUP; break;
    case VK_LEFT: if (comboSelected) act = A_LEFT; break; case VK_RIGHT: if (comboSelected) act = A_RIGHT; break;
    }
    bool key = (down || up) && act != A_NONE;
    bool chr = msg == WM_CHAR && (k == '\r' || (k == '\t' && groupsShown));
    if (!key && !chr) return false;
    if (removing && down) pendingKey = act;
    m->message = WM_NULL;
    return true;
}

static void Tick() {
    static DWORD last; DWORD now = GetTickCount();
    if (L.ok && gameWindow) NavTick(now);
    if (now - last < 50) return; last = now;
    if (!L.ok) return;
    bool fg = GetForegroundWindow() == gameWindow;
    if (fg && KeyPressed(VK_F11)) { DumpTree(); Speak("Menu written to the log"); }
    if (fg && KeyPressed(VK_SCROLL)) { navEnabled = !navEnabled; Speak(navEnabled ? "Menu keys on" : "Menu keys off"); }
    // F9: everything the screen says besides its controls, then the selected control.
    if (fg && KeyPressed(VK_F9)) {
        BuildItems(); std::string s = screenText;
        if (current >= 0 && current < (int)items.size()) s += (s.empty() ? "" : ". ") + items[current].label;
        Speak(s.empty() ? "No text on this screen" : s);
    }
    DefaultFit(); if (fg) Calibrate();
    // Every 250 ms: the buttons on screen. A new screen is announced once it has settled for half a second.
    static DWORD lastScan;
    if (now - lastScan >= 250 && !scroll.list && !change.combo) {
        lastScan = now;
        std::vector<Item> fresh = BuildItems();
        std::string key = ScreenKey(fresh);
        groupsShown = hasGroups;
        navActive = fg && !fresh.empty();
        static bool wasFg = true; if (fg != wasFg) { wasFg = fg; Log(fg ? "Game in front" : "Game in background"); }
        if (key != seenKey) { seenKey = key; changedAt = now; Log(Fmt("SCAN %d buttons: %s", (int)fresh.size(), key.substr(0, 300).c_str())); }
        // Diagnostics while nothing is found: what the walk saw, and one full dump when a button has focus.
        static DWORD lastStat; static bool dumped;
        if (fresh.empty() && now - lastStat > 5000) {
            lastStat = now; DWORD at = AnimTarget(), focus = at ? D(at + L.focus) : 0;
            Log(Fmt("SCAN empty: %d nodes, %d buttons, %d hidden, root %08X, focus %08X type %d", scanNodes, scanButtons, scanHidden, at ? D(at + L.displayList) : 0, focus, focus ? CiType(focus) : 0));
            if (focus && !dumped) { dumped = true; DumpTree(); }
        }
        static bool dumpedFull; // one dump of the first settled screen, for the log
        if (!fresh.empty() && !dumpedFull && now - changedAt > 3000) { dumpedFull = true; DumpTree(); }
        if (key != announcedKey && now - changedAt >= 500 && fg) {
            std::string oldKey = announcedKey; announcedKey = key;
            std::string labels = key.substr(0, key.rfind('#')), oldLabels = oldKey.substr(0, oldKey.rfind('#') == std::string::npos ? 0 : oldKey.rfind('#'));
            bool newHeader = screenHeader != announcedHeader; announcedHeader = screenHeader;
            std::string header = newHeader && !screenHeader.empty() ? screenHeader + ". " : "";
            bool had = current >= 0 && current < (int)items.size();
            DWORD keep = had ? items[current].cih : 0, keepOwner = had ? items[current].owner : 0;
            std::string oldLabel = had ? items[current].label : "";
            items = fresh; current = -1;
            for (int i = 0; i < (int)items.size(); i++) if (items[i].cih == keep) current = i;
            Log(Fmt("SCREEN %d items: %s", (int)items.size(), key.substr(0, 1500).c_str()));
            if (newHeader) Log("HEADER " + screenHeader.substr(0, 600));
            if (labels != oldLabels && current < 0) spokenGroup.clear();
            UpdateKeyFlags();
            if (current < 0 && keepOwner) // a choice in a dropdown list was taken and the list closed
                for (int i = 0; i < (int)items.size(); i++) if (items[i].cih == keepOwner) current = i;
            int choices = 0; if (current >= 0) for (auto& it : items) if (it.owner == items[current].cih) choices++;
            if (labels == oldLabels) { if (!header.empty()) Speak(screenHeader, false); } // only the text changed, e.g. a description
            else if (current >= 0 && keepOwner && items[current].cih == keepOwner) Speak(header + items[current].label);
            else if (current >= 0 && choices) Speak(header + Fmt("%d choices", choices), header.empty() ? false : true); // the dropdown opened
            else if (current >= 0 && items[current].label != oldLabel) Speak(header + items[current].label); // e.g. checkbox
            else if (current >= 0) Speak(header + Fmt("%d items", (int)items.size()), !header.empty()); // a menu opened under it
            else if (!items.empty()) Speak(header + Fmt("%d items. %s", (int)items.size(), items[0].label.c_str()));
            else if (!header.empty()) Speak(screenHeader);
            UpdateKeyFlags();
        }
    }
}
static void MaybeTick() {
    DWORD tid = GetCurrentThreadId();
    if (!mainThread) {
        EnumThreadWindows(tid, FindOwnWindow, 0);
        if (!gameWindow) return;
        mainThread = tid; Log(Fmt("Main thread %u, window %08X", tid, (DWORD)gameWindow));
        ResolveApt();
    }
    if (tid == mainThread) Tick();
}

// ---------- IAT hooks ----------
using PeekFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT, UINT);
using GetFn = BOOL(WINAPI*)(LPMSG, HWND, UINT, UINT);
static PeekFn realPeek; static GetFn realGet;
static BOOL WINAPI HookPeek(LPMSG m, HWND h, UINT a, UINT b, UINT r) {
    MaybeTick(); BOOL got = realPeek(m, h, a, b, r);
    if (got) FilterKey(m, (r & PM_REMOVE) != 0);
    return got;
}
static BOOL WINAPI HookGet(LPMSG m, HWND h, UINT a, UINT b) {
    MaybeTick(); BOOL got = realGet(m, h, a, b);
    if (got > 0) FilterKey(m, true);
    return got;
}
static void* PatchImport(HMODULE mod, const char* dll, const char* fn, void* hook) {
    BYTE* base = (BYTE*)mod; auto dos = (IMAGE_DOS_HEADER*)base; auto nt = (IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
    auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (auto imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; imp++) {
        if (_stricmp((char*)(base + imp->Name), dll)) continue;
        auto names = (IMAGE_THUNK_DATA*)(base + imp->OriginalFirstThunk), addrs = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, addrs++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            auto ibn = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((char*)ibn->Name, fn)) continue;
            DWORD old; VirtualProtect(&addrs->u1.Function, 4, PAGE_READWRITE, &old);
            void* prev = (void*)addrs->u1.Function; addrs->u1.Function = (DWORD)hook;
            VirtualProtect(&addrs->u1.Function, 4, old, &old);
            return prev;
        }
    }
    return nullptr;
}
static DWORD WINAPI Init(void*) {
    HMODULE game = GetModuleHandleW(nullptr);
    char exe[MAX_PATH]; GetModuleFileNameA(game, exe, MAX_PATH);
    Log(Fmt("RA3 Access %s in %s", VERSION, exe));
    previousFilter = SetUnhandledExceptionFilter(CrashFilter);
    realPeek = (PeekFn)PatchImport(game, "USER32.dll", "PeekMessageA", (void*)HookPeek);
    realGet = (GetFn)PatchImport(game, "USER32.dll", "GetMessageA", (void*)HookGet);
    Log(Fmt("Hooks: PeekMessageA %s, GetMessageA %s", realPeek ? "ok" : "missing", realGet ? "ok" : "missing"));
    LoadStrings();
    FindStringManager();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD reason, void*) {
    if (reason != DLL_PROCESS_ATTACH) return TRUE;
    self = h; DisableThreadLibraryCalls(h);
    // Without the real winmm nothing that uses it could work, so the load fails and Windows says why.
    if (!LoadRealWinmm()) return FALSE;
    wchar_t path[MAX_PATH]; GetModuleFileNameW(h, path, MAX_PATH);
    dllDir = path; dllDir.resize(dllDir.find_last_of(L'\\') + 1);
    modDir = dllDir + L"RA3Access\\";
    wchar_t local[MAX_PATH]; GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    dataDir = std::wstring(local) + L"\\RA3 Access\\"; CreateDirectoryW(dataDir.c_str(), nullptr);
    // Only the game itself: World Builder, also in the Data folder, loads winmm too.
    wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring e = exe; for (auto& c : e) c = towlower(c);
    if (e.find(L".game") == std::wstring::npos) return TRUE;
    RotateLogs();
    wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    CloseHandle(CreateThread(nullptr, 0, SpeechWorker, nullptr, 0, nullptr));
    CloseHandle(CreateThread(nullptr, 0, Init, nullptr, 0, nullptr));
    return TRUE;
}
