// ================= Native hi-res text layer (runtime FreeType) =================
// Keeps the engine layout at 1920x1080: redirects the engine's text-layer FBO
// (logical FBO 3 / texture 14) to a hi-res FBO sized to the window, scales the
// design viewport, and on glyph draw calls replaces the CPU-uploaded 1024x1024
// FreeType atlas by a hi-res atlas rasterized at runtime with FreeType
// (autohint, same hinting mode as the engine) from the game's own font, which
// is located in process memory (the engine has it loaded) or from an optional
// user-supplied font file. Configuration: fsn_patch.ini next to the game exe.
#include <vector>
#include <unordered_map>
#include <algorithm>
#include <cmath>
#include <string>

struct HiConfig {
    bool enabled = true;
    bool scaleAuto = true;
    double scale = 4.0 / 3.0;
    std::string fontPath;
    std::vector<int> sizes;
    std::vector<std::pair<unsigned, unsigned>> ranges;
    bool lanczos = true;
    float sharpness = 0.60f;
    bool skipNotice = true;
    bool keepFullscreen = true;
    bool debugLog = false;
    HiConfig() {
        sizes = {44, 40, 38, 20, 18};
        ranges = {{0x20, 0x24F}, {0x2000, 0x206F}, {0x2190, 0x21FF}, {0x2200, 0x22FF},
                  {0x2500, 0x25FF}, {0x2600, 0x266F}, {0x2E00, 0x2E7F}};
    }
};
static HiConfig g_hiCfg;
static HMODULE g_selfModule = nullptr;

static std::string hiTrim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) b--;
    return s.substr(a, b - a);
}
static std::string hiLower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}
static bool hiParseBool(const std::string& v) {
    std::string l = hiLower(hiTrim(v));
    return (l == "1" || l == "true" || l == "yes" || l == "on" || l == "si" || l == "sí");
}
static std::string hiExeDir() {
    static std::string cached;
    if (!cached.empty()) return cached;
    char p[MAX_PATH] = {0};
    GetModuleFileNameA(nullptr, p, MAX_PATH);
    std::string s(p);
    size_t sl = s.find_last_of("\\/");
    cached = (sl == std::string::npos) ? std::string(".") : s.substr(0, sl);
    return cached;
}
static int hiHexOrDec(const std::string& t, int defv) {
    std::string s = hiTrim(t);
    if (s.empty()) return defv;
    try {
        if (s.size() > 2 && (s[0] == '0') && (s[1] == 'x' || s[1] == 'X')) return (int)std::stoul(s.substr(2), nullptr, 16);
        if (s[0] == 'U' || s[0] == 'u') {
            if (s.size() > 2 && s[1] == '+') return (int)std::stoul(s.substr(2), nullptr, 16);
        }
        return (int)std::stol(s, nullptr, 10);
    } catch (...) { return defv; }
}

static void hiLoadConfig() {
    std::string dir = hiExeDir();
    std::string path = dir + "\\fsn_patch.ini";
    FILE* f = fopen(path.c_str(), "rb");
    if (f) {
        std::string section;
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            std::string l = hiTrim(line);
            if (l.empty() || l[0] == ';' || l[0] == '#') continue;
            if (l[0] == '[') {
                size_t e = l.find(']');
                if (e != std::string::npos) section = hiLower(hiTrim(l.substr(1, e - 1)));
                continue;
            }
            size_t eq = l.find('=');
            if (eq == std::string::npos) continue;
            std::string key = hiLower(hiTrim(l.substr(0, eq)));
            std::string val = hiTrim(l.substr(eq + 1));
            // strip inline comments (" ;" or " #")
            for (size_t i = 0; i < val.size(); i++) {
                if ((val[i] == ';' || val[i] == '#') && i > 0 && (val[i - 1] == ' ' || val[i - 1] == '\t')) { val = hiTrim(val.substr(0, i)); break; }
            }
            std::string full = section.empty() ? key : (section + "." + key);
            if (full == "text.enabled") g_hiCfg.enabled = hiParseBool(val);
            else if (full == "text.scale") {
                std::string lv = hiLower(val);
                if (lv == "auto" || lv.empty()) g_hiCfg.scaleAuto = true;
                else { try { g_hiCfg.scale = std::stod(lv); g_hiCfg.scaleAuto = false; } catch (...) {} }
            }
            else if (full == "text.font") g_hiCfg.fontPath = val;
            else if (full == "text.sizes") {
                std::vector<int> out;
                size_t pos = 0;
                while (pos < val.size()) {
                    size_t nx = val.find(',', pos);
                    std::string tok = hiTrim(val.substr(pos, nx == std::string::npos ? std::string::npos : nx - pos));
                    int sz = hiHexOrDec(tok, 0);
                    if (sz >= 6 && sz <= 160) out.push_back(sz);
                    if (nx == std::string::npos) break;
                    pos = nx + 1;
                }
                if (!out.empty()) g_hiCfg.sizes = out;
            }
            else if (full == "text.char_ranges") {
                std::vector<std::pair<unsigned, unsigned>> out;
                size_t pos = 0;
                while (pos < val.size()) {
                    size_t nx = val.find(',', pos);
                    std::string tok = hiTrim(val.substr(pos, nx == std::string::npos ? std::string::npos : nx - pos));
                    size_t dash = tok.find('-');
                    if (dash != std::string::npos) {
                        int a = hiHexOrDec(tok.substr(0, dash), -1);
                        int b = hiHexOrDec(tok.substr(dash + 1), -1);
                        if (a >= 0 && b >= a && b < 0x110000) out.push_back({(unsigned)a, (unsigned)b});
                    } else {
                        int a = hiHexOrDec(tok, -1);
                        if (a >= 0) out.push_back({(unsigned)a, (unsigned)a});
                    }
                    if (nx == std::string::npos) break;
                    pos = nx + 1;
                }
                if (!out.empty()) g_hiCfg.ranges = out;
            }
            else if (full == "present.lanczos") g_hiCfg.lanczos = hiParseBool(val);
            else if (full == "present.sharpness") { try { g_hiCfg.sharpness = (float)std::stod(val); } catch (...) {} if (g_hiCfg.sharpness < 0) g_hiCfg.sharpness = 0; if (g_hiCfg.sharpness > 2.5f) g_hiCfg.sharpness = 2.5f; }
            else if (full == "boot.skip_notice" || full == "boot.skip_warning") g_hiCfg.skipNotice = hiParseBool(val);
            else if (full == "display.keep_fullscreen") g_hiCfg.keepFullscreen = hiParseBool(val);
            else if (full == "debug.log") g_hiCfg.debugLog = hiParseBool(val);
        }
        fclose(f);
    }
    if (GetFileAttributesA((dir + "\\fsn_proxy_debug.on").c_str()) != INVALID_FILE_ATTRIBUTES)
        g_hiCfg.debugLog = true;
}

static std::string hiTempSubDir() {
    char temp[MAX_PATH] = {0};
    GetTempPathA(MAX_PATH, temp);
    std::string dir = std::string(temp) + "fsn_hd_text";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir;
}

