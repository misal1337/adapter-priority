// Each adapter's internet provider, its public addresses and the provider's logo. The provider is asked
// through that adapter (Windows' own curl.exe, bound to the adapter's address), so an adapter that a
// router policy sends out another line shows that line. Logos are the provider's own website icon (loadLogo).
// It all runs on background threads; the window draws whatever is known so far.

#define MAX_LOOK  16
#define LOOK_RETRY_MS (2 * 60 * 1000)

typedef struct {
    wchar_t  key[200];          // adapter alias | local IPv4 | local IPv6: a new address is a new lookup
    int      state;             // 0 new, 1 busy, 2 done, 3 failed (retry after next)
    ULONGLONG next;
    wchar_t  isp[96];
    int      asn;
    wchar_t  pub4[48], pub6[64];
    BOOL     noLogo;            // the provider is known and has no logo to be had
    BYTE*    logo;              // premultiplied BGRA, logoW x logoH, the transparent border trimmed
    int      logoW, logoH;
    BYTE*    scaled;            // logo at scaledSz x scaledSz, for drawing
    int      scaledSz;
    BOOL     lumDone;           // lum measured for this logo
    float    lum;               // how bright the logo's visible pixels are on average, 0 black .. 1 white
} Look;

static Look g_look[MAX_LOOK];
static int g_nlook;
static CRITICAL_SECTION g_lookLock;
static HWND g_notify;            // told (WM_APP_LOOK) when something new is known
#define WM_APP_LOOK (WM_APP + 2)

// ---------- curl ----------
// Runs curl.exe hidden and returns what it printed (malloc'd, NUL-terminated), or NULL.
static char* runCurl(const wchar_t* args, DWORD* exitCode) {
    wchar_t exe[MAX_PATH], cmd[1200];
    GetSystemDirectoryW(exe, MAX_PATH);
    wcscat(exe, L"\\curl.exe");
    // a connection that can't be made fails in 4 s instead of waiting out the whole 10
    swprintf(cmd, 1200, L"\"%s\" -s -A \"Adapter Priority\" --connect-timeout 4 --max-time 10 %s", exe, args);
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return NULL;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = { sizeof si };
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi;
    BOOL ok = CreateProcessW(exe, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return NULL; }
    CloseHandle(pi.hThread);
    size_t cap = 4096, len = 0;
    char* out = (char*)malloc(cap);
    DWORD got;
    while (out && ReadFile(rd, out + len, (DWORD)(cap - len - 1), &got, NULL) && got) {
        len += got;
        if (len + 1 >= cap) { char* n = (char*)realloc(out, cap *= 2); if (!n) { free(out); out = NULL; } else out = n; }
        if (len > (1 << 20)) break;
    }
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, 20000);
    if (exitCode) GetExitCodeProcess(pi.hProcess, exitCode);
    CloseHandle(pi.hProcess);
    if (out) out[len] = 0;
    return out;
}

// The value after "name": in a small JSON object: a string (into s) or a number (returned).
static long jsonField(const char* js, const char* name, wchar_t* s, int cch) {
    if (s && cch) s[0] = 0;
    char pat[64];
    snprintf(pat, sizeof pat, "\"%s\"", name);
    const char* p = js ? strstr(js, pat) : NULL;
    if (!p) return 0;
    p = strchr(p + strlen(pat), ':');
    if (!p) return 0;
    while (*++p == ' ');
    if (*p == '"') {
        char buf[256]; int n = 0;
        for (p++; *p && *p != '"' && n < 255; p++) {
            if (*p == '\\' && p[1]) p++;
            buf[n++] = *p;
        }
        buf[n] = 0;
        if (s) MultiByteToWideChar(CP_UTF8, 0, buf, -1, s, cch);
        return 0;
    }
    return strtol(p, NULL, 10);
}

