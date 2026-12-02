// Windows 11 drawing: everything is painted into a premultiplied 32-bit surface. Text goes through
// DirectWrite + Direct2D when they're there (Windows 10/11) and through GDI when they aren't (some PEs).
// Over Mica (Windows 11) the background is left clear for DWM; elsewhere it's painted opaque.

static BOOL g_dark = TRUE;
static BOOL g_mica;                     // Windows 11 with DWM: Mica window, acrylic drop-down lists
static BOOL g_dwmOn;                    // DWM composition: system title bar (dark), else we draw our own
static BOOL g_gdiText;                  // no DirectWrite/Direct2D (or --pe-look): GDI text
static COLORREF g_accentDark = RGB(76, 194, 255), g_accentLight = RGB(0, 95, 184);

// ---------- surfaces ----------
typedef struct { HDC dc; HBITMAP bmp; void* bits; HDC sdc; HBITMAP sbmp; void* sbits; int w, h; } Surface;
static Surface g_main, g_pop;
static Surface* g_sf = &g_main;

static void surfaceSize(Surface* s, int w, int h) {
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (s->dc && s->w == w && s->h == h) return;
    if (s->dc) { DeleteObject(s->bmp); DeleteDC(s->dc); DeleteObject(s->sbmp); DeleteDC(s->sdc); }
    s->w = w; s->h = h;
    BITMAPINFO bi = { 0 };
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(NULL);
    s->dc = CreateCompatibleDC(screen);
    s->bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &s->bits, NULL, 0);
    SelectObject(s->dc, s->bmp);
    s->sdc = CreateCompatibleDC(screen);
    s->sbmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &s->sbits, NULL, 0);
    SelectObject(s->sdc, s->sbmp);
    ReleaseDC(NULL, screen);
}

// ---------- colours (WinUI 3 theme resources) ----------
typedef struct { int r, g, b; double a; } Col;
static Col mkc(int r, int g, int b, double a) { Col c = { r, g, b, a }; return c; }
static Col lerpCol(Col x, Col y, double t) {
    return mkc((int)(x.r + (y.r - x.r) * t), (int)(x.g + (y.g - x.g) * t), (int)(x.b + (y.b - x.b) * t), x.a + (y.a - x.a) * t);
}
static COLORREF accentRGB(void) { return g_dark ? g_accentDark : g_accentLight; }
static COLORREF baseRGB(void) { return g_dark ? RGB(32, 32, 32) : RGB(243, 243, 243); }
static COLORREF textRGB(void) { return g_dark ? RGB(255, 255, 255) : RGB(26, 26, 26); }
static COLORREF mutedRGB(void) { return g_dark ? RGB(207, 207, 207) : RGB(96, 96, 96); }
static COLORREF disabledRGB(void) { return g_dark ? RGB(120, 120, 120) : RGB(160, 160, 160); }
static COLORREF onAccentRGB(void) { return g_dark ? RGB(0, 0, 0) : RGB(255, 255, 255); }
static Col ctlFill(void) { return g_dark ? mkc(255, 255, 255, 0.0605) : mkc(255, 255, 255, 0.70); }
static Col ctlHover(void) { return g_dark ? mkc(255, 255, 255, 0.0837) : mkc(249, 249, 249, 0.50); }
static Col ctlPressed(void) { return g_dark ? mkc(255, 255, 255, 0.0326) : mkc(249, 249, 249, 0.30); }
static Col ctlDisabled(void) { return g_dark ? mkc(255, 255, 255, 0.0419) : mkc(249, 249, 249, 0.30); }
static Col ctlStroke(void) { return g_dark ? mkc(255, 255, 255, 0.0698) : mkc(0, 0, 0, 0.0578); }
static Col ctlStrokeBottom(void) { return g_dark ? mkc(255, 255, 255, 0.0930) : mkc(0, 0, 0, 0.1622); }
static Col cardFill(void) { return g_dark ? mkc(255, 255, 255, 0.0512) : mkc(255, 255, 255, 0.70); }
static Col cardStroke(void) { return g_dark ? mkc(0, 0, 0, 0.10) : mkc(0, 0, 0, 0.0578); }
static Col subtleHover(void) { return g_dark ? mkc(255, 255, 255, 0.0605) : mkc(0, 0, 0, 0.0373); }
static Col subtlePressed(void) { return g_dark ? mkc(255, 255, 255, 0.0419) : mkc(0, 0, 0, 0.0241); }
static COLORREF flyoutRGB(void) { return g_dark ? RGB(44, 44, 44) : RGB(249, 249, 249); }
static Col flyoutStroke(void) { return g_dark ? mkc(255, 255, 255, 0.10) : mkc(0, 0, 0, 0.10); }