// ---- minimal FreeType ABI (Windows x64) ----
struct FT_GenericMin { void* data; void* finalizer; };
struct FT_VectorMin { int32_t x, y; };
struct FT_BBoxMin { int32_t xMin, yMin, xMax, yMax; };
struct FT_BitmapMin {
    int32_t rows, width, pitch;
    unsigned char* buffer;
    uint16_t num_grays;
    uint8_t pixel_mode, palette_mode;
    void* palette;
};
struct FT_Glyph_MetricsMin {
    int32_t width, height, horiBearingX, horiBearingY, horiAdvance, vertBearingX, vertBearingY, vertAdvance;
};
struct FT_GlyphSlotRecMin {
    void* library;
    void* face;
    void* next;
    uint32_t glyph_index;
    FT_GenericMin generic;
    FT_Glyph_MetricsMin metrics;
    uint32_t linearHoriAdvance, linearVertAdvance;
    FT_VectorMin advance;
    uint32_t format;
    FT_BitmapMin bitmap;
    int32_t bitmap_left, bitmap_top;
};
struct FT_FaceRecMin {
    int32_t num_faces, face_index, face_flags, style_flags, num_glyphs;
    const char* family_name;
    const char* style_name;
    int32_t num_fixed_sizes;
    void* available_sizes;
    int32_t num_charmaps;
    void* charmaps;
    FT_GenericMin generic;
    FT_BBoxMin bbox;
    uint16_t units_per_EM, ascender, descender, height, max_advance_width, max_advance_height, underline_position, underline_thickness;
    FT_GlyphSlotRecMin* glyph;
};
static_assert(offsetof(FT_GlyphSlotRecMin, bitmap) == 104, "FT glyph slot ABI");
static_assert(offsetof(FT_GlyphSlotRecMin, bitmap_left) == 144, "FT glyph slot ABI 2");
static_assert(offsetof(FT_FaceRecMin, family_name) == 24, "FT face ABI");
static_assert(offsetof(FT_FaceRecMin, glyph) == 120, "FT face ABI 2");

#define FT_LOAD_DEFAULT_ 0
#define FT_LOAD_RENDER_ 4
#define FT_LOAD_FORCE_AUTOHINT_ 32
#define FT_PIXEL_MODE_GRAY_ 2
#define FSN_IDR_FREETYPE 101

struct FtApi {
    HMODULE dll = nullptr;
    void* lib = nullptr;
    int (WINAPI* Init_FreeType)(void** alib) = nullptr;
    int (WINAPI* Done_FreeType)(void* lib) = nullptr;
    int (WINAPI* New_Memory_Face)(void* lib, const unsigned char* base, int32_t fsize, int32_t index, void** aface) = nullptr;
    int (WINAPI* Done_Face)(void* face) = nullptr;
    int (WINAPI* Set_Pixel_Sizes)(void* face, unsigned pw, unsigned ph) = nullptr;
    int (WINAPI* Set_Char_Size)(void* face, int32_t cw, int32_t ch, unsigned hres, unsigned vres) = nullptr;
    int (WINAPI* Load_Char)(void* face, uint32_t code, int32_t flags) = nullptr;
    uint32_t (WINAPI* Get_First_Char)(void* face, unsigned* agindex) = nullptr;
    uint32_t (WINAPI* Get_Next_Char)(void* face, uint32_t code, unsigned* agindex) = nullptr;
    bool syms() const { return Init_FreeType && Done_FreeType && New_Memory_Face && Done_Face && Set_Pixel_Sizes && Set_Char_Size && Load_Char && Get_First_Char && Get_Next_Char; }
    bool ok() const { return lib && syms(); }
};
static FtApi g_ft;

static bool hiExtractEmbeddedDll(int resId, int resType, const char* fileName, HMODULE& outMod) {
    outMod = nullptr;
    if (!g_selfModule) return false;
    HRSRC hr = FindResourceA(g_selfModule, MAKEINTRESOURCEA(resId), MAKEINTRESOURCEA(resType));
    if (!hr) { logf("hi: embedded resource id=%d type=%d not found", resId, resType); return false; }
    DWORD sz = SizeofResource(g_selfModule, hr);
    HGLOBAL hg = LoadResource(g_selfModule, hr);
    const void* data = hg ? LockResource(hg) : nullptr;
    if (!data || sz == 0) return false;
    std::string dir = hiTempSubDir();
    std::string dst = dir + "\\" + fileName;
    bool needWrite = true;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExA(dst.c_str(), GetFileExInfoStandard, &fad)) {
        if (fad.nFileSizeLow == sz && fad.nFileSizeHigh == 0) needWrite = false;
    }
    if (needWrite) {
        HANDLE h = CreateFileA(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) { logf("hi: cannot write %s err=%u", dst.c_str(), (unsigned)GetLastError()); return false; }
        DWORD wr = 0;
        const unsigned char* p = (const unsigned char*)data;
        DWORD left = sz;
        while (left > 0) {
            DWORD chunk = left > (1u << 20) ? (1u << 20) : left;
            if (!WriteFile(h, p, chunk, &wr, nullptr) || wr != chunk) { CloseHandle(h); DeleteFileA(dst.c_str()); return false; }
            p += chunk; left -= chunk;
        }
        CloseHandle(h);
    }
    outMod = LoadLibraryA(dst.c_str());
    if (!outMod) { DeleteFileA(dst.c_str()); outMod = LoadLibraryA(dst.c_str()); }
    if (!outMod) logf("hi: LoadLibrary(%s) failed err=%u", dst.c_str(), (unsigned)GetLastError());
    return outMod != nullptr;
}

static bool hiLoadFreeType() {
    if (g_ft.ok()) return true;
    if (g_ft.dll) return false;
    HMODULE mod = nullptr;
    if (!hiExtractEmbeddedDll(FSN_IDR_FREETYPE, 10, "fsn_freetype_x64.dll", mod)) return false;
    g_ft.dll = mod;
    g_ft.Init_FreeType = (decltype(g_ft.Init_FreeType))GetProcAddress(mod, "FT_Init_FreeType");
    g_ft.Done_FreeType = (decltype(g_ft.Done_FreeType))GetProcAddress(mod, "FT_Done_FreeType");
    g_ft.New_Memory_Face = (decltype(g_ft.New_Memory_Face))GetProcAddress(mod, "FT_New_Memory_Face");
    g_ft.Done_Face = (decltype(g_ft.Done_Face))GetProcAddress(mod, "FT_Done_Face");
    g_ft.Set_Pixel_Sizes = (decltype(g_ft.Set_Pixel_Sizes))GetProcAddress(mod, "FT_Set_Pixel_Sizes");
    g_ft.Set_Char_Size = (decltype(g_ft.Set_Char_Size))GetProcAddress(mod, "FT_Set_Char_Size");
    g_ft.Load_Char = (decltype(g_ft.Load_Char))GetProcAddress(mod, "FT_Load_Char");
    g_ft.Get_First_Char = (decltype(g_ft.Get_First_Char))GetProcAddress(mod, "FT_Get_First_Char");
    g_ft.Get_Next_Char = (decltype(g_ft.Get_Next_Char))GetProcAddress(mod, "FT_Get_Next_Char");
    if (!g_ft.syms()) { logf("hi: FreeType symbols missing"); return false; }
    if (g_ft.Init_FreeType(&g_ft.lib) != 0) { logf("hi: FT_Init_FreeType failed"); g_ft.lib = nullptr; return false; }
    logf("hi: FreeType loaded (%s)", "fsn_freetype_x64.dll");
    return true;
}

// ---- atlas mirror (glyph cells uploaded by the engine) ----
struct AtlasMirror {
    int w = 0, h = 0;
    std::vector<unsigned char> rgba;
    unsigned int version = 0;
};
static std::unordered_map<unsigned int, AtlasMirror> g_atlasMirror;