// A registered name, shortened to what people call it: the part before a comma, without "Ltd.",
// "Pvt" and the like at the end (as net-merge's tray does).
static void tidyIsp(wchar_t* name) {
    wchar_t* c = wcschr(name, L',');
    if (c && c > name) *c = 0;
    static const wchar_t* legal[] = { L"limited", L"ltd", L"pvt", L"private", L"llc", L"inc", L"co", L"corp", L"corporation",
        L"company", L"gmbh", L"plc", L"pte", L"sa", L"s.a", L"ag", L"bv", L"b.v", L"srl", L"oy", L"ab" };
    for (;;) {
        size_t n = wcslen(name);
        while (n && name[n - 1] == L' ') name[--n] = 0;
        wchar_t* sp = wcsrchr(name, L' ');
        if (!sp) return;
        wchar_t w[32];
        lstrcpynW(w, sp + 1, 32);
        size_t wl = wcslen(w);
        while (wl && w[wl - 1] == L'.') w[--wl] = 0;
        BOOL found = FALSE;
        for (size_t i = 0; i < sizeof legal / sizeof legal[0]; i++) if (!_wcsicmp(w, legal[i])) found = TRUE;
        if (!found) return;
        *sp = 0;
    }
}

// ---------- logos ----------
static void cacheDir(wchar_t* out, const wchar_t* app) {
    wchar_t base[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    swprintf(out, MAX_PATH, L"%s\\%s\\asn", base, app);
}

// Decodes a PNG into premultiplied BGRA and trims the logo's transparent margin, so the drawing fills its
// box like an icon.
static BOOL decodeLogo(const wchar_t* path, BYTE** pix, int* w, int* h) {
    IWICImagingFactory* f = NULL;
    IWICBitmapDecoder* d = NULL;
    IWICBitmapFrameDecode* fr = NULL;
    IWICFormatConverter* cv = NULL;
    BOOL ok = FALSE;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void**)&f))) return FALSE;
    if (SUCCEEDED(f->lpVtbl->CreateDecoderFromFilename(f, path, NULL, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &d)) &&
        SUCCEEDED(d->lpVtbl->GetFrame(d, 0, &fr)) &&
        SUCCEEDED(f->lpVtbl->CreateFormatConverter(f, &cv)) &&
        SUCCEEDED(cv->lpVtbl->Initialize(cv, (IWICBitmapSource*)fr, &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))) {
        UINT W = 0, H = 0;
        cv->lpVtbl->GetSize(cv, &W, &H);
        BYTE* all = W && H && W <= 1024 && H <= 1024 ? (BYTE*)malloc((size_t)W * H * 4) : NULL;
        if (all && SUCCEEDED(cv->lpVtbl->CopyPixels(cv, NULL, W * 4, W * H * 4, all))) {
            int l = W, t = H, r = -1, b = -1;
            for (UINT y = 0; y < H; y++)
                for (UINT x = 0; x < W; x++)
                    if (all[(y * W + x) * 4 + 3] > 8) { l = min(l, (int)x); r = max(r, (int)x); t = min(t, (int)y); b = max(b, (int)y); }
            if (r >= l && b >= t) {
                int side = max(r - l + 1, b - t + 1);             // square, centred on what is drawn
                int cx = (l + r + 1) / 2, cy = (t + b + 1) / 2;
                int x0 = cx - side / 2, y0 = cy - side / 2;
                BYTE* sq = (BYTE*)calloc((size_t)side * side, 4);
                if (sq) {
                    for (int y = 0; y < side; y++)
                        for (int x = 0; x < side; x++) {
                            int sx = x0 + x, sy = y0 + y;
                            if (sx >= 0 && sy >= 0 && sx < (int)W && sy < (int)H) memcpy(sq + ((size_t)y * side + x) * 4, all + ((size_t)sy * W + sx) * 4, 4);
                        }
                    *pix = sq; *w = side; *h = side; ok = TRUE;
                }
            }
        }
        free(all);
    }
    if (cv) cv->lpVtbl->Release(cv);
    if (fr) fr->lpVtbl->Release(fr);
    if (d) d->lpVtbl->Release(d);
    f->lpVtbl->Release(f);
    return ok;
}

// Scales a logo to sz x sz with WIC's high-quality filter, for the current DPI.
static BYTE* scaleLogo(const BYTE* pix, int w, int h, int sz) {
    IWICImagingFactory* f = NULL;
    IWICBitmap* bm = NULL;
    IWICBitmapScaler* sc = NULL;
    BYTE* out = NULL;
    if (FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void**)&f))) return NULL;
    if (SUCCEEDED(f->lpVtbl->CreateBitmapFromMemory(f, w, h, &GUID_WICPixelFormat32bppPBGRA, w * 4, w * h * 4, (BYTE*)pix, &bm)) &&
        SUCCEEDED(f->lpVtbl->CreateBitmapScaler(f, &sc)) &&
        SUCCEEDED(sc->lpVtbl->Initialize(sc, (IWICBitmapSource*)bm, sz, sz, (WICBitmapInterpolationMode)4)   /* HighQualityCubic: missing from MinGW headers */)) {
        out = (BYTE*)malloc((size_t)sz * sz * 4);
        if (out && FAILED(sc->lpVtbl->CopyPixels(sc, NULL, sz * 4, sz * sz * 4, out))) { free(out); out = NULL; }
    }
    if (sc) sc->lpVtbl->Release(sc);
    if (bm) bm->lpVtbl->Release(bm);
    f->lpVtbl->Release(f);
    return out;
}