static BOOL readDarkTheme(void) {
    DWORD v = 0, cb = sizeof v;
    // Windows PE has no theme setting: dark there
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &cb) != ERROR_SUCCESS) return TRUE;
    return v == 0;
}

// Windows' own accent shades, as WinUI picks them: Light 2 on dark, Dark 1 on light.
static void readAccent(void) {
    BYTE pal[32];
    DWORD cb = sizeof pal;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                     L"AccentPalette", RRF_RT_REG_BINARY, NULL, pal, &cb) == ERROR_SUCCESS && cb >= 32) {
        g_accentDark = RGB(pal[4], pal[5], pal[6]);
        g_accentLight = RGB(pal[16], pal[17], pal[18]);
    }
}

// ---------- premultiplied blending ----------
static inline void blendPx(int x, int y, int r, int g, int b, double a) {
    if (a <= 0 || x < 0 || y < 0 || x >= g_sf->w || y >= g_sf->h) return;
    if (a > 1) a = 1;
    BYTE* p = (BYTE*)g_sf->bits + ((size_t)y * g_sf->w + x) * 4;
    double ia = 1.0 - a;
    p[0] = (BYTE)(b * a + p[0] * ia);
    p[1] = (BYTE)(g * a + p[1] * ia);
    p[2] = (BYTE)(r * a + p[2] * ia);
    p[3] = (BYTE)(255 * a + p[3] * ia);
}
static void clearSurface(COLORREF c, BOOL opaque) {
    DWORD v = opaque ? (0xFF000000u | ((DWORD)GetRValue(c) << 16) | ((DWORD)GetGValue(c) << 8) | GetBValue(c)) : 0;
    DWORD* p = (DWORD*)g_sf->bits;
    for (int i = 0; i < g_sf->w * g_sf->h; i++) p[i] = v;
}
static void fillRect(int l, int t, int rr, int bb, Col c) {
    for (int y = max(t, 0); y < min(bb, g_sf->h); y++)
        for (int x = max(l, 0); x < min(rr, g_sf->w); x++) blendPx(x, y, c.r, c.g, c.b, c.a);
}
static void fillRoundRect(int l, int t, int rr, int bb, double radius, Col c) {
    double cx = (l + rr) / 2.0, cy = (t + bb) / 2.0;
    double inx = (rr - l) / 2.0 - radius, iny = (bb - t) / 2.0 - radius;
    if (inx < 0) inx = 0;
    if (iny < 0) iny = 0;
    for (int y = max(t, 0); y < min(bb, g_sf->h); y++) {
        for (int x = max(l, 0); x < min(rr, g_sf->w); x++) {
            double dx = fabs(x + 0.5 - cx) - inx; if (dx < 0) dx = 0;
            double dy = fabs(y + 0.5 - cy) - iny; if (dy < 0) dy = 0;
            double cov = 0.5 - (hypot(dx, dy) - radius);
            if (cov > 1) cov = 1;
            if (cov > 0) blendPx(x, y, c.r, c.g, c.b, c.a * cov);
        }
    }
}
static void strokeRoundRect(int l, int t, int rr, int bb, double radius, double thick, Col c) {
    double cx = (l + rr) / 2.0, cy = (t + bb) / 2.0;
    double inx = (rr - l) / 2.0 - radius, iny = (bb - t) / 2.0 - radius;
    if (inx < 0) inx = 0;
    if (iny < 0) iny = 0;
    for (int y = max(t, 0); y < min(bb, g_sf->h); y++) {
        for (int x = max(l, 0); x < min(rr, g_sf->w); x++) {
            double dx = fabs(x + 0.5 - cx) - inx; if (dx < 0) dx = 0;
            double dy = fabs(y + 0.5 - cy) - iny; if (dy < 0) dy = 0;
            double d = hypot(dx, dy) - radius;
            double outer = 0.5 - d, inner = 0.5 - (d + thick);
            if (outer > 1) outer = 1;
            if (outer < 0) outer = 0;
            if (inner > 1) inner = 1;
            if (inner < 0) inner = 0;
            if (outer > inner) blendPx(x, y, c.r, c.g, c.b, c.a * (outer - inner));
        }
    }
}
// WinUI's control "elevation" border: one stroke that follows the rounded shape all the way round, in
// the top colour, turning into the bottom colour over the last ~3 px (ControlElevationBorderBrush).
static void strokeRoundRectElev(int l, int t, int rr, int bb, double radius, double thick, Col top, Col bottom) {
    double band = 3.0 * g_dpi / 96.0;
    double cx = (l + rr) / 2.0, cy = (t + bb) / 2.0;
    double inx = (rr - l) / 2.0 - radius, iny = (bb - t) / 2.0 - radius;
    if (inx < 0) inx = 0;
    if (iny < 0) iny = 0;
    for (int y = max(t, 0); y < min(bb, g_sf->h); y++) {
        double k = (y + 0.5 - (bb - band)) / band;             // 0 above the band, 1 at the very bottom
        if (k < 0) k = 0;
        if (k > 1) k = 1;
        Col c = lerpCol(top, bottom, k);
        for (int x = max(l, 0); x < min(rr, g_sf->w); x++) {
            double dx = fabs(x + 0.5 - cx) - inx; if (dx < 0) dx = 0;
            double dy = fabs(y + 0.5 - cy) - iny; if (dy < 0) dy = 0;
            double d = hypot(dx, dy) - radius;
            double outer = 0.5 - d, inner = 0.5 - (d + thick);
            if (outer > 1) outer = 1;
            if (outer < 0) outer = 0;
            if (inner > 1) inner = 1;
            if (inner < 0) inner = 0;
            if (outer > inner) blendPx(x, y, c.r, c.g, c.b, c.a * (outer - inner));
        }
    }
}