static GLuint hiBoundTexOnActiveUnit() {
    typedef void (WINAPI* PFN_GI)(GLenum, GLint*);
    static PFN_GI pGI = nullptr;
    if (!pGI) pGI = (PFN_GI)realWglGP("glGetIntegerv");
    if (!pGI) return 0;
    GLint b = 0;
    pGI(0x8069, &b);
    return (GLuint)b;
}

// ---- font acquisition (explicit file -> fsn_fonts dir -> process memory scan) ----
static void* g_ftFace = nullptr;
static std::vector<unsigned char> g_fontBytes;
static std::string g_fontFamily;
static bool g_fontOk = false;
static bool g_fontTried = false;
static int g_fontScanTries = 0;
static ULONGLONG g_lastFontScanTick = 0;

static void hiNormName(const char* s, std::string& out) {
    out.clear();
    if (!s) return;
    for (const unsigned char* p = (const unsigned char*)s; *p; p++) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9')) out.push_back((char)*p);
        else if (*p >= 'A' && *p <= 'Z') out.push_back((char)(*p - 'A' + 'a'));
    }
}

static bool hiReadFileToBuf(const std::string& path, std::vector<unsigned char>& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 64 * 1024 * 1024) { fclose(f); return false; }
    out.resize((size_t)sz);
    size_t rd = fread(out.data(), 1, (size_t)sz, f);
    fclose(f);
    if (rd != (size_t)sz) { out.clear(); return false; }
    return true;
}

static bool hiFamilyMatches(const std::string& norm, bool& preferred) {
    preferred = (norm.find("helveticaneueworld") != std::string::npos);
    return preferred || norm.find("helvetica") != std::string::npos || norm.find("arial") != std::string::npos;
}

static bool hiOpenFontFromMemory(const unsigned char* data, size_t len, void** outFace, std::string* outFamily, std::string* outStyle) {
    if (!g_ft.ok() || !data || len < 64 || len > 0x7ffffff0u) return false;
    void* face = nullptr;
    if (g_ft.New_Memory_Face(g_ft.lib, data, (int32_t)len, 0, &face) != 0 || !face) return false;
    FT_FaceRecMin* fr = (FT_FaceRecMin*)face;
    std::string fam = fr->family_name ? fr->family_name : "";
    std::string sty = fr->style_name ? fr->style_name : "";
    if (outFamily) *outFamily = fam;
    if (outStyle) *outStyle = sty;
    *outFace = face;
    return true;
}

static bool hiAdoptFontFile(const std::string& path) {
    std::vector<unsigned char> buf;
    if (!hiReadFileToBuf(path, buf)) return false;
    void* face = nullptr; std::string fam, sty;
    if (!hiOpenFontFromMemory(buf.data(), buf.size(), &face, &fam, &sty)) return false;
    g_fontBytes.swap(buf);
    void* face2 = nullptr;
    if (!hiOpenFontFromMemory(g_fontBytes.data(), g_fontBytes.size(), &face2, &fam, &sty)) { if (g_ft.Done_Face) g_ft.Done_Face(face); return false; }
    if (g_ft.Done_Face) g_ft.Done_Face(face);
    g_ftFace = face2;
    g_fontFamily = fam + " / " + sty;
    logf("hi: font loaded from file: %s (%s, %zu bytes)", path.c_str(), g_fontFamily.c_str(), g_fontBytes.size());
    return true;
}

static size_t hiSfntSize(const unsigned char* p, size_t rem) {
    if (rem < 12) return 0;
    unsigned num = ((unsigned)p[4] << 8) | p[5];
    if (num == 0 || num > 256) return 0;
    size_t need = 12 + (size_t)num * 16;
    if (need > rem) return 0;
    for (unsigned i = 0; i < num; i++) {
        const unsigned char* t = p + 12 + (size_t)i * 16;
        unsigned long off = ((unsigned long)t[8] << 24) | ((unsigned long)t[9] << 16) | ((unsigned long)t[10] << 8) | t[11];
        unsigned long len = ((unsigned long)t[12] << 24) | ((unsigned long)t[13] << 16) | ((unsigned long)t[14] << 8) | t[15];
        if (off > rem || len > rem || off + len > rem) return 0;
        if ((size_t)(off + len) > need) need = off + len;
    }
    return need;
}

static bool hiScanMemoryForFont() {
    if (!g_ft.ok()) return false;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t addr = (uintptr_t)si.lpMinimumApplicationAddress;
    uintptr_t maxAddr = (uintptr_t)si.lpMaximumApplicationAddress;
    int loggedFaces = 0;
    while (addr < maxAddr) {
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((LPCVOID)addr, &mbi, sizeof(mbi)) == 0) break;
        uintptr_t base = (uintptr_t)mbi.BaseAddress;
        size_t size = (size_t)mbi.RegionSize;
        if (size == 0) break;
        bool readable = (mbi.State == MEM_COMMIT) && !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
            (mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
        if (readable && mbi.Type == MEM_PRIVATE && size >= 4096) {
            const unsigned char* p = (const unsigned char*)base;
            const unsigned char* end = p + size;
            const unsigned char* cur = p;
            while (cur + 4 <= end) {
                const unsigned char* hit = (const unsigned char*)memchr(cur, 'O', (size_t)(end - cur));
                if (!hit || hit + 4 > end) break;
                if (hit[1] == 'T' && hit[2] == 'T' && hit[3] == 'O') {
                    size_t rem = (size_t)(end - hit);
                    void* face = nullptr; std::string fam, sty;
                    if (rem >= 64 && hiOpenFontFromMemory(hit, rem, &face, &fam, &sty)) {
                        std::string norm; hiNormName(fam.c_str(), norm);
                        if (loggedFaces < 12) { loggedFaces++; logf("hi: OTTO face in mem fam='%s' style='%s'", fam.c_str(), sty.c_str()); }
                        size_t need = hiSfntSize(hit, rem);
                        bool pref = false;
                        if (need >= 64 && hiFamilyMatches(norm, pref) && pref) {
                            std::vector<unsigned char> buf(hit, hit + need + 4);
                            void* face2 = nullptr; std::string fam2, sty2;
                            if (hiOpenFontFromMemory(buf.data(), buf.size(), &face2, &fam2, &sty2)) {
                                if (g_ft.Done_Face) g_ft.Done_Face(face);
                                g_fontBytes.swap(buf);
                                g_ftFace = face2;
                                g_fontFamily = fam2 + " / " + sty2;
                                logf("hi: font found in memory: %s (%zu bytes)", g_fontFamily.c_str(), g_fontBytes.size());
                                return true;
                            }
                        }
                        if (g_ft.Done_Face) g_ft.Done_Face(face);
                    }
                }
                cur = hit + 1;
            }
        }
        uintptr_t next = base + size;
        if (next <= addr) break;
        addr = next;
    }
    return false;
}

static bool hiEnsureFont() {
    if (g_fontOk) return true;
    if (!hiLoadFreeType()) return false;
    if (g_fontScanTries >= 6) return false;
    ULONGLONG now = GetTickCount64();
    if (g_fontScanTries > 0 && now - g_lastFontScanTick < 2000) return false;
    g_fontTried = true;
    g_fontScanTries++;
    g_lastFontScanTick = now;
    std::string dir = hiExeDir();
    bool ok = false;
    if (!g_hiCfg.fontPath.empty()) {
        std::string fp = g_hiCfg.fontPath;
        ok = hiAdoptFontFile(fp);
        if (!ok && !(fp.size() > 1 && fp[1] == ':')) ok = hiAdoptFontFile(dir + "\\" + fp);
    }
    if (!ok) {
        std::string defFont = dir + "\\fsn_fonts\\HelveticaNeueWorld-55Roman.otf";
        if (GetFileAttributesA(defFont.c_str()) != INVALID_FILE_ATTRIBUTES) ok = hiAdoptFontFile(defFont);
    }
    if (!ok) {
        ULONGLONG t0 = GetTickCount64();
        ok = hiScanMemoryForFont();
        logf("hi: memory font scan try=%d found=%d took=%llums", g_fontScanTries, (int)ok, (unsigned long long)(GetTickCount64() - t0));
    }
    if (ok) g_fontOk = true;
    return ok;
}