// The provider's domain from the internet registries' public records (RDAP, through rdap.org): the domain most
// of its contact emails use, leaving out the registries' own and webmail. "" if none.
static void rdapDomain(int asn, wchar_t* out, int cch) {
    out[0] = 0;
    wchar_t args[120];
    swprintf(args, 120, L"-L \"https://rdap.org/autnum/%d\"", asn);
    char* js = runCurl(args, NULL);
    if (!js) return;
    static const char* skip[] = { "apnic.net", "ripe.net", "arin.net", "lacnic.net", "afrinic.net", "irinn.in", "nic.ad.jp", "krnic.or.kr",
        "twnic.tw", "cnnic.cn", "idnic.net", "vnnic.vn", "gmail.com", "yahoo.com", "hotmail.com", "outlook.com", "rediffmail.com", "yahoo.co.in" };
    char dom[16][96]; int cnt[16] = { 0 }, nd = 0;
    for (char* at = strchr(js, '@'); at; at = strchr(at + 1, '@')) {
        char d[96]; int n = 0;
        for (const char* q = at + 1; n < 95 && ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '.' || *q == '-'); q++)
            d[n++] = (char)tolower(*q);
        while (n && d[n - 1] == '.') n--;
        d[n] = 0;
        if (n < 4 || !strchr(d, '.')) continue;
        BOOL bad = FALSE;
        for (int i = 0; i < (int)(sizeof skip / sizeof skip[0]); i++) {
            size_t sl = strlen(skip[i]);
            if ((size_t)n >= sl && !strcmp(d + n - sl, skip[i]) && ((size_t)n == sl || d[n - sl - 1] == '.')) bad = TRUE;
        }
        if (bad) continue;
        int k = 0;
        while (k < nd && strcmp(dom[k], d)) k++;
        if (k == nd) { if (nd == 16) continue; strcpy(dom[nd++], d); }
        cnt[k]++;
    }
    free(js);
    int best = -1;
    for (int k = 0; k < nd; k++) if (best < 0 || cnt[k] > cnt[best]) best = k;
    if (best >= 0) MultiByteToWideChar(CP_UTF8, 0, dom[best], -1, out, cch);
}

// The logo for asn, from public sources: PeeringDB (the open registry of networks) gives the provider's website
// for its ASN (or, for networks not in it, the registries' RDAP records give its email domain), and Google's
// site-icon service gives that site's icon. Cached in %LOCALAPPDATA%\Adapter Priority\asn-public. *none is set
// when the provider has no website or the site no icon.
static BOOL loadLogoPublic(int asn, BYTE** pix, int* w, int* h, BOOL* none) {
    wchar_t dir[MAX_PATH], path[MAX_PATH], args[MAX_PATH + 300], part[MAX_PATH + 8];
    *none = FALSE;
    cacheDir(dir, L"Adapter Priority");
    wcscat(dir, L"-public");
    swprintf(path, MAX_PATH, L"%s\\%d.png", dir, asn);
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && decodeLogo(path, pix, w, h)) return TRUE;
    SHCreateDirectoryExW(NULL, dir, NULL);
    // 1. the network's website, from PeeringDB
    swprintf(args, MAX_PATH + 300, L"\"https://www.peeringdb.com/api/net?asn=%d\"", asn);
    char* js = runCurl(args, NULL);
    wchar_t site[200] = L"", host[160] = L"";
    BOOL answered = js && strstr(js, "\"data\"") != NULL;      // a real answer (PeeringDB throttles anonymous use)
    if (answered) jsonField(js, "website", site, 200);
    free(js);
    // not in PeeringDB, no website there, or PeeringDB throttled us: the email domain from the RDAP records
    if (!site[0]) rdapDomain(asn, site, 200);
    if (!site[0] && !answered) return FALSE;                   // neither answered: try again later
    const wchar_t* h0 = wcsstr(site, L"://");
    h0 = h0 ? h0 + 3 : site;
    int n = 0;
    while (h0[n] && h0[n] != L'/' && h0[n] != L':' && h0[n] != L'?' && n < 159) { host[n] = h0[n]; n++; }
    host[n] = 0;
    if (!_wcsnicmp(host, L"www.", 4)) wmemmove(host, host + 4, wcslen(host + 4) + 1);
    for (wchar_t* c = host; *c; c++) if (!(iswalnum(*c) || *c == L'.' || *c == L'-')) { host[0] = 0; break; }
    if (!host[0]) { *none = TRUE; return FALSE; }              // not in PeeringDB, or no website given
    // 2. the site's icon, as large as Google has it
    swprintf(part, MAX_PATH + 8, L"%s.part", path);
    swprintf(args, MAX_PATH + 300, L"-L -o \"%s\" -w \"%%{http_code}\" \"https://www.google.com/s2/favicons?domain=%s&sz=128\"", part, host);
    DWORD code = 1;
    char* out = runCurl(args, &code);
    int http = out ? atoi(out) : 0;
    free(out);
    if (http == 404) { DeleteFileW(part); *none = TRUE; return FALSE; }   // Google has no icon for it
    if (code || http != 200 || !MoveFileExW(part, path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(part); return FALSE; }
    return decodeLogo(path, pix, w, h);
}