// An anti-aliased line with round ends (glyphs: chevrons, caption buttons).
static void drawLine(double x0, double y0, double x1, double y1, double w, Col c) {
    int l = (int)floor(min(x0, x1) - w), r = (int)ceil(max(x0, x1) + w);
    int t = (int)floor(min(y0, y1) - w), b = (int)ceil(max(y0, y1) + w);
    double vx = x1 - x0, vy = y1 - y0, len2 = vx * vx + vy * vy;
    for (int y = t; y <= b; y++) {
        for (int x = l; x <= r; x++) {
            double px = x + 0.5 - x0, py = y + 0.5 - y0;
            double u = len2 > 0 ? (px * vx + py * vy) / len2 : 0;
            if (u < 0) u = 0;
            if (u > 1) u = 1;
            double dx = px - u * vx, dy = py - u * vy;
            double cov = w / 2 + 0.5 - sqrt(dx * dx + dy * dy);
            if (cov > 1) cov = 1;
            if (cov > 0) blendPx(x, y, c.r, c.g, c.b, c.a * cov);
        }
    }
}
static Col colOf(COLORREF c, double a) { return mkc(GetRValue(c), GetGValue(c), GetBValue(c), a); }

// ---------- text ----------
typedef struct { IDWriteTextFormat* dw; HFONT gdi; } Font;
static Font g_fBody, g_fStrong, g_fCaption, g_fSmall;

static IDWriteFactory* g_dw;
static ID2D1Factory* g_d2d;
static ID2D1DCRenderTarget* g_rt;
static ID2D1SolidColorBrush* g_textBrush;
static IDWriteRenderingParams* g_textParams;