// ---- reference glyph masks (low-res, engine-like autohint) ----
struct RefGlyph {
    uint32_t cp;
    uint16_t px;
    uint8_t w, h;
    std::vector<unsigned char> mask;
};
static std::vector<RefGlyph> g_refGlyphs;
static bool g_refBuilt = false;

static bool hiInRanges(unsigned cp) {
    for (const auto& r : g_hiCfg.ranges) if (cp >= r.first && cp <= r.second) return true;
    return false;
}

static bool hiGrabBitmap(const FT_BitmapMin& bm, std::vector<unsigned char>& out, int& ow, int& oh) {
    if (bm.rows <= 0 || bm.width <= 0 || bm.rows > 512 || bm.width > 512) return false;
    if (bm.pixel_mode != FT_PIXEL_MODE_GRAY_ || !bm.buffer) return false;
    int rows = bm.rows, w = bm.width, pitch = bm.pitch;
    int x0 = w, y0 = rows, x1 = -1, y1 = -1;
    for (int y = 0; y < rows; y++) {
        const unsigned char* row = bm.buffer + (pitch >= 0 ? (size_t)y * pitch : (size_t)(rows - 1 - y) * (-pitch));
        for (int x = 0; x < w; x++) {
            if (row[x] > 0) {
                if (x < x0) x0 = x;
                if (x > x1) x1 = x;
                if (y < y0) y0 = y;
                if (y > y1) y1 = y;
            }
        }
    }
    if (x1 < x0 || y1 < y0) return false;
    ow = x1 - x0 + 1; oh = y1 - y0 + 1;
    out.resize((size_t)ow * oh);
    for (int y = 0; y < oh; y++) {
        int sy = y0 + y;
        const unsigned char* row = bm.buffer + (pitch >= 0 ? (size_t)sy * pitch : (size_t)(rows - 1 - sy) * (-pitch));
        memcpy(&out[(size_t)y * ow], row + x0, (size_t)ow);
    }
    return true;
}

static void hiBuildRefGlyphs() {
    if (g_refBuilt) return;
    g_refBuilt = true;
    if (!g_fontOk || !g_ftFace) return;
    FT_FaceRecMin* face = (FT_FaceRecMin*)g_ftFace;
    int built = 0;
    for (int px : g_hiCfg.sizes) {
        if (px < 6 || px > 160) continue;
        if (g_ft.Set_Pixel_Sizes(g_ftFace, 0, (unsigned)px) != 0) continue;
        unsigned gi = 0;
        uint32_t cp = g_ft.Get_First_Char(g_ftFace, &gi);
        int guard = 0;
        while (gi != 0 && guard++ < 200000) {
            if (cp < 0x110000 && hiInRanges(cp)) {
                if (g_ft.Load_Char(g_ftFace, cp, FT_LOAD_DEFAULT_ | FT_LOAD_FORCE_AUTOHINT_ | FT_LOAD_RENDER_) == 0) {
                    FT_GlyphSlotRecMin* slot = face->glyph;
                    if (slot) {
                        std::vector<unsigned char> mask; int w = 0, h = 0;
                        if (hiGrabBitmap(slot->bitmap, mask, w, h) && w <= 255 && h <= 255) {
                            RefGlyph rg;
                            rg.cp = cp; rg.px = (uint16_t)px; rg.w = (uint8_t)w; rg.h = (uint8_t)h;
                            rg.mask.swap(mask);
                            g_refGlyphs.push_back(std::move(rg));
                            built++;
                        }
                    }
                }
            }
            cp = g_ft.Get_Next_Char(g_ftFace, cp, &gi);
        }
    }
    logf("hi: reference glyph masks built: %d (sizes=%zu)", built, g_hiCfg.sizes.size());
}

static float hiNCC(const unsigned char* a, int aw, int ah, const unsigned char* b, int bw, int bh) {
    int H = ah > bh ? ah : bh, W = aw > bw ? aw : bw;
    double num = 0, na = 0, nb = 0;
    for (int y = 0; y < H; y++) {
        const unsigned char* ra = (y < ah) ? a + (size_t)y * aw : nullptr;
        const unsigned char* rb = (y < bh) ? b + (size_t)y * bw : nullptr;
        for (int x = 0; x < W; x++) {
            double va = (ra && x < aw) ? (double)ra[x] : 0.0;
            double vb = (rb && x < bw) ? (double)rb[x] : 0.0;
            num += va * vb; na += va * va; nb += vb * vb;
        }
    }
    if (na <= 0 || nb <= 0) return 0.0f;
    return (float)(num / sqrt(na * nb));
}

static bool hiMatchRef(const unsigned char* ink, int iw, int ih, const RefGlyph*& outE, float& outScore) {
    outE = nullptr; outScore = 0.0f;
    for (int pass = 0; pass < 2; pass++) {
        float best = 0.0f;
        const RefGlyph* be = nullptr;
        for (const RefGlyph& e : g_refGlyphs) {
            int dw = (int)e.w - iw, dh = (int)e.h - ih;
            if (pass == 0) { if (dw != 0 || dh != 0) continue; }
            else { int adw = dw < 0 ? -dw : dw, adh = dh < 0 ? -dh : dh; if (adw > 1 || adh > 1 || (adw == 0 && adh == 0)) continue; }
            float s = hiNCC(ink, iw, ih, e.mask.data(), e.w, e.h);
            if (pass == 1) {
                int adw = dw < 0 ? -dw : dw, adh = dh < 0 ? -dh : dh;
                s -= 0.02f * (adw + adh);
            }
            if (s > best) { best = s; be = &e; }
        }
        if (be && best >= (pass == 0 ? 0.90f : 0.92f)) {
            outE = be; outScore = best;
            return true;
        }
    }
    return false;
}

static bool hiRasterizeHi(uint32_t cp, int basePx, double k, std::vector<unsigned char>& out, int& ow, int& oh) {
    if (!g_fontOk || !g_ftFace) return false;
    double px = (double)basePx * k;
    long ch = (long)floor(px * 64.0 + 0.5);
    if (ch < 64) ch = 64;
    if (g_ft.Set_Char_Size(g_ftFace, 0, (int32_t)ch, 72, 72) != 0) return false;
    if (g_ft.Load_Char(g_ftFace, cp, FT_LOAD_DEFAULT_ | FT_LOAD_FORCE_AUTOHINT_ | FT_LOAD_RENDER_) != 0) return false;
    FT_FaceRecMin* face = (FT_FaceRecMin*)g_ftFace;
    FT_GlyphSlotRecMin* slot = face->glyph;
    if (!slot) return false;
    return hiGrabBitmap(slot->bitmap, out, ow, oh);
}