// The logo for asn: the per-ASN logo set first (from this app's cache, net-merge's cache or the logo server); the
// public sources above only when the set has no logo for the ASN.
#define LOGO_URL  L"https://static.ui.com/asn/%d_101x101.png"
static BOOL loadLogo(int asn, BYTE** pix, int* w, int* h, BOOL* none) {
    wchar_t dir[MAX_PATH], path[MAX_PATH], other[MAX_PATH];
    *none = FALSE;
    cacheDir(other, L"net-merge");
    swprintf(path, MAX_PATH, L"%s\\%d.png", other, asn);
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && decodeLogo(path, pix, w, h)) return TRUE;
    cacheDir(dir, L"Adapter Priority");
    swprintf(path, MAX_PATH, L"%s\\%d.png", dir, asn);
    if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES && decodeLogo(path, pix, w, h)) return TRUE;
    SHCreateDirectoryExW(NULL, dir, NULL);
    wchar_t args[MAX_PATH + 200], url[128];
    swprintf(url, 128, LOGO_URL, asn);
    swprintf(args, MAX_PATH + 200, L"-o \"%s.part\" -w \"%%{http_code}\" \"%s\"", path, url);
    DWORD code = 1;
    char* out = runCurl(args, &code);
    int http = out ? atoi(out) : 0;
    free(out);
    wchar_t part[MAX_PATH + 8];
    swprintf(part, MAX_PATH + 8, L"%s.part", path);
    if (http == 403 || http == 404) { DeleteFileW(part); return loadLogoPublic(asn, pix, w, h, none); }   // not in the set
    if (code || http != 200 || !MoveFileExW(part, path, MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(part); return FALSE; }
    return decodeLogo(path, pix, w, h);
}

// How bright a logo looks: the average relative luminance (linear light, as contrast ratios use it) of its
// visible pixels (premultiplied BGRA, alpha > 50%). Pure red is 0.21, black 0, white 1.
static double linearCh(double c) { return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4); }
static float logoLum(const BYTE* pix, int w, int h) {
    double s = 0; long n = 0;
    for (long i = 0; i < (long)w * h; i++) {
        const BYTE* p = pix + i * 4;
        if (p[3] <= 128) continue;
        double a = p[3] / 255.0;
        s += 0.0722 * linearCh(p[0] / 255.0 / a) + 0.7152 * linearCh(p[1] / 255.0 / a) + 0.2126 * linearCh(p[2] / 255.0 / a);
        n++;
    }
    return n ? (float)(s / n) : 0.5f;
}

// ---------- lookups ----------
typedef struct { int slot; wchar_t ip4[48], ip6[64]; BOOL got6; } LookJob;

// A plain-text "your address is" reply (ipify): keeps it only if it looks like an address.
static void echoedAddr(const char* s, wchar_t* out, int cch) {
    int n = 0;
    while (*s == ' ' || *s == '\r' || *s == '\n' || *s == '\t') s++;
    for (; s[n] && n < cch - 1; n++) {
        char c = s[n];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == '.' || c == ':')) break;
        out[n] = (wchar_t)c;
    }
    out[n] = 0;
    if (n < 3 || (!wcschr(out, L'.') && !wcschr(out, L':'))) out[0] = 0;
}