static void comRelease(void* p) { ((IUnknown*)p)->lpVtbl->Release((IUnknown*)p); }

static void* sysProc(const wchar_t* dll, const char* name) {
    HMODULE m = LoadLibraryExW(dll, NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return m ? (void*)GetProcAddress(m, name) : NULL;
}

typedef HRESULT (WINAPI *PFN_D2D1CreateFactory)(D2D1_FACTORY_TYPE, REFIID, const D2D1_FACTORY_OPTIONS*, void**);
typedef HRESULT (WINAPI *PFN_DWriteCreateFactory)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);

// FALSE when Direct2D or DirectWrite isn't there: text is then drawn with GDI.
static BOOL textInit(void) {
    static const GUID IID_D2DFactory = { 0x06152247, 0x6f50, 0x465a, { 0x92, 0x45, 0x11, 0x8b, 0xfd, 0x3b, 0x60, 0x07 } };
    static const GUID IID_DWFactory  = { 0xb859ee5a, 0xd838, 0x4b5b, { 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48 } };
    if (g_dw) return TRUE;
    PFN_D2D1CreateFactory d2 = (PFN_D2D1CreateFactory)sysProc(L"d2d1.dll", "D2D1CreateFactory");
    PFN_DWriteCreateFactory dw = (PFN_DWriteCreateFactory)sysProc(L"dwrite.dll", "DWriteCreateFactory");
    if (!d2 || !dw) return FALSE;
    if (FAILED(dw(DWRITE_FACTORY_TYPE_SHARED, &IID_DWFactory, (IUnknown**)&g_dw))) { g_dw = NULL; return FALSE; }
    if (FAILED(d2(D2D1_FACTORY_TYPE_SINGLE_THREADED, &IID_D2DFactory, NULL, (void**)&g_d2d))) {
        comRelease(g_dw); g_dw = NULL; g_d2d = NULL; return FALSE;
    }
    IDWriteRenderingParams* def = NULL;
    if (SUCCEEDED(g_dw->lpVtbl->CreateRenderingParams(g_dw, &def))) {
        g_dw->lpVtbl->CreateCustomRenderingParams(g_dw, def->lpVtbl->GetGamma(def), def->lpVtbl->GetEnhancedContrast(def),
            0.0f, DWRITE_PIXEL_GEOMETRY_FLAT, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC, &g_textParams);
        comRelease(def);
    }
    return TRUE;
}