// ---- GL state ----
static const int HI_TEX_W = 4096;
static const int HI_TEX_H = 4096;
static GLuint g_hiAtlasTex = 0;
static GLuint g_hiOverlayTex = 0;
static GLuint g_hiFbo = 0;
static int g_hiFbW = 0, g_hiFbH = 0;
static double g_kx = 0.0, g_ky = 0.0;
static std::vector<unsigned char> g_hiAtlas;
static int g_packX = 8, g_packY = 72, g_packRowH = 0;
static bool g_hiInit = false;
static bool g_hiEnabled = false;
static bool g_hiBound = false;
static GLuint g_curFbo = 0;
static GLuint g_engineTextFbo = 3;
static GLuint g_engineTextTex = 14;
static bool g_textFboInit = false;
static int g_winW = 0, g_winH = 0;
static int g_hiDrawCount = 0;
static int g_hiStatsMatched = 0, g_hiStatsFallback = 0, g_hiStatsSolid = 0, g_hiLogs = 0;
// ---- glyph cell identification + hi-res atlas ----
struct HiCell { unsigned short X = 0, Y = 0, W = 0, H = 0; };
struct CellIdent { uint8_t kind = 3; uint32_t cp = 0; uint16_t px = 0; }; // 0 empty, 1 solid, 2 glyph, 3 fallback
static std::unordered_map<unsigned long long, HiCell> g_hiCellCache;
static std::unordered_map<unsigned long long, CellIdent> g_hiIdentCache;

static void* hiReal(const char* n) { return (void*)realWglGP(n); }
static void hiResetAtlasCache();

static void hiOnTexImage(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height,
                         GLint border, GLenum format, GLenum type, const void* pixels) {
    (void)internalformat;
    if (!pixels || level != 0 || border != 0 || target != 0x0DE1) return;
    if (width != 1024 || height != 1024) return;
    if (format != 0x1908 || type != 0x1401) return;
    GLuint tex = hiBoundTexOnActiveUnit();
    if (!tex) return;
    bool existed = g_atlasMirror.count(tex) != 0;
    AtlasMirror& m = g_atlasMirror[tex];
    m.w = width; m.h = height;
    m.rgba.assign((const unsigned char*)pixels, (const unsigned char*)pixels + (size_t)width * height * 4);
    m.version++;
    if (existed) hiResetAtlasCache();
    logf("hi: atlas tex=%u uploaded %dx%d via TexImage2D (ver=%u)", tex, (int)width, (int)height, m.version);
}

static void hiOnTexSubImage(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h,
                            GLenum format, GLenum type, const void* pixels) {
    if (!pixels || level != 0 || target != 0x0DE1 || format != 0x1908 || type != 0x1401) return;
    GLuint tex = hiBoundTexOnActiveUnit();
    if (!tex) return;
    if (x == 0 && y == 0 && w == 1024 && h == 1024) {
        AtlasMirror& m = g_atlasMirror[tex];
        m.w = 1024; m.h = 1024;
        m.rgba.assign((const unsigned char*)pixels, (const unsigned char*)pixels + 1024ull * 1024 * 4);
        m.version++;
        logf("hi: atlas tex=%u uploaded 1024x1024 via TexSubImage2D (ver=%u)", tex, m.version);
        return;
    }
    auto it = g_atlasMirror.find(tex);
    if (it == g_atlasMirror.end()) return;
    AtlasMirror& m = it->second;
    if (x < 0 || y < 0 || x + w > m.w || y + h > m.h) return;
    for (int row = 0; row < h; row++)
        memcpy(&m.rgba[((size_t)(y + row) * m.w + x) * 4],
               (const unsigned char*)pixels + (size_t)row * w * 4, (size_t)w * 4);
    m.version++;
}

static bool hiEnsureGl(int ow, int oh, double kx, double ky) {
    typedef void (WINAPI* PFN_GI)(GLenum, GLint*);
    typedef void (WINAPI* PFN_AT)(GLenum);
    typedef void (WINAPI* PFN_BT)(GLenum, GLuint);
    typedef void (WINAPI* PFN_TI2)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void*);
    typedef void (WINAPI* PFN_GENT)(GLsizei, GLuint*);
    typedef void (WINAPI* PFN_DELT)(GLsizei, const GLuint*);
    typedef void (WINAPI* PFN_GENF)(GLsizei, GLuint*);
    typedef void (WINAPI* PFN_BINDF)(GLenum, GLuint);
    typedef void (WINAPI* PFN_FBT2)(GLenum, GLenum, GLenum, GLuint, GLint);
    typedef void (WINAPI* PFN_TPI)(GLenum, GLenum, GLint);
    typedef GLenum (WINAPI* PFN_GE)();
    typedef void (WINAPI* PFN_CFBS)(GLenum);
    static PFN_GI pGI = nullptr; if (!pGI) pGI = (PFN_GI)hiReal("glGetIntegerv");
    static PFN_AT pAT = nullptr; if (!pAT) pAT = (PFN_AT)hiReal("glActiveTexture");
    static PFN_BT pBT = nullptr; if (!pBT) pBT = (PFN_BT)hiReal("glBindTexture");
    static PFN_TI2 pTI2 = nullptr; if (!pTI2) pTI2 = (PFN_TI2)hiReal("glTexImage2D");
    static PFN_GENT pGenT = nullptr; if (!pGenT) pGenT = (PFN_GENT)hiReal("glGenTextures");
    static PFN_DELT pDelT = nullptr; if (!pDelT) pDelT = (PFN_DELT)hiReal("glDeleteTextures");
    static PFN_GENF pGenF = nullptr; if (!pGenF) pGenF = (PFN_GENF)hiReal("glGenFramebuffers");
    static PFN_BINDF pBindF = nullptr; if (!pBindF) pBindF = (PFN_BINDF)hiReal("glBindFramebuffer");
    static PFN_FBT2 pFBT2 = nullptr; if (!pFBT2) pFBT2 = (PFN_FBT2)hiReal("glFramebufferTexture2D");
    static PFN_TPI pTPI = nullptr; if (!pTPI) pTPI = (PFN_TPI)hiReal("glTexParameteri");
    static PFN_GE pGE = nullptr; if (!pGE) pGE = (PFN_GE)hiReal("glGetError");
    if (!pGI || !pAT || !pBT || !pTI2 || !pGenT || !pGenF || !pBindF || !pFBT2 || !pTPI) return false;
    if (pGE) while (pGE()) {}
    GLint oldUnit = 0, oldBind = 0, oldFbo = 0;
    pGI(0x84E0, &oldUnit);
    pGI(0x8069, &oldBind);
    pGI(0x8CA6, &oldFbo);

    bool needReset = (!g_hiInit || !g_hiAtlasTex || ow != g_hiFbW || oh != g_hiFbH || fabs(kx - g_kx) > 1e-9 || fabs(ky - g_ky) > 1e-9);
    if (!g_hiAtlasTex) {
        GLuint t = 0; pGenT(1, &t); g_hiAtlasTex = t;
        pAT(0x84C0); pBT(0x0DE1, t);
        pTPI(0x0DE1, 0x2801, 0x2601); pTPI(0x0DE1, 0x2800, 0x2601);
        pTPI(0x0DE1, 0x2802, 0x812F); pTPI(0x0DE1, 0x2803, 0x812F);
    }
    if (needReset) {
        g_hiAtlas.assign((size_t)HI_TEX_W * HI_TEX_H * 4, 0);
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++) {
                unsigned char* p = &g_hiAtlas[((size_t)y * HI_TEX_W + x) * 4];
                p[0] = p[1] = p[2] = p[3] = 255;
            }
        g_packX = 8; g_packY = 72; g_packRowH = 0;
        pAT(0x84C0); pBT(0x0DE1, g_hiAtlasTex);
        pTI2(0x0DE1, 0, 0x8058, HI_TEX_W, HI_TEX_H, 0, 0x1908, 0x1401, g_hiAtlas.data());
        g_kx = kx; g_ky = ky;
    }
    if (!g_hiOverlayTex || g_hiFbW != ow || g_hiFbH != oh) {
        GLuint t = 0; pGenT(1, &t);
        pAT(0x84C0); pBT(0x0DE1, t);
        pTPI(0x0DE1, 0x2801, 0x2601); pTPI(0x0DE1, 0x2800, 0x2601);
        pTPI(0x0DE1, 0x2802, 0x812F); pTPI(0x0DE1, 0x2803, 0x812F);
        pTI2(0x0DE1, 0, 0x8058, ow, oh, 0, 0x1908, 0x1401, nullptr);
        if (g_hiOverlayTex) { pBT(0x0DE1, 0); if (pDelT) pDelT(1, &g_hiOverlayTex); }
        g_hiOverlayTex = t;
        if (!g_hiFbo) pGenF(1, &g_hiFbo);
        pBindF(0x8D40, g_hiFbo);
        pFBT2(0x8D40, 0x8CE0, 0x0DE1, g_hiOverlayTex, 0);
        logf("hi: overlay target %ux%d tex=%u fbo=%u", ow, oh, g_hiOverlayTex, g_hiFbo);
    }
    if (needReset) {
        g_hiFbW = ow; g_hiFbH = oh;
        g_hiIdentCache.clear();
        g_hiCellCache.clear();
        g_hiStatsMatched = g_hiStatsFallback = g_hiStatsSolid = 0;
        g_hiInit = true;
        logf("hi: hi atlas ready %dx%d k=(%.4f,%.4f)", HI_TEX_W, HI_TEX_H, kx, ky);
    }
    pBindF(0x8D40, (GLuint)oldFbo);
    pAT((GLenum)oldUnit);
    pBT(0x0DE1, (GLuint)oldBind);
    return true;
}