// What one protocol's lookup found, onto the screen at once (the window redraws). The IPv4 lookup names the
// provider (primary); the IPv6 one only when nothing has yet.
static void lookPublish(int slot, int asn, const wchar_t* isp, const wchar_t* org, const wchar_t* pub4, const wchar_t* pub6, BOOL primary) {
    wchar_t name[96];
    lstrcpynW(name, isp && isp[0] ? isp : (org ? org : L""), 96);
    tidyIsp(name);
    EnterCriticalSection(&g_lookLock);
    Look* L = &g_look[slot];
    if (asn && (primary || !L->asn)) {
        if (L->asn != asn) { free(L->logo); free(L->scaled); L->logo = L->scaled = NULL; L->scaledSz = 0; L->noLogo = FALSE; L->lumDone = FALSE; }
        L->asn = asn;
        lstrcpynW(L->isp, name, 96);
    }
    if (pub4 && pub4[0]) lstrcpynW(L->pub4, pub4, 48);
    if (pub6 && pub6[0]) lstrcpynW(L->pub6, pub6, 64);
    LeaveCriticalSection(&g_lookLock);
    if (g_notify) PostMessageW(g_notify, WM_APP_LOOK, 0, 0);
}

// ipinfo.io, when ip.sb is down or limits us: "org" is "AS9498 Bharti Airtel Ltd."
static int ipinfoLookup(const wchar_t* fam, const wchar_t* ip, wchar_t* isp, wchar_t* pub, int cchPub) {
    wchar_t args[200];
    swprintf(args, 200, L"%s --interface %s https://ipinfo.io/json", fam, ip);
    char* js = runCurl(args, NULL);
    if (!js) return 0;
    int asn = 0;
    wchar_t o[160];
    jsonField(js, "org", o, 160);
    if (!wcsncmp(o, L"AS", 2)) {
        asn = _wtoi(o + 2);
        wchar_t* sp = wcschr(o, L' ');
        if (sp) lstrcpynW(isp, sp + 1, 96);
    }
    if (pub && !pub[0]) jsonField(js, "ip", pub, cchPub);
    free(js);
    return asn;
}

// IPv6, alongside the IPv4 lookup so a slow or dead IPv6 path doesn't hold the provider's name back.
static DWORD WINAPI lookup6Thread(LPVOID p) {
    LookJob* j = (LookJob*)p;
    wchar_t isp[96] = L"", org[96] = L"", pub6[64] = L"", args[200];
    int asn = 0;
    char* js;
    swprintf(args, 200, L"-6 --interface %s https://api.ip.sb/geoip", j->ip6);
    if ((js = runCurl(args, NULL))) {
        jsonField(js, "ip", pub6, 64);
        asn = (int)jsonField(js, "asn", NULL, 0);
        jsonField(js, "isp", isp, 96);
        jsonField(js, "organization", org, 96);
        free(js);
    }
    if (!asn && !j->ip4[0]) asn = ipinfoLookup(L"-6", j->ip6, isp, pub6, 64);   // IPv6 only: it names the provider
    if (!pub6[0]) {                                    // ipify only echoes the address back
        swprintf(args, 200, L"-6 --interface %s https://api6.ipify.org", j->ip6);
        if ((js = runCurl(args, NULL))) { echoedAddr(js, pub6, 64); free(js); }
    }
    j->got6 = pub6[0] != 0;
    if (asn || pub6[0]) lookPublish(j->slot, asn, isp, org, NULL, pub6, FALSE);
    return 0;
}

// Loads the logo for the provider now on the slot, unless it has one or there is none to be had.
static void lookLogo(int slot) {
    EnterCriticalSection(&g_lookLock);
    int asn = g_look[slot].asn;
    BOOL need = asn && !g_look[slot].logo && !g_look[slot].noLogo;
    LeaveCriticalSection(&g_lookLock);
    if (!need) return;
    BYTE* pix = NULL; int w = 0, h = 0; BOOL none = FALSE;
    loadLogo(asn, &pix, &w, &h, &none);
    EnterCriticalSection(&g_lookLock);
    Look* L = &g_look[slot];
    if (L->asn == asn && !L->logo) {
        L->logo = pix; L->logoW = w; L->logoH = h; L->scaled = NULL; L->scaledSz = 0; L->noLogo = none; L->lumDone = FALSE;
        pix = NULL;
    }
    LeaveCriticalSection(&g_lookLock);
    free(pix);
    if (g_notify) PostMessageW(g_notify, WM_APP_LOOK, 0, 0);
}