static BOOL textTarget(void) {
    if (g_rt) return TRUE;
    if (!g_d2d) return FALSE;
    D2D1_RENDER_TARGET_PROPERTIES p;
    memset(&p, 0, sizeof p);
    p.type = D2D1_RENDER_TARGET_TYPE_SOFTWARE;
    p.pixelFormat.format = DXGI_FORMAT_B8G8R8A8_UNORM;
    p.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    p.dpiX = 96.0f; p.dpiY = 96.0f;                 // coordinates and font sizes are device pixels
    if (FAILED(g_d2d->lpVtbl->CreateDCRenderTarget(g_d2d, &p, &g_rt))) return FALSE;
    ID2D1RenderTarget* rt = (ID2D1RenderTarget*)g_rt;
    D2D1_COLOR_F white = { 1, 1, 1, 1 };
    if (FAILED(rt->lpVtbl->CreateSolidColorBrush(rt, &white, NULL, &g_textBrush))) return FALSE;
    rt->lpVtbl->SetTextAntialiasMode(rt, D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    if (g_textParams) rt->lpVtbl->SetTextRenderingParams(rt, g_textParams);
    return TRUE;
}
static void textTargetRelease(void) {
    if (g_textBrush) { comRelease(g_textBrush); g_textBrush = NULL; }
    if (g_rt) { comRelease(g_rt); g_rt = NULL; }
}

static void drawTextGdi(const Font* f, const wchar_t* s, RECT rc, COLORREF col, UINT fmt) {
    HDC dc = g_sf->dc;
    HGDIOBJ old = SelectObject(dc, f->gdi);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    if (fmt & DT_VCENTER && fmt & DT_WORDBREAK) {          // DrawText centres only single lines: do it by hand
        RECT m = rc;
        DrawTextW(dc, s, -1, &m, (fmt & ~DT_VCENTER) | DT_CALCRECT | DT_NOPREFIX);
        int h = m.bottom - m.top;
        rc.top += (rc.bottom - rc.top - h) / 2;
        fmt &= ~DT_VCENTER;
    }
    GdiFlush();
    DrawTextW(dc, s, -1, &rc, fmt | DT_NOPREFIX);
    GdiFlush();
    SelectObject(dc, old);
    // GDI clears the alpha byte of what it touches; everything under GDI text is opaque
    for (int y = max((int)rc.top, 0); y < min((int)rc.bottom, g_sf->h); y++) {
        BYTE* p = (BYTE*)g_sf->bits + ((size_t)y * g_sf->w + max((int)rc.left, 0)) * 4;
        for (int x = max((int)rc.left, 0); x < min((int)rc.right, g_sf->w); x++, p += 4) p[3] = 255;
    }
}

static void drawText(const Font* f, const wchar_t* s, RECT rc, COLORREF col, UINT fmt) {
    if (!s || !*s) return;
    if (g_gdiText || !f->dw) { drawTextGdi(f, s, rc, col, fmt); return; }
    if (!textTarget()) return;
    RECT b = rc;
    if (b.left < 0) b.left = 0;
    if (b.top < 0) b.top = 0;
    if (b.right > g_sf->w) b.right = g_sf->w;
    if (b.bottom > g_sf->h) b.bottom = g_sf->h;
    if (b.right <= b.left || b.bottom <= b.top) return;

    IDWriteTextLayout* l = NULL;
    if (FAILED(g_dw->lpVtbl->CreateTextLayout(g_dw, s, (UINT32)wcslen(s), f->dw, (float)(rc.right - rc.left),
                                              (float)(rc.bottom - rc.top), &l))) return;
    l->lpVtbl->SetTextAlignment(l, (fmt & DT_CENTER) ? DWRITE_TEXT_ALIGNMENT_CENTER :
                                   (fmt & DT_RIGHT) ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    l->lpVtbl->SetParagraphAlignment(l, (fmt & DT_VCENTER) ? DWRITE_PARAGRAPH_ALIGNMENT_CENTER : DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    l->lpVtbl->SetWordWrapping(l, (fmt & DT_WORDBREAK) ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    if (fmt & DT_END_ELLIPSIS) {
        DWRITE_TRIMMING t = { DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        IDWriteInlineObject* sign = NULL;
        g_dw->lpVtbl->CreateEllipsisTrimmingSign(g_dw, f->dw, &sign);
        l->lpVtbl->SetTrimming(l, &t, sign);
        if (sign) comRelease(sign);
    }
    ID2D1RenderTarget* rt = (ID2D1RenderTarget*)g_rt;
    HRESULT hr = g_rt->lpVtbl->BindDC(g_rt, g_sf->sdc, &b);
    if (SUCCEEDED(hr)) {
        D2D1_COLOR_F clear = { 0, 0, 0, 0 };
        D2D1_COLOR_F c = { GetRValue(col) / 255.0f, GetGValue(col) / 255.0f, GetBValue(col) / 255.0f, 1.0f };
        D2D1_POINT_2F at = { (float)(rc.left - b.left), (float)(rc.top - b.top) };
        rt->lpVtbl->BeginDraw(rt);
        rt->lpVtbl->Clear(rt, &clear);
        g_textBrush->lpVtbl->SetColor(g_textBrush, &c);
        rt->lpVtbl->DrawTextLayout(rt, at, l, (ID2D1Brush*)g_textBrush, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        hr = rt->lpVtbl->EndDraw(rt, NULL, NULL);
    }
    comRelease(l);
    if (FAILED(hr)) { textTargetRelease(); return; }
    GdiFlush();
    for (int y = b.top; y < b.bottom; y++) {
        const BYTE* sp = (const BYTE*)g_sf->sbits + ((size_t)y * g_sf->w + b.left) * 4;
        BYTE* d = (BYTE*)g_sf->bits + ((size_t)y * g_sf->w + b.left) * 4;
        for (int x = b.left; x < b.right; x++, sp += 4, d += 4) {
            if (!sp[3]) continue;
            double ia = 1.0 - sp[3] / 255.0;
            d[0] = (BYTE)(sp[0] + d[0] * ia + 0.5);
            d[1] = (BYTE)(sp[1] + d[1] * ia + 0.5);
            d[2] = (BYTE)(sp[2] + d[2] * ia + 0.5);
            d[3] = (BYTE)(sp[3] + d[3] * ia + 0.5);
        }
    }
}

// ---------- fonts ----------
static BOOL hasFamily(const wchar_t* name) {
    IDWriteFontCollection* c = NULL;
    UINT32 idx = 0;
    BOOL found = FALSE;
    if (g_dw && SUCCEEDED(g_dw->lpVtbl->GetSystemFontCollection(g_dw, &c, FALSE)) && c) {
        c->lpVtbl->FindFamilyName(c, name, &idx, &found);
        comRelease(c);
    }
    return found;
}
static int CALLBACK gdiFontFound(const LOGFONTW* lf, const TEXTMETRICW* tm, DWORD type, LPARAM p) {
    (void)lf; (void)tm; (void)type;
    *(BOOL*)p = TRUE;
    return 0;
}
static BOOL hasGdiFamily(const wchar_t* name) {
    LOGFONTW lf = { 0 };
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(lf.lfFaceName, name, LF_FACESIZE - 1);
    BOOL found = FALSE;
    HDC dc = GetDC(NULL);
    EnumFontFamiliesExW(dc, &lf, gdiFontFound, (LPARAM)&found, 0);
    ReleaseDC(NULL, dc);
    return found;
}

static void freeFont(Font* f) {
    if (f->dw) { comRelease(f->dw); f->dw = NULL; }
    if (f->gdi) { DeleteObject(f->gdi); f->gdi = NULL; }
}
static void mkFont(Font* f, double dip, int weight) {
    freeFont(f);
    float px = (float)(dip * g_dpi / 96.0);
    if (g_dw) {
        const wchar_t* fam = hasFamily(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
        g_dw->lpVtbl->CreateTextFormat(g_dw, fam, NULL, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL,
                                       DWRITE_FONT_STRETCH_NORMAL, px, L"en-us", &f->dw);
    }
    const wchar_t* gfam = hasGdiFamily(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    f->gdi = CreateFontW(-(int)lround(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_TT_PRECIS,
                         CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, gfam);
}
static void makeFonts(void) {
    mkFont(&g_fBody, 14, FW_NORMAL);
    mkFont(&g_fStrong, 14, FW_SEMIBOLD);
    mkFont(&g_fCaption, 12, FW_NORMAL);
    mkFont(&g_fSmall, 12, FW_NORMAL);
}

// ---------- hover / press fades (83 ms, as the Windows 11 menus) ----------
#define ANIM_MAX 512
typedef struct { float v; ULONGLONG t; } AnimSlot;
static AnimSlot g_anim[ANIM_MAX];
static BOOL g_needFrame;

static double anim(int id, BOOL on) {
    if (id < 0 || id >= ANIM_MAX) return on ? 1.0 : 0.0;
    AnimSlot* s = &g_anim[id];
    float target = on ? 1.0f : 0.0f;
    ULONGLONG now = GetTickCount64();
    if (s->v == target) { s->t = now; return target; }
    ULONGLONG dt = now - s->t;
    if (dt > 100) dt = 16;
    float step = (float)dt / 83.0f;
    s->v = on ? (s->v + step > 1.0f ? 1.0f : s->v + step) : (s->v - step < 0.0f ? 0.0f : s->v - step);
    s->t = now;
    if (s->v != target) g_needFrame = TRUE;
    return s->v;
}