static bool hiComputeTarget(int& ow, int& oh, double& kx, double& ky) {
    if (!g_hiCfg.enabled) return false;
    if (g_winW < 64 || g_winH < 64) return false;
    if (g_hiCfg.scaleAuto) {
        kx = (double)g_winW / 1920.0;
        ky = (double)g_winH / 1080.0;
        ow = g_winW; oh = g_winH;
    } else {
        kx = ky = g_hiCfg.scale;
        ow = (int)floor(1920.0 * kx + 0.5);
        oh = (int)floor(1080.0 * ky + 0.5);
    }
    if (kx <= 1.02) return false;
    if (ow < 64 || oh < 64 || ow > 8192 || oh > 8192) return false;
    if (kx > 6.0 || ky > 6.0) return false;
    return true;
}

static GLuint hiMapBindFbo(GLenum target, GLuint fbo) {
    if (target != 0x8D40 && target != 0x8D42) return fbo;
    g_curFbo = fbo;
    bool wantHi = false;
    if (fbo == g_engineTextFbo && g_textFboInit && g_hiCfg.enabled) {
        int ow = 0, oh = 0; double kx = 0, ky = 0;
        if (hiComputeTarget(ow, oh, kx, ky)) {
            if (hiEnsureGl(ow, oh, kx, ky)) {
                if (!g_hiEnabled) logf("hi: native text layer ENABLED (win=%dx%d target=%dx%d k=%.4f)", g_winW, g_winH, ow, oh, kx);
                g_hiEnabled = true;
                wantHi = true;
            }
        } else if (g_hiEnabled) {
            g_hiEnabled = false;
            logf("hi: native text layer disabled (win=%dx%d)", g_winW, g_winH);
        }
    }
    g_hiBound = wantHi;
    return wantHi ? g_hiFbo : fbo;
}

static void hiOnViewport(GLint& x, GLint& y, GLsizei& w, GLsizei& h) {
    if (!g_hiBound && g_curFbo == 0) {
        if (x == 0 && y == 0 && w >= 640 && h >= 360 && (w != g_winW || h != g_winH)) {
            if (g_winW && g_winH) logf("hi: window viewport %ux%u -> %ux%u", (unsigned)g_winW, (unsigned)g_winH, (unsigned)w, (unsigned)h);
            g_winW = w; g_winH = h;
        }
        return;
    }
    if (g_hiEnabled && g_hiBound && g_hiFbW > 0 && g_hiFbH > 0) {
        double kx = (double)g_hiFbW / 1920.0, ky = (double)g_hiFbH / 1080.0;
        x = (GLint)floor(x * kx + 0.5);
        y = (GLint)floor(y * ky + 0.5);
        w = (GLsizei)floor(w * kx + 0.5);
        h = (GLsizei)floor(h * ky + 0.5);
    }
}

static void hiOnScissor(GLint& x, GLint& y, GLsizei& w, GLsizei& h) {
    if (g_hiEnabled && g_hiBound && g_hiFbW > 0 && g_hiFbH > 0) {
        double kx = (double)g_hiFbW / 1920.0, ky = (double)g_hiFbH / 1080.0;
        x = (GLint)floor(x * kx + 0.5); y = (GLint)floor(y * ky + 0.5);
        w = (GLsizei)floor(w * kx + 0.5); h = (GLsizei)floor(h * ky + 0.5);
    }
}

static void hiResetAtlasCache() {
    g_hiCellCache.clear();
    g_hiIdentCache.clear();
    g_hiStatsMatched = g_hiStatsFallback = g_hiStatsSolid = 0;
    g_hiAtlas.assign((size_t)HI_TEX_W * HI_TEX_H * 4, 0);
    for (int y = 0; y < 64; y++)
        for (int x = 0; x < 64; x++) {
            unsigned char* p = &g_hiAtlas[((size_t)y * HI_TEX_W + x) * 4];
            p[0] = p[1] = p[2] = p[3] = 255;
        }
    g_packX = 8; g_packY = 72; g_packRowH = 0;
}
static void hiOnDeleteTexture(GLuint tex) {
    if (!tex) return;
    auto it = g_atlasMirror.find(tex);
    if (it != g_atlasMirror.end()) {
        g_atlasMirror.erase(it);
        hiResetAtlasCache();
    }
    if (tex == g_engineTextTex) g_engineTextTex = 0;
}

static void hiOnAttachTex(GLenum attachment, GLuint tex) {
    if (attachment == 0x8CE0 && tex != 0 && g_curFbo == g_engineTextFbo) {
        if (!g_textFboInit) {
            g_textFboInit = true;
            g_engineTextTex = tex;
            logf("hi: engine text layer ready fbo=%u tex=%u", g_curFbo, tex);
        } else if (g_engineTextTex != tex) {
            g_engineTextTex = tex;
            logf("hi: engine text layer texture updated -> %u", tex);
        }
    }
}


static unsigned long long hiCellKey(GLuint tex, int x0, int y0, int w, int h) {
    return ((unsigned long long)(tex & 0xFFFF) << 40) |
           ((unsigned long long)(x0 & 0x3FF) << 30) |
           ((unsigned long long)(y0 & 0x3FF) << 20) |
           ((unsigned long long)(w & 0x3FF) << 10) |
           (unsigned long long)(h & 0x3FF);
}

static bool hiPackCell(int w, int h, int& X, int& Y) {
    if (w + 16 > HI_TEX_W || h + 16 > HI_TEX_H) return false;
    if (g_packX + w + 2 > HI_TEX_W) { g_packX = 8; g_packY += g_packRowH + 4; g_packRowH = 0; }
    if (g_packY + h + 8 > HI_TEX_H) return false;
    X = g_packX; Y = g_packY;
    g_packX += w + 2;
    if (h > g_packRowH) g_packRowH = h;
    return true;
}