static DWORD WINAPI lookupThread(LPVOID p) {
    LookJob* j = (LookJob*)p;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    HANDLE t6 = j->ip6[0] ? CreateThread(NULL, 0, lookup6Thread, j, 0, NULL) : NULL;
    wchar_t isp[96] = L"", org[96] = L"", pub4[48] = L"", args[200];
    int asn = 0;
    char* js;
    if (j->ip4[0]) {                                   // IPv4 names the provider: the line people think of
        swprintf(args, 200, L"-4 --interface %s https://api.ip.sb/geoip", j->ip4);
        if ((js = runCurl(args, NULL))) {
            asn = (int)jsonField(js, "asn", NULL, 0);
            jsonField(js, "isp", isp, 96);
            jsonField(js, "organization", org, 96);
            jsonField(js, "ip", pub4, 48);
            free(js);
        }
        if (!asn) asn = ipinfoLookup(L"-4", j->ip4, isp, pub4, 48);
        if (!pub4[0]) {
            swprintf(args, 200, L"-4 --interface %s https://api.ipify.org", j->ip4);
            if ((js = runCurl(args, NULL))) { echoedAddr(js, pub4, 48); free(js); }
        }
        lookPublish(j->slot, asn, isp, org, pub4, NULL, TRUE);
        lookLogo(j->slot);                             // the name and logo show without waiting for IPv6
    }
    if (t6) { WaitForSingleObject(t6, INFINITE); CloseHandle(t6); }
    else if (j->ip6[0]) lookup6Thread(j);              // no thread to be had: do it here
    lookLogo(j->slot);                                 // an IPv6-only adapter's provider came from the IPv6 lookup

    // done, or (something the adapter has but couldn't be looked up, or the logo download failed) try again
    // later, keeping what was found on screen
    EnterCriticalSection(&g_lookLock);
    Look* L = &g_look[j->slot];
    BOOL partial = (j->ip4[0] && !L->pub4[0]) || (j->ip6[0] && !j->got6);
    L->state = (L->asn && (L->logo || L->noLogo) && !partial) ? 2 : 3;
    if (L->state == 3) L->next = GetTickCount64() + LOOK_RETRY_MS;
    LeaveCriticalSection(&g_lookLock);
    CoUninitialize();
    free(j);
    if (g_notify) PostMessageW(g_notify, WM_APP_LOOK, 0, 0);
    return 0;
}

// The lookup slot for an adapter, started or restarted when due. Returns -1 if there is no room.
static int lookFor(const wchar_t* alias, const wchar_t* ip4, const wchar_t* ip6) {
    wchar_t key[200];
    swprintf(key, 200, L"%s|%s|%s", alias, ip4, ip6);
    EnterCriticalSection(&g_lookLock);
    int slot = -1;
    for (int i = 0; i < g_nlook; i++) if (!wcscmp(g_look[i].key, key)) slot = i;
    if (slot < 0 && g_nlook < MAX_LOOK) {
        slot = g_nlook++;
        memset(&g_look[slot], 0, sizeof g_look[slot]);
        lstrcpynW(g_look[slot].key, key, 200);
    }
    BOOL start = FALSE;
    if (slot >= 0 && (ip4[0] || ip6[0])) {
        Look* L = &g_look[slot];
        if (L->state == 0 || (L->state == 3 && GetTickCount64() >= L->next)) { L->state = 1; start = TRUE; }
    }
    LeaveCriticalSection(&g_lookLock);
    if (start) {
        LookJob* j = (LookJob*)calloc(1, sizeof *j);
        if (j) {
            j->slot = slot;
            lstrcpynW(j->ip4, ip4, 48);
            lstrcpynW(j->ip6, ip6, 64);
            HANDLE t = CreateThread(NULL, 0, lookupThread, j, 0, NULL);
            if (t) CloseHandle(t); else { free(j); g_look[slot].state = 3; g_look[slot].next = GetTickCount64() + LOOK_RETRY_MS; }
        }
    }
    return slot;
}