static void hiUploadAtlasRect(int X, int Y, int w, int h) {
    typedef void (WINAPI* PFN_TSI)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*);
    static PFN_TSI pTSI = nullptr;
    if (!pTSI) pTSI = (PFN_TSI)hiReal("glTexSubImage2D");
    if (!pTSI) return;
    pTSI(0x0DE1, 0, X, Y, w, h, 0x1908, 0x1401, &g_hiAtlas[((size_t)Y * HI_TEX_W + X) * 4]);
}

static bool hiGetCell(GLuint texId, const AtlasMirror& mir, int x0, int y0, int x1, int y1, HiCell& out) {
    int cw = x1 - x0, ch = y1 - y0;
    unsigned long long key = hiCellKey(texId, x0, y0, cw, ch);
    auto ci = g_hiCellCache.find(key);
    if (ci != g_hiCellCache.end()) { out = ci->second; return true; }
    if (x0 < 0 || y0 < 0 || x1 > mir.w || y1 > mir.h) return false;
    int total = cw * ch;
    if (total <= 0) return false;

    CellIdent id;
    auto ii = g_hiIdentCache.find(key);
    if (ii != g_hiIdentCache.end()) {
        id = ii->second;
    } else {
        int solidCount = 0;
        int ix0 = cw, iy0 = ch, ix1 = -1, iy1 = -1;
        for (int y = 0; y < ch; y++) {
            const unsigned char* row = &mir.rgba[((size_t)(y0 + y) * mir.w + x0) * 4];
            for (int x = 0; x < cw; x++) {
                unsigned char a = row[x * 4 + 3];
                if (a >= 250) solidCount++;
                if (a > 0) {
                    if (x < ix0) ix0 = x;
                    if (x > ix1) ix1 = x;
                    if (y < iy0) iy0 = y;
                    if (y > iy1) iy1 = y;
                }
            }
        }
        if (ix1 < ix0 || iy1 < iy0) {
            id.kind = 0;
            g_hiIdentCache[key] = id;
        } else if (solidCount >= (int)(total * 0.9)) {
            id.kind = 1;
            g_hiIdentCache[key] = id;
        } else {
            int iw = ix1 - ix0 + 1, ih = iy1 - iy0 + 1;
            std::vector<unsigned char> ink((size_t)iw * ih);
            for (int y = 0; y < ih; y++) {
                const unsigned char* row = &mir.rgba[((size_t)(y0 + iy0 + y) * mir.w + (x0 + ix0)) * 4];
                for (int x = 0; x < iw; x++) ink[(size_t)y * iw + x] = row[x * 4 + 3];
            }
            if (hiEnsureFont()) {
                if (!g_refBuilt) hiBuildRefGlyphs();
                const RefGlyph* rg = nullptr; float sc = 0.0f;
                if (hiMatchRef(ink.data(), iw, ih, rg, sc)) {
                    id.kind = 2; id.cp = rg->cp; id.px = rg->px;
                    g_hiIdentCache[key] = id;
                    if (g_hiLogs < 120) {
                        g_hiLogs++;
                        logf("hi: glyph U+%04X px=%u cell=(%d,%d)-(%d,%d) ink=%dx%d ncc=%.3f",
                             id.cp, (unsigned)id.px, x0, y0, x1, y1, iw, ih, sc);
                    }
                } else {
                    id.kind = 3;
                    g_hiIdentCache[key] = id;
                    if (g_hiLogs < 120) {
                        g_hiLogs++;
                        logf("hi: FALLBACK (no match) tex=%u cell=(%d,%d)-(%d,%d) ink=%dx%d best_ncc=%.3f",
                             texId, x0, y0, x1, y1, iw, ih, sc);
                    }
                }
            } else {
                id.kind = 3; // font not ready yet; do not cache so we can retry
                if (g_hiLogs < 40) { g_hiLogs++; logf("hi: no font yet -> upscaled fallback cell=(%d,%d)-(%d,%d)", x0, y0, x1, y1); }
            }
        }
    }

    if (id.kind == 0) {
        HiCell hc; hc.X = 72; hc.Y = 8; hc.W = 4; hc.H = 4;
        g_hiCellCache[key] = hc; out = hc;
        return true;
    }
    if (id.kind == 1) {
        HiCell hc; hc.X = 0; hc.Y = 0; hc.W = 64; hc.H = 64;
        g_hiCellCache[key] = hc; out = hc; g_hiStatsSolid++;
        return true;
    }

    int nw = (int)ceil(cw * g_kx - 1e-6), nh = (int)ceil(ch * g_ky - 1e-6);
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;
    int X = 0, Y = 0;
    if (!hiPackCell(nw, nh, X, Y)) {
        logf("hi: atlas FULL needed=%dx%d", nw, nh);
        return false;
    }
    for (int y = 0; y < nh; y++) memset(&g_hiAtlas[((size_t)(Y + y) * HI_TEX_W + X) * 4], 0, (size_t)nw * 4);

    bool placedHi = false;
    if (id.kind == 2) {
        std::vector<unsigned char> hiMask; int hw = 0, hh = 0;
        if (hiRasterizeHi(id.cp, id.px, g_kx, hiMask, hw, hh) && hw <= nw && hh <= nh) {
            for (int y = 0; y < hh; y++) {
                unsigned char* dst = &g_hiAtlas[((size_t)(Y + y) * HI_TEX_W + X) * 4];
                const unsigned char* src = &hiMask[(size_t)y * hw];
                for (int x = 0; x < hw; x++) {
                    unsigned char a = src[x];
                    dst[x * 4] = a; dst[x * 4 + 1] = a; dst[x * 4 + 2] = a; dst[x * 4 + 3] = a;
                }
            }
            g_hiStatsMatched++;
            placedHi = true;
        }
    }
    if (!placedHi) {
        // fallback: bilinear upscale of the engine cell
        for (int y = 0; y < nh; y++) {
            double sy = ((double)y + 0.5) * ch / nh - 0.5;
            int y0f = (int)floor(sy); double fy = sy - y0f;
            int ya = y0f < 0 ? 0 : (y0f >= ch ? ch - 1 : y0f);
            int yb = y0f + 1 < 0 ? 0 : (y0f + 1 >= ch ? ch - 1 : y0f + 1);
            if (ya == yb) fy = 0.0;
            unsigned char* drow = &g_hiAtlas[((size_t)(Y + y) * HI_TEX_W + X) * 4];
            for (int x = 0; x < nw; x++) {
                double sx = ((double)x + 0.5) * cw / nw - 0.5;
                int x0f = (int)floor(sx); double fx = sx - x0f;
                int xa = x0f < 0 ? 0 : (x0f >= cw ? cw - 1 : x0f);
                int xb = x0f + 1 < 0 ? 0 : (x0f + 1 >= cw ? cw - 1 : x0f + 1);
                if (xa == xb) fx = 0.0;
                double v00 = mir.rgba[((size_t)(y0 + ya) * mir.w + (x0 + xa)) * 4 + 3];
                double v10 = mir.rgba[((size_t)(y0 + ya) * mir.w + (x0 + xb)) * 4 + 3];
                double v01 = mir.rgba[((size_t)(y0 + yb) * mir.w + (x0 + xa)) * 4 + 3];
                double v11 = mir.rgba[((size_t)(y0 + yb) * mir.w + (x0 + xb)) * 4 + 3];
                double v = (v00 * (1 - fx) + v10 * fx) * (1 - fy) + (v01 * (1 - fx) + v11 * fx) * fy;
                unsigned char a = (unsigned char)(v < 0 ? 0 : (v > 255 ? 255 : v + 0.5));
                drow[x * 4] = a; drow[x * 4 + 1] = a; drow[x * 4 + 2] = a; drow[x * 4 + 3] = a;
            }
        }
        g_hiStatsFallback++;
    }
    hiUploadAtlasRect(X, Y, nw, nh);
    HiCell hc; hc.X = (unsigned short)X; hc.Y = (unsigned short)Y; hc.W = (unsigned short)nw; hc.H = (unsigned short)nh;
    g_hiCellCache[key] = hc; out = hc;
    return true;
}

static bool hiTryTextDraw(GLenum mode, GLint first, GLsizei count) {
    if (!g_hiEnabled || !g_hiBound) return false;
    if (mode != 0x0004 || count <= 0 || (count % 6) != 0 || first < 0) return false;
    VAPInfo& vp = g_vap[1];
    if (!vp.enabled || !vp.ptr || vp.size != 2 || vp.type != 0x1406 || vp.stride < 8) return false;
    typedef void (WINAPI* PFN_GI)(GLenum, GLint*);
    typedef void (WINAPI* PFN_AT)(GLenum);
    typedef void (WINAPI* PFN_BT)(GLenum, GLuint);
    typedef void (WINAPI* PFN_VAP)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
    typedef void (WINAPI* PFN_PS)(GLenum, GLint);
    typedef void (WINAPI* PFN_DA)(GLenum, GLint, GLsizei);
    static PFN_GI pGI = nullptr; if (!pGI) pGI = (PFN_GI)hiReal("glGetIntegerv");
    static PFN_AT pAT = nullptr; if (!pAT) pAT = (PFN_AT)hiReal("glActiveTexture");
    static PFN_BT pBT = nullptr; if (!pBT) pBT = (PFN_BT)hiReal("glBindTexture");
    static PFN_VAP pVAP = nullptr; if (!pVAP) pVAP = (PFN_VAP)hiReal("glVertexAttribPointer");
    static PFN_PS pPS = nullptr; if (!pPS) pPS = (PFN_PS)hiReal("glPixelStorei");
    static PFN_DA pDA = nullptr; if (!pDA) pDA = (PFN_DA)hiReal("glDrawArrays");
    if (!pGI || !pAT || !pBT || !pVAP || !pPS || !pDA) return false;

    GLint oldUnit = 0, prevBind0 = 0, oldArrBuf = 0;
    pGI(0x84E0, &oldUnit);
    pAT(0x84C0);
    pGI(0x8069, &prevBind0);
    auto mit = g_atlasMirror.find((GLuint)prevBind0);
    if (mit == g_atlasMirror.end()) { pAT((GLenum)oldUnit); return false; }
    AtlasMirror& mir = mit->second;
    if (mir.w <= 0 || mir.h <= 0) { pAT((GLenum)oldUnit); return false; }
    pGI(0x8894, &oldArrBuf);
    if (oldArrBuf != 0) { pAT((GLenum)oldUnit); return false; }

    const unsigned char* uvbase = (const unsigned char*)vp.ptr + (size_t)first * vp.stride;
    int W = mir.w, H = mir.h;
    static std::vector<float> uvNew;
    static std::vector<float> uvOld;
    size_t voff = (size_t)first;
    uvNew.resize((voff + (size_t)count) * 2);
    uvOld.resize((size_t)count * 2);
    for (GLsizei i = 0; i < count; i++) {
        const float* f = (const float*)(uvbase + (size_t)i * vp.stride);
        uvOld[(size_t)i * 2] = f[0];
        uvOld[(size_t)i * 2 + 1] = f[1];
    }

    pBT(0x0DE1, g_hiAtlasTex);
    GLint oldRowLen = 0, oldAlign = 4, oldSkipRows = 0, oldSkipPix = 0;
    pGI(0x0CF2, &oldRowLen); pGI(0x0CF5, &oldAlign); pGI(0x0CF3, &oldSkipRows); pGI(0x0CF4, &oldSkipPix);
    pPS(0x0CF2, HI_TEX_W); pPS(0x0CF5, 4); pPS(0x0CF3, 0); pPS(0x0CF4, 0);

    bool okAll = true;
    for (GLsizei q = 0; q < count && okAll; q += 6) {
        float u0 = 1e9f, u1 = -1e9f, v0 = 1e9f, v1 = -1e9f;
        for (int k = 0; k < 6; k++) {
            float u = uvOld[(size_t)(q + k) * 2], v = uvOld[(size_t)(q + k) * 2 + 1];
            if (u < u0) u0 = u;
            if (u > u1) u1 = u;
            if (v < v0) v0 = v;
            if (v > v1) v1 = v;
        }
        int x0 = (int)floor(u0 * W + 0.5f), x1 = (int)floor(u1 * W + 0.5f);
        int y0 = (int)floor(v0 * H + 0.5f), y1 = (int)floor(v1 * H + 0.5f);
        if (x1 <= x0 || y1 <= y0) {
            for (int k = 0; k < 6; k++) {
                uvNew[(voff + (size_t)(q + k)) * 2] = 72.0f / HI_TEX_W;
                uvNew[(voff + (size_t)(q + k)) * 2 + 1] = 8.0f / HI_TEX_H;
            }
            continue;
        }
        HiCell hc;
        if (!hiGetCell((GLuint)prevBind0, mir, x0, y0, x1, y1, hc)) { okAll = false; break; }
        for (int k = 0; k < 6; k++) {
            float u = uvOld[(size_t)(q + k) * 2], v = uvOld[(size_t)(q + k) * 2 + 1];
            float tu = (u * W - x0) / (float)(x1 - x0);
            float tv = (v * H - y0) / (float)(y1 - y0);
            if (tu < 0) tu = 0; if (tu > 1) tu = 1;
            if (tv < 0) tv = 0; if (tv > 1) tv = 1;
            uvNew[(voff + (size_t)(q + k)) * 2] = (hc.X + tu * hc.W) / (float)HI_TEX_W;
            uvNew[(voff + (size_t)(q + k)) * 2 + 1] = (hc.Y + tv * hc.H) / (float)HI_TEX_H;
        }
    }
    pPS(0x0CF2, oldRowLen); pPS(0x0CF5, oldAlign); pPS(0x0CF3, oldSkipRows); pPS(0x0CF4, oldSkipPix);
    if (!okAll) {
        pBT(0x0DE1, (GLuint)prevBind0);
        pAT((GLenum)oldUnit);
        return false;
    }
    pVAP(1, 2, 0x1406, 0, 8, uvNew.data());
    pDA(mode, first, count);
    pVAP(1, (GLint)vp.size, vp.type, vp.norm ? 1 : 0, vp.stride, vp.ptr);
    pBT(0x0DE1, (GLuint)prevBind0);
    pAT((GLenum)oldUnit);
    g_hiDrawCount++;
    if (g_hiDrawCount <= 3 || (g_hiDrawCount % 1000) == 0) {
        logf("hi: draw#%d count=%d matched=%d fallback=%d solid=%d", g_hiDrawCount, (int)count,
             g_hiStatsMatched, g_hiStatsFallback, g_hiStatsSolid);
    }
    return true;
}
// ================= end native hi-res text layer =================
