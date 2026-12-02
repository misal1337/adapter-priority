// Adapter Priority - choose which network adapter Windows uses for the internet: manual metrics, a
// "Make primary" button, IPv4/IPv6 on or off per adapter, and Windows' "Prefer IPv4 over IPv6".
//
// The window runs without admin rights and changes nothing until Apply. Apply starts this exe elevated
// with --apply, so the UAC prompt is the only confirmation (see net.c).
//
// Command line:
//   --apply=<spec> --prefer4=0|1|-   (elevated) make the changes; exit code 0 or a Windows error
//   --list                           print the adapters (to a console, if any)
//   --dark / --light                 force a theme
//   --snap=<folder>                  save pictures of the window in both themes and quit

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <cfgmgr32.h>
#include <bcrypt.h>
#include <wlanapi.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <shlobj.h>
#include <wincodec.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <wchar.h>
#include <d2d1.h>     // must follow the shell headers: it redefines a macro they depend on
#include <dwrite.h>

#ifndef min
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif
#ifndef WM_DWMCOLORIZATIONCOLORCHANGED
#define WM_DWMCOLORIZATIONCOLORCHANGED 0x0320
#endif

#define APP_NAME L"Adapter Priority"
#include "version.h"
#define APP_W2(x) L##x
#define APP_W(x) APP_W2(x)
#define APP_VERSION L"v" APP_W(VER_STR)              // "v1.0", shown at the bottom left

static int g_dpi = 96;
static BOOL g_forceTheme;
static int dp(double dip) { return (int)lround(dip * g_dpi / 96.0); }

#include "gfx.c"
#include "chipset.c"
#include "net.c"
#include "isp.c"
#include "ipset.c"                                  // an adapter's IP and DNS settings (the IP settings window: ipdlg.c)

// ---------- widgets ----------
enum { W_NONE = 0, W_PREFER, W_ALLAUTO, W_APPLY, W_THEME, W_BLUR, W_RESTORE, W_UPDATE, W_ROW0 = 8 };
// per card: the two protocol lines (IPv4 then IPv6, each: on/off chip, metric −/+, Auto, Primary), then
// Make primary (both protocols) and the adapter's on/off switch
enum { R_V4, R_MINUS4, R_PLUS4, R_AUTO4, R_PRI4, R_V6, R_MINUS6, R_PLUS6, R_AUTO6, R_PRI6, R_PRIMARY, R_ONOFF, R_IPSET, R_N };
#define R_STRIDE (R_V6 - R_V4)                      // R_x6 = R_x4 + R_STRIDE
#define W_COUNT (W_ROW0 + MAX_AD * R_N)
#define PRESS 256                                   // anim slot offset for the pressed look (ANIM_MAX is 512)
static RECT g_rc[W_COUNT];
static HWND g_hwnd;
static int g_hot, g_press;
static BOOL g_active = TRUE, g_busy;
static wchar_t g_status[400];
static BOOL g_statusErr;
static BOOL g_statusKeep;                           // a message (an update's) that the regular rescan mustn't replace
static Font g_fIcon, g_fTitle, g_fGlyph, g_fTool, g_fDlgTitle;
#include "update.c"                                 // the update button (left out with NO_UPDATES)

// The two small buttons in the top card: the theme (0 follow Windows, 1 dark, 2 light) and blurring the
// IP addresses (for screenshots). Both are remembered in HKCU\Software\Adapter Priority.
static int g_themePref;
static BOOL g_blurIps;
#define PREFS_KEY L"Software\\Adapter Priority"
static DWORD readPref(const wchar_t* name) {
    DWORD v = 0, cb = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, PREFS_KEY, name, RRF_RT_REG_DWORD, NULL, &v, &cb) != ERROR_SUCCESS) v = 0;
    return v;
}
static void writePref(const wchar_t* name, DWORD v) { RegSetKeyValueW(HKEY_CURRENT_USER, PREFS_KEY, name, REG_DWORD, &v, sizeof v); }

// ---------- the original settings ----------
// The first time the app starts it records every adapter's settings as Windows had them: per protocol
// automatic or a metric, IPv4/IPv6 on or off, the adapter on or off, and "Prefer IPv4". "Restore original"
// loads them back as pending changes (Apply makes them). Kept in HKCU\Software\Adapter Priority:
// Original = "luid,auto4,m4,auto6,m6,bind4,bind6,on;..." plus OriginalPrefer4 and OriginalTime.
typedef struct { ULONG64 luid; int a[2]; ULONG m[2]; int b4, b6, on; } Orig;
static Orig g_orig[MAX_AD];
static int g_norig;
static BOOL g_origPrefer;
static wchar_t g_origWhen[64];

static const Orig* origFor(const Adapter* a) {
    for (int k = 0; k < g_norig; k++) if (g_orig[k].luid == a->luid.Value) return &g_orig[k];
    return NULL;
}

static void loadOrSaveOriginal(void) {
    wchar_t s[4096];
    DWORD cb = sizeof s;
    if (RegGetValueW(HKEY_CURRENT_USER, PREFS_KEY, L"Original", RRF_RT_REG_SZ, NULL, s, &cb) == ERROR_SUCCESS) {
        g_norig = 0;
        wchar_t* ctx = NULL;
        for (wchar_t* it = wcstok(s, L";", &ctx); it && g_norig < MAX_AD; it = wcstok(NULL, L";", &ctx)) {
            Orig o;
            if (swscanf(it, L"%llx,%d,%lu,%d,%lu,%d,%d,%d", &o.luid, &o.a[0], &o.m[0], &o.a[1], &o.m[1], &o.b4, &o.b6, &o.on) == 8)
                g_orig[g_norig++] = o;
        }
        g_origPrefer = readPref(L"OriginalPrefer4") != 0;
        cb = sizeof g_origWhen;
        if (RegGetValueW(HKEY_CURRENT_USER, PREFS_KEY, L"OriginalTime", RRF_RT_REG_SZ, NULL, g_origWhen, &cb) != ERROR_SUCCESS) g_origWhen[0] = 0;
        return;
    }
    // first launch: record what Windows has now
    int n = 0;
    s[0] = 0;
    g_norig = 0;
    for (int i = 0; i < g_nad; i++) {
        const Adapter* a = &g_ad[i];
        Orig o = { a->luid.Value, { curAuto(a, 0), curAuto(a, 1) }, { curMetric(a, 0), curMetric(a, 1) }, a->bind4, a->bind6, a->on };
        g_orig[g_norig++] = o;
        n += swprintf(s + n, 4096 - n, L"%llx,%d,%lu,%d,%lu,%d,%d,%d;", o.luid, o.a[0], o.m[0], o.a[1], o.m[1], o.b4, o.b6, o.on);
    }
    g_origPrefer = g_prefer4;
    SYSTEMTIME st;
    GetLocalTime(&st);
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_LONGDATE, &st, NULL, g_origWhen, 64, NULL);
    RegSetKeyValueW(HKEY_CURRENT_USER, PREFS_KEY, L"Original", REG_SZ, s, (DWORD)((wcslen(s) + 1) * sizeof(wchar_t)));
    RegSetKeyValueW(HKEY_CURRENT_USER, PREFS_KEY, L"OriginalTime", REG_SZ, g_origWhen, (DWORD)((wcslen(g_origWhen) + 1) * sizeof(wchar_t)));
    writePref(L"OriginalPrefer4", g_origPrefer);
}

// Would "Restore original" change anything (pending settings, or the theme and blur buttons)?
static BOOL restoreDiffers(void) {
    if (!g_norig) return FALSE;
    if (g_pPrefer4 != g_origPrefer || g_themePref != 0 || g_blurIps) return TRUE;
    for (int i = 0; i < g_nad; i++) {
        const Adapter* a = &g_ad[i];
        const Orig* o = origFor(a);
        if (!o) continue;
        if (a->pOn != o->on) return TRUE;
        if (!a->on) continue;                                    // switched off now: only switching it on can be restored
        if (a->pBind4 != o->b4 || a->pBind6 != o->b6) return TRUE;
        for (int f = 0; f < 2; f++) {
            if (!(f ? o->b6 : o->b4)) continue;                  // that protocol was off: its metric didn't matter
            if (a->pAuto[f] != o->a[f] || (!o->a[f] && a->pMetric[f] != o->m[f])) return TRUE;
        }
    }
    return FALSE;
}

static void restoreOriginal(void) {
    for (int i = 0; i < g_nad; i++) {
        Adapter* a = &g_ad[i];
        const Orig* o = origFor(a);
        if (!o) continue;
        a->pOn = o->on;
        if (!a->on) continue;
        a->pBind4 = o->b4;
        a->pBind6 = o->b6;
        for (int f = 0; f < 2; f++) { a->pAuto[f] = o->a[f]; if (!o->a[f]) a->pMetric[f] = o->m[f]; }
    }
    g_pPrefer4 = g_origPrefer;
}
static HICON g_shield;

#define CW 680
#define ROW_H 176
#define ROW_GAP 8
#define TIMER_SCAN 1
#define TIMER_ANIM 2
#define WM_APP_DONE (WM_APP + 1)

#define OFF_H 58                         // the slim row of a switched-off adapter: its switch, centred, lands where a card's is (top + 19)
#define TOP_H 66                         // the top card (what Windows uses now, and the two small buttons)
static int rowId(int i, int part) { return W_ROW0 + i * R_N + part; }
static int listH(void) { int nc = nCards(); return max(nc, 1) * (ROW_H + ROW_GAP) + (g_nad - nc) * (OFF_H + ROW_GAP); }
static int clientH(void) { return 20 + TOP_H + 12 + listH() + 4 + 32 + 46 + 36 + 16; }

static void redraw(void) { if (g_hwnd) InvalidateRect(g_hwnd, NULL, FALSE); }

static void defaultStatus(void) {
    g_statusErr = FALSE;
    if (!g_nad) { wcscpy(g_status, L"No connected network adapter was found."); return; }
    int n = 0;
    if (g_pPrefer4 != g_prefer4) n++;
    const Adapter* offInUse = NULL;
    for (int i = 0; i < g_nad; i++) {
        const Adapter* a = &g_ad[i];
        if (a->pOn != a->on) { n++; if (!a->pOn && (a->use4 || a->use6)) offInUse = a; continue; }
        if (!a->on) continue;
        n += metricChangedF(a, 0) + metricChangedF(a, 1) + (a->pBind4 != a->bind4) + (a->pBind6 != a->bind6);
    }
    if (n && offInUse)
        swprintf(g_status, 400, L"%d change%s waiting. %s carries your internet now: switching it off moves new connections to the next "
                 L"adapter. Nothing changes until you press Apply.", n, n == 1 ? L"" : L"s", offInUse->name);
    else if (n) swprintf(g_status, 400, L"%d change%s waiting. Nothing changes until you press Apply.", n, n == 1 ? L"" : L"s");
    else wcscpy(g_status, L"Make an adapter primary for both protocols, or for IPv4 or IPv6 alone, or set the metrics, then press "
                          L"Apply. The lowest metric wins. Connections already open stay on their adapter until the app reconnects.");
}

// ---------- layout ----------
static void layout(void) {
    memset(g_rc, 0, sizeof g_rc);
    int y = 20 + TOP_H + 12, nc = nCards();
    for (int i = nc; i < g_nad; i++) {                      // switched-off adapters: only their switch
        int oy = y + max(nc, 1) * (ROW_H + ROW_GAP) + (i - nc) * (OFF_H + ROW_GAP);
        // the same column as on a card (left of where Make primary sits), so the switch doesn't move sideways
        // when the adapter goes off or comes back
        SetRect(&g_rc[rowId(i, R_ONOFF)], dp(CW - 20 - 16 - 124 - 16 - 40 - 48), dp(oy + 19), dp(CW - 20 - 16 - 124 - 16), dp(oy + 39));
    }
    for (int i = 0; i < nc; i++, y += ROW_H + ROW_GAP) {
        for (int f = 0; f < 2; f++) {                       // one controls line per protocol: IPv4, then IPv6
            int cy = y + 106 + f * 30, o = f * R_STRIDE;
            SetRect(&g_rc[rowId(i, R_V4 + o)], dp(76), dp(cy), dp(76 + 64), dp(cy + 26));
            SetRect(&g_rc[rowId(i, R_MINUS4 + o)], dp(212), dp(cy), dp(212 + 30), dp(cy + 26));
            SetRect(&g_rc[rowId(i, R_PLUS4 + o)], dp(302), dp(cy), dp(302 + 30), dp(cy + 26));
            SetRect(&g_rc[rowId(i, R_AUTO4 + o)], dp(340), dp(cy), dp(340 + 58), dp(cy + 26));
            SetRect(&g_rc[rowId(i, R_PRI4 + o)], dp(410), dp(cy - 1), dp(410 + 96), dp(cy + 27));
        }
        SetRect(&g_rc[rowId(i, R_PRIMARY)], dp(CW - 20 - 16 - 124), dp(y + 14), dp(CW - 20 - 16), dp(y + 14 + 30));
        SetRect(&g_rc[rowId(i, R_IPSET)], dp(CW - 20 - 16 - 124), dp(y + 50), dp(CW - 20 - 16), dp(y + 50 + 30));
        // the on/off switch: left of Make primary, its On/Off label left of it (the whole area clicks)
        SetRect(&g_rc[rowId(i, R_ONOFF)], dp(CW - 20 - 16 - 124 - 16 - 40 - 48), dp(y + 19), dp(CW - 20 - 16 - 124 - 16), dp(y + 39));
    }
    // the two small buttons at the right of the top card: blur IPs, then the theme
    SetRect(&g_rc[W_THEME], dp(CW - 20 - 14 - 32), dp(20 + 17), dp(CW - 20 - 14), dp(20 + 49));
    SetRect(&g_rc[W_BLUR], dp(CW - 20 - 14 - 32 - 6 - 32), dp(20 + 17), dp(CW - 20 - 14 - 32 - 6), dp(20 + 49));
#ifndef NO_UPDATES
    SetRect(&g_rc[W_UPDATE], dp(CW - 20 - 14 - 3 * 32 - 2 * 6), dp(20 + 17), dp(CW - 20 - 14 - 2 * 32 - 2 * 6), dp(20 + 49));
#endif
    y = 20 + TOP_H + 12 + listH() + 4;
    SetRect(&g_rc[W_PREFER], dp(20), dp(y), dp(CW - 20), dp(y + 32));
    int by = 20 + TOP_H + 12 + listH() + 4 + 32 + 46;
    SetRect(&g_rc[W_APPLY], dp(CW - 20 - 140), dp(by), dp(CW - 20), dp(by + 36));
    SetRect(&g_rc[W_ALLAUTO], dp(CW - 20 - 140 - 8 - 160), dp(by), dp(CW - 20 - 140 - 8), dp(by + 36));
    SetRect(&g_rc[W_RESTORE], dp(CW - 20 - 140 - 8 - 160 - 8 - 160), dp(by), dp(CW - 20 - 140 - 8 - 160 - 8), dp(by + 36));
}

static BOOL rowEnabled(int i) { return !g_busy && i < g_nad; }
// The protocol is on now and stays on (so its metric can be set).
static BOOL protoLive(const Adapter* a, int f) { return a->on && a->pOn && (f ? a->bind6 && a->pBind6 : a->bind4 && a->pBind4); }
static BOOL enabled(int id) {
    if (g_busy) return FALSE;
    if (id == W_APPLY) return anyPending() && !leavesNothing();
    if (id == W_ALLAUTO) {
        for (int i = 0; i < nCards(); i++) if (!g_ad[i].pAuto[0] || !g_ad[i].pAuto[1]) return TRUE;
        return FALSE;
    }
    if (id == W_PREFER || id == W_THEME || id == W_BLUR || id == W_UPDATE) return TRUE;
    if (id == W_RESTORE) return restoreDiffers();
    if (id >= W_ROW0) {
        int i = (id - W_ROW0) / R_N, part = (id - W_ROW0) % R_N;
        if (!rowEnabled(i)) return FALSE;
        const Adapter* a = &g_ad[i];
        if (part == R_ONOFF) return TRUE;
        if (!a->on || !a->pOn) return FALSE;                  // an adapter that is (or will be) off has nothing else to set
        if (part == R_IPSET) return TRUE;
        BOOL anyIp = a->pBind4 || a->pBind6;
        if (part == R_V4 || part == R_V6) return TRUE;
        if (part == R_PRIMARY) {
            // nothing to do if it already carries both IPv4 and IPv6, unless another adapter has been made
            // primary but not applied yet (then this button takes it back)
            if (!anyIp || nCards() < 2) return FALSE;
            BOOL pending = FALSE;
            for (int k = 0; k < nCards(); k++) if (metricChanged(&g_ad[k])) pending = TRUE;
            return !(a->use4 && a->use6) || pending;
        }
        int f = part >= R_V6 ? 1 : 0, p = part - f * R_STRIDE;
        if (!protoLive(a, f)) return FALSE;                    // the protocol is (or will be) off: no metric to set
        switch (p) {
        case R_MINUS4: return a->pAuto[f] || a->pMetric[f] > 1;
        case R_PLUS4:  return a->pAuto[f] || a->pMetric[f] < 9999;
        case R_AUTO4:  return TRUE;
        case R_PRI4: {
            // the same rule per protocol, and only if another adapter has this protocol to compare with
            int others = 0;
            BOOL pending = FALSE;
            for (int k = 0; k < nCards(); k++) {
                if (k != i && protoLive(&g_ad[k], f)) others++;
                if (metricChangedF(&g_ad[k], f)) pending = TRUE;
            }
            if (costOf(a, f) == ~0UL) return FALSE;              // no internet route of this protocol: nothing to win
            return others > 0 && (!(f ? a->use6 : a->use4) || pending);
        }
        }
        return TRUE;
    }
    return FALSE;
}

static int hitTest(int x, int y) {
    POINT p = { x, y };
    for (int id = 1; id < W_COUNT; id++)
        if (g_rc[id].right > g_rc[id].left && PtInRect(&g_rc[id], p) && enabled(id)) return id;
    return W_NONE;
}

// ---------- painting ----------
static void mkIconFont(Font* f, double dip) {
    freeFont(f);
    if (!g_dw) return;
    const wchar_t* fam = hasFamily(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    g_dw->lpVtbl->CreateTextFormat(g_dw, fam, NULL, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                   DWRITE_FONT_STRETCH_NORMAL, (float)(dip * g_dpi / 96.0), L"en-us", &f->dw);
}
static void allFonts(void) {
    makeFonts();
    mkFont(&g_fTitle, 16, FW_SEMIBOLD);
    mkFont(&g_fDlgTitle, 20, FW_SEMIBOLD);
    mkIconFont(&g_fIcon, 26);
    mkIconFont(&g_fGlyph, 12);
    mkIconFont(&g_fTool, 16);
    if (g_shield) DestroyIcon(g_shield);
    g_shield = NULL;
    SHSTOCKICONINFO si = { sizeof si };
    if (SUCCEEDED(SHGetStockIconInfo(SIID_SHIELD, SHGSI_ICONLOCATION, &si))) {
        HICON big = NULL;
        PrivateExtractIconsW(si.szPath, si.iIcon, dp(16), dp(16), &big, NULL, 1, 0);
        g_shield = big;
    }
}

static int textWidth(const Font* f, const wchar_t* s) {
    if (!g_dw || !f->dw || !s || !*s) return 0;
    IDWriteTextLayout* l = NULL;
    int w = 0;
    if (SUCCEEDED(g_dw->lpVtbl->CreateTextLayout(g_dw, s, (UINT32)wcslen(s), f->dw, 4000.0f, 200.0f, &l))) {
        DWRITE_TEXT_METRICS m;
        if (SUCCEEDED(l->lpVtbl->GetMetrics(l, &m))) w = (int)ceil(m.widthIncludingTrailingWhitespace);
        comRelease(l);
    }
    return w;
}

// WCU's button blue: the accent colour DWM reports (the same in both themes), with a Windows 11 blue fallback.
// White labels sit on it, as in WCU.
static COLORREF wcuBlue(void) {
    DWORD argb = 0;
    BOOL opaque = FALSE;
    if (SUCCEEDED(DwmGetColorizationColor(&argb, &opaque))) {
        COLORREF c = RGB((argb >> 16) & 0xFF, (argb >> 8) & 0xFF, argb & 0xFF);
        if (c != RGB(0, 0, 0)) return c;
    }
    return g_dark ? RGB(76, 194, 255) : RGB(0, 95, 184);
}
static COLORREF mixRGB(COLORREF a, COLORREF b, double t) {
    return RGB((int)(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * t), (int)(GetGValue(a) + (GetGValue(b) - GetGValue(a)) * t),
               (int)(GetBValue(a) + (GetBValue(b) - GetBValue(a)) * t));
}
// A standard WinUI button; primary = accent. shield puts the UAC shield before the label. green = a
// standard button that turns WCU's flat blue on hover (Make primary).
static void drawButtonEx(int id, const wchar_t* label, BOOL primary, BOOL shield, BOOL green);
static void drawButton(int id, const wchar_t* label, BOOL primary, BOOL shield) { drawButtonEx(id, label, primary, shield, FALSE); }
static void drawButtonEx(int id, const wchar_t* label, BOOL primary, BOOL shield, BOOL green) {
    RECT b = g_rc[id];
    BOOL en = enabled(id);
    double hv = anim(id, en && g_hot == id && (g_press == W_NONE || g_press == id));
    double pr = anim(PRESS + id, en && g_hot == id && g_press == id);
    COLORREF tc;
    const Font* lf = &g_fBody;
    if (green && en) {
        // at rest a standard button; on hover it fades into WCU's primary button: flat accent blue, no
        // outline, white label (pressing darkens it a touch)
        fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), ctlFill());
        strokeRoundRectElev(b.left, b.top, b.right, b.bottom, dp(4), 1, ctlStroke(), ctlStrokeBottom());
        if (hv > 0) fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), colOf(wcuBlue(), hv));    // flat: one colour
        if (pr > 0) fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), mkc(0, 0, 0, 0.12 * pr));
        tc = mixRGB(textRGB(), RGB(255, 255, 255), hv);    // same font throughout: only the colour changes
    } else if (primary && en) {
        fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), colOf(accentRGB(), 1.0 - 0.1 * hv - 0.1 * pr));
        strokeRoundRectElev(b.left, b.top, b.right, b.bottom, dp(4), 1, mkc(255, 255, 255, 0.08), mkc(0, 0, 0, g_dark ? 0.14 : 0.40));
        tc = pr > 0.5 ? (g_dark ? RGB(40, 40, 40) : RGB(230, 230, 230)) : onAccentRGB();
    } else if (primary) {
        fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), g_dark ? mkc(255, 255, 255, 0.1581) : mkc(0, 0, 0, 0.2169));
        tc = g_dark ? RGB(167, 167, 167) : RGB(255, 255, 255);
    } else {
        Col fill = en ? lerpCol(lerpCol(ctlFill(), ctlHover(), hv), ctlPressed(), pr) : ctlDisabled();
        fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), fill);
        strokeRoundRectElev(b.left, b.top, b.right, b.bottom, dp(4), 1, ctlStroke(), en ? ctlStrokeBottom() : ctlStroke());
        tc = en ? (pr > 0.5 ? mutedRGB() : textRGB()) : disabledRGB();
    }
    int iconW = (shield && en && g_shield) ? dp(16) + dp(8) : 0;
    int tw = textWidth(lf, label);
    int x0 = (b.left + b.right - iconW - tw) / 2;
    if (iconW) DrawIconEx(g_main.dc, x0, (b.top + b.bottom - dp(16)) / 2, g_shield, dp(16), dp(16), 0, NULL, DI_NORMAL);
    RECT t = { x0 + iconW, b.top, x0 + iconW + tw + dp(2), b.bottom };
    if (!tw) t = b;
    drawText(lf, label, t, tc, (tw ? DT_LEFT : DT_CENTER) | DT_VCENTER | DT_SINGLELINE);
}

// A small toggle chip (IPv4, IPv6, Auto): accent-filled when on.
static void drawChip(int id, const wchar_t* label, BOOL on, BOOL changed) {
    RECT b = g_rc[id];
    BOOL en = enabled(id);
    double hv = anim(id, en && g_hot == id);
    double pr = anim(PRESS + id, en && g_hot == id && g_press == id);
    COLORREF tc;
    if (on && en) {
        fillRoundRect(b.left, b.top, b.right, b.bottom, dp(13), colOf(accentRGB(), 1.0 - 0.1 * hv - 0.1 * pr));
        tc = onAccentRGB();
    } else {
        Col fill = en ? lerpCol(lerpCol(ctlFill(), ctlHover(), hv), ctlPressed(), pr) : ctlDisabled();
        fillRoundRect(b.left, b.top, b.right, b.bottom, dp(13), fill);
        strokeRoundRect(b.left, b.top, b.right, b.bottom, dp(13), 1, ctlStrokeBottom());
        tc = en ? (on ? textRGB() : mutedRGB()) : disabledRGB();
    }
    wchar_t s[32];
    swprintf(s, 32, L"%s%s", label, changed ? L" •" : L"");
    drawText(&g_fCaption, s, b, tc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

// A WinUI toggle switch with its On/Off label on the left. changed adds a dot: pending until Apply.
static void drawToggle(int id, BOOL on, BOOL changed) {
    RECT b = g_rc[id];
    BOOL en = enabled(id);
    double hv = anim(id, en && g_hot == id);
    double pr = anim(PRESS + id, en && g_hot == id && g_press == id);
    int tl = b.right - dp(40), tt = (b.top + b.bottom) / 2 - dp(10), tr = b.right, tb = tt + dp(20);
    double knobR = (dp(12) + dp(2) * hv - dp(2) * pr) / 2.0;          // grows a little on hover, like WinUI
    if (on) {
        fillRoundRect(tl, tt, tr, tb, dp(10), colOf(accentRGB(), 1.0 - 0.1 * hv - 0.1 * pr));
        double kx = tr - dp(10), ky = (tt + tb) / 2.0;
        fillRoundRect((int)(kx - knobR), (int)(ky - knobR), (int)(kx + knobR), (int)(ky + knobR), knobR, colOf(onAccentRGB(), 1));
    } else {
        fillRoundRect(tl, tt, tr, tb, dp(10), lerpCol(lerpCol(ctlFill(), ctlHover(), hv), ctlPressed(), pr));
        strokeRoundRect(tl, tt, tr, tb, dp(10), 1, g_dark ? mkc(255, 255, 255, 0.5442) : mkc(0, 0, 0, 0.4458));
        double kr = knobR - dp(1);
        double kx = tl + dp(10), ky = (tt + tb) / 2.0;
        fillRoundRect((int)(kx - kr), (int)(ky - kr), (int)(kx + kr), (int)(ky + kr), kr, colOf(mutedRGB(), 1));
    }
    wchar_t s[16];
    swprintf(s, 16, L"%s%s", on ? L"On" : L"Off", changed ? L" •" : L"");
    RECT lr = { b.left, b.top, tl - dp(8), b.bottom };
    drawText(&g_fCaption, s, lr, changed ? accentRGB() : mutedRGB(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

// A small subtle icon button (Windows 11 toolbar style): no fill at rest, a soft fill on hover. on = the
// thing it toggles is active (a faint fill stays, like a toggled toolbar button).
static void drawToolButton(int id, const wchar_t* glyph, BOOL on) {
    RECT b = g_rc[id];
    double hv = anim(id, g_hot == id);
    double pr = anim(PRESS + id, g_hot == id && g_press == id);
    Col fill = lerpCol(lerpCol(on ? subtleHover() : mkc(0, 0, 0, 0), subtleHover(), hv), subtlePressed(), pr);
    if (fill.a > 0) fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), fill);
    drawText(&g_fTool, glyph, b, pr > 0.5 ? mutedRGB() : textRGB(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

// One box-blur pass of radius rad along a line of n pixels (stride apart), with a running sum. Pixels beyond the
// ends count as edge, which here is always the plain background the text was copied onto.
static void boxLine(float* p, int n, int stride, int rad, float* tmp) {
    for (int c = 0; c < 4; c++) {
        float s = 0;
        for (int k = -rad; k <= rad; k++) s += p[(size_t)min(max(k, 0), n - 1) * stride + c];
        for (int i = 0; i < n; i++) {
            tmp[i] = s / (2 * rad + 1);
            s += p[(size_t)min(i + rad + 1, n - 1) * stride + c] - p[(size_t)max(i - rad, 0) * stride + c];
        }
        for (int i = 0; i < n; i++) p[(size_t)i * stride + c] = tmp[i];
    }
}
static float smooth01(float t) { t = t < 0 ? 0 : t > 1 ? 1 : t; return t * t * (3 - 2 * t); }

// Blurs the text drawn in [x0, x1) of the line [top, bottom) so it stays recognisable as an address but can't be
// read, and blends it softly into the card. The text is copied onto a patch of the plain background (bg, a pixel
// of empty card) with room all round, blurred there (three box passes each way: close to a Gaussian, no streaks
// from clamped edges), and laid back with soft edges, so there is no box around it. Neighbouring lines and the
// readable part just left of x0 are left alone. Premultiplied pixels, alpha included.
static void blurText(int x0, int x1, int top, int bottom, const BYTE* bg) {
    int rad = max(2, dp(3)), pad = 3 * rad + dp(2), fadeL = dp(3), fadeV = dp(3);
    int bx0 = x0 - pad, by0 = top - pad, W = (x1 - x0) + 2 * pad, H = (bottom - top) + 2 * pad;
    if (x1 <= x0 || bottom <= top) return;
    float* buf = (float*)malloc(sizeof(float) * 4 * (size_t)W * H);
    float* tmp = (float*)malloc(sizeof(float) * (size_t)max(W, H));
    if (!buf || !tmp) { free(buf); free(tmp); return; }
    BYTE* px = (BYTE*)g_sf->bits;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++) {
            int sx = bx0 + x, sy = by0 + y;
            BOOL text = sx >= x0 && sx < x1 && sy >= top && sy < bottom && sx >= 0 && sy >= 0 && sx < g_sf->w && sy < g_sf->h;
            const BYTE* s = text ? px + ((size_t)sy * g_sf->w + sx) * 4 : bg;
            for (int c = 0; c < 4; c++) buf[((size_t)y * W + x) * 4 + c] = s[c];
        }
    for (int pass = 0; pass < 3; pass++) {
        for (int y = 0; y < H; y++) boxLine(buf + (size_t)y * W * 4, W, 4, rad, tmp);
        for (int x = 0; x < W; x++) boxLine(buf + (size_t)x * 4, H, W * 4, rad, tmp);
    }
    // lay it back: fully over the address, fading out to the right (into empty card) and at the line's top and
    // bottom; only a few pixels to the left, where the label or the readable "2406:" ends
    for (int sy = max(top, 0); sy < min(bottom, g_sf->h); sy++) {
        float mv = min(smooth01((float)(sy - top + 1) / fadeV), smooth01((float)(bottom - sy) / fadeV));
        for (int sx = max(x0 - fadeL, 0); sx < min(x1 + pad, g_sf->w); sx++) {
            float mh = sx < x0 ? smooth01((float)(sx - (x0 - fadeL)) / fadeL)
                     : sx < x1 ? 1.0f : 1.0f - smooth01((float)(sx - x1) / pad);
            float m = mh * mv;
            if (m <= 0) continue;
            BYTE* d = px + ((size_t)sy * g_sf->w + sx) * 4;
            const float* b = buf + ((size_t)(sy - by0) * W + (sx - bx0)) * 4;
            for (int c = 0; c < 4; c++) d[c] = (BYTE)min(255.0f, max(0.0f, b[c] * m + d[c] * (1 - m) + 0.5f));
        }
    }
    free(buf); free(tmp);
}
// How much of an address stays readable when blurring: nothing of an IPv4; of an IPv6 its first group of
// up to 4 hex digits and the colon after it (e.g. "2406:"), which says only which kind of address it is.
static int keepChars(const wchar_t* v) {
    const wchar_t* c = wcschr(v, L':');
    return c ? (int)(c - v) + 1 : 0;
}
// ---------- addresses: click one to copy it ----------
// Each address drawn is remembered with its place on screen (re-made every frame); hovering one shows a hand and
// underlines it, and a click copies it.
#define MAX_COPY (MAX_AD * 3)
#define TIMER_COPIED 3
typedef struct { RECT rc; wchar_t text[80]; } CopySpot;
static CopySpot g_copy[MAX_COPY];
static int g_ncopy, g_hotCopy = -1, g_pressCopy = -1;

static int copyAt(int x, int y) {
    POINT p = { x, y };
    for (int i = 0; i < g_ncopy; i++) if (PtInRect(&g_copy[i].rc, p)) return i;
    return -1;
}
// Registers an address drawn at [x0, x1) in the text line r, and underlines it while hovered
static void copySpot(const wchar_t* text, int x0, int x1, RECT r, COLORREF col) {
    if (!text[0] || g_ncopy >= MAX_COPY || x1 <= x0) return;
    CopySpot* s = &g_copy[g_ncopy];
    SetRect(&s->rc, x0, r.top, x1, r.bottom);
    lstrcpynW(s->text, text, 80);
    if (g_hotCopy == g_ncopy) {
        int uy = (r.top + r.bottom) / 2 + dp(8);
        fillRoundRect(x0, uy, x1, uy + max(1, dp(1)), 0, (Col){ GetRValue(col), GetGValue(col), GetBValue(col), 0.8 });
    }
    g_ncopy++;
}
static void copyClicked(int i) {
    if (i < 0 || i >= g_ncopy || !OpenClipboard(g_hwnd)) return;
    size_t n = wcslen(g_copy[i].text) + 1;
    HGLOBAL m = GlobalAlloc(GMEM_MOVEABLE, n * sizeof(wchar_t));
    BOOL ok = FALSE;
    if (m) {
        memcpy(GlobalLock(m), g_copy[i].text, n * sizeof(wchar_t));
        GlobalUnlock(m);
        EmptyClipboard();
        ok = SetClipboardData(CF_UNICODETEXT, m) != NULL;
        if (!ok) GlobalFree(m);
    }
    CloseClipboard();
    g_statusErr = !ok;
    if (!ok) wcscpy(g_status, L"Couldn't copy to the clipboard.");
    else if (g_blurIps) wcscpy(g_status, L"Address copied to the clipboard.");          // blurred on screen: not spelled out
    else swprintf(g_status, 400, L"Copied %s to the clipboard.", g_copy[i].text);
    SetTimer(g_hwnd, TIMER_COPIED, 2500, NULL);
    redraw();
}

// Draws "label value" left-aligned in r and, with IP blurring on, blurs the value (keeping an IPv6 prefix).
static void drawAddr(const Font* f, const wchar_t* label, const wchar_t* value, RECT r, COLORREF col) {
    wchar_t s[300], keep[300];
    swprintf(s, 300, L"%s%s", label, value);
    drawText(f, s, r, col, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (value[0]) {
        int x0 = r.left + textWidth(f, label);
        copySpot(value, x0, min((int)r.right, x0 + textWidth(f, value)), r, col);
    }
    if (g_blurIps && value[0]) {
        swprintf(keep, 300, L"%s%.*s", label, keepChars(value), value);
        int x0 = r.left + textWidth(f, keep), x1 = min((int)r.right, r.left + textWidth(f, s) + dp(2));
        // the background to blur onto: empty card at the line's right end (addresses never reach it)
        int bxs = min(max((int)r.right - dp(2), 0), g_sf->w - 1), bys = min(max((int)(r.top + r.bottom) / 2, 0), g_sf->h - 1);
        BYTE bg[4];
        memcpy(bg, (BYTE*)g_sf->bits + ((size_t)bys * g_sf->w + bxs) * 4, 4);
        if (x1 > x0) blurText(x0, x1, r.top, r.bottom, bg);
    }
}

// A square subtle button with a glyph (− and +).
static void drawGlyphButton(int id, const wchar_t* glyph) {
    RECT b = g_rc[id];
    BOOL en = enabled(id);
    double hv = anim(id, en && g_hot == id);
    double pr = anim(PRESS + id, en && g_hot == id && g_press == id);
    Col fill = en ? lerpCol(lerpCol(ctlFill(), ctlHover(), hv), ctlPressed(), pr) : ctlDisabled();
    fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), fill);
    strokeRoundRect(b.left, b.top, b.right, b.bottom, dp(4), 1, ctlStroke());
    drawText(&g_fGlyph, glyph, b, en ? textRGB() : disabledRGB(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void speedText(ULONG64 bps, wchar_t* out, int cch) {
    if (!bps) { out[0] = 0; return; }                  // as PE Network Manager writes it
    if (bps >= 1000000000ULL) {
        double g = bps / 1e9;
        swprintf(out, cch, g == floor(g) ? L"%.0f Gbps" : L"%.1f Gbps", g);
    } else if (bps >= 1000000ULL) swprintf(out, cch, L"%.0f Mbps", bps / 1e6);
    else swprintf(out, cch, L"%.0f kbps", bps / 1e3);
}

static const Adapter* inUse(BOOL v6) {
    for (int i = 0; i < g_nad; i++) if (v6 ? g_ad[i].use6 : g_ad[i].use4) return &g_ad[i];
    return NULL;
}

static BOOL g_snapDpi;                              // --snap with --dpi=N: draw at that scaling, not the window's
static void renderMain(void) {
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    if (g_snapDpi) SetRect(&rc, 0, 0, dp(CW), dp(clientH()));
    surfaceSize(&g_main, rc.right, rc.bottom);
    g_sf = &g_main;
    g_needFrame = FALSE;
    clearSurface(baseRGB(), !g_mica);
    g_ncopy = 0;                                     // the addresses on screen, made afresh with each frame

    // what Windows is using now
    RECT top = { dp(20), dp(20), dp(CW - 20), dp(20 + TOP_H) };
    fillRoundRect(top.left, top.top, top.right, top.bottom, dp(8), cardFill());
    strokeRoundRect(top.left, top.top, top.right, top.bottom, dp(8), 1, cardStroke());
    int tright = (g_rc[W_UPDATE].right ? g_rc[W_UPDATE].left : g_rc[W_BLUR].left) - dp(12);
    RECT tl = { top.left + dp(20), top.top + dp(12), tright, top.top + dp(32) };
    drawText(&g_fCaption, L"Windows sends new internet connections through", tl, mutedRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    const Adapter* u4 = inUse(FALSE), *u6 = inUse(TRUE);
    wchar_t now[300];
    swprintf(now, 300, L"IPv4: %s     IPv6: %s", u4 ? u4->name : L"none", u6 ? u6->name : L"none");
    RECT tn = { top.left + dp(20), top.top + dp(32), tright, top.top + dp(56) };
    drawText(&g_fTitle, now, tn, textRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    // blur IPs: an eye (addresses shown) or a crossed-out eye (blurred); theme: a moon in light, a sun in dark
    drawToolButton(W_BLUR, g_blurIps ? L"\xED1A" : L"\xE890", g_blurIps);
    drawToolButton(W_THEME, g_dark ? L"\xE706" : L"\xE708", FALSE);
#ifndef NO_UPDATES
    // updates: the sync arrows; once a newer version is known, a download arrow with an accent dot
    {
        BOOL avail = g_upd == UPD_AVAILABLE;
        drawToolButton(W_UPDATE, avail ? L"\xE896" : L"\xE895", avail || (g_upd == UPD_CHECKING && !g_updQuiet) || g_upd == UPD_DOWNLOADING);
        if (avail) {
            RECT b = g_rc[W_UPDATE];
            int d = dp(7);
            COLORREF a = accentRGB();
            fillRoundRect(b.right - d - dp(3), b.top + dp(3), b.right - dp(3), b.top + dp(3) + d, d / 2, mkc(GetRValue(a), GetGValue(a), GetBValue(a), 1.0));
        }
    }
#endif

    // the adapters
    int y = 20 + TOP_H + 12, nc = nCards();
    if (!nc) {
        RECT e = { dp(20), dp(y), dp(CW - 20), dp(y + ROW_H) };
        fillRoundRect(e.left, e.top, e.right, e.bottom, dp(8), cardFill());
        drawText(&g_fBody, L"No network adapter with a valid IP address", e, mutedRGB(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    // switched-off adapters: one slim row each, with only their switch
    for (int i = nc; i < g_nad; i++) {
        const Adapter* a = &g_ad[i];
        int oy = y + max(nc, 1) * (ROW_H + ROW_GAP) + (i - nc) * (OFF_H + ROW_GAP);
        RECT c = { dp(20), dp(oy), dp(CW - 20), dp(oy + OFF_H) };
        fillRoundRect(c.left, c.top, c.right, c.bottom, dp(8), cardFill());
        strokeRoundRect(c.left, c.top, c.right, c.bottom, dp(8), 1, cardStroke());
        RECT ic = { c.left + dp(14), c.top, c.left + dp(14 + 36), c.bottom };
        drawText(&g_fGlyph, a->ifType == IF_TYPE_IEEE80211 ? L"\xE701" : L"\xE839", ic, disabledRGB(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        wchar_t t[400];
        swprintf(t, 400, a->pOn ? L"%s  ·  switched on when you press Apply" : L"%s  ·  switched off  ·  %s", a->name,
                 a->chipset[0] && sameMaker(a->shortName, a->chipset) && wcscmp(a->chipset, L"Intel CNVi") ? a->chipset : a->shortName);
        RECT tr = { dp(76), c.top, g_rc[rowId(i, R_ONOFF)].left - dp(8), c.bottom };
        drawText(&g_fCaption, t, tr, a->pOn ? textRGB() : mutedRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        drawToggle(rowId(i, R_ONOFF), a->pOn, a->pOn != a->on);
    }
    for (int i = 0; i < nc; i++, y += ROW_H + ROW_GAP) {
        const Adapter* a = &g_ad[i];
        RECT c = { dp(20), dp(y), dp(CW - 20), dp(y + ROW_H) };
        fillRoundRect(c.left, c.top, c.right, c.bottom, dp(8), cardFill());
        strokeRoundRect(c.left, c.top, c.right, c.bottom, dp(8), 1, cardStroke());
        // the logo (or adapter icon): centred between the card's border and the name, which starts at 76
        int lx = c.left + (dp(76) - c.left - dp(36)) / 2;
        RECT ic = { lx, c.top + dp(12), lx + dp(36), c.top + dp(12 + 40) };
        BOOL off = !a->on || !a->pOn;                          // switched off now, or will be after Apply
        BOOL any = !off && (a->pBind4 || a->pBind6);
        // the provider, its public addresses and logo, once known (isp.c)
        wchar_t isp[96] = L"", pubs[160] = L"", pubs6[160] = L"";   // public IPv4 line, then IPv6 on its own line:
        wchar_t val4[64] = L"", val6[80] = L"";                     // label in pubs/pubs6, address in val4/val6 (blurrable)
        BOOL drewLogo = FALSE;
        int slot = a->on ? lookFor(a->alias, a->ip4, a->ip6) : -1;
        if (!a->on) wcscpy(pubs, a->pOn ? L"Switched off. It's switched on when you press Apply." : L"Switched off in Windows");
        else if (!a->pOn) wcscpy(pubs, L"Will be switched off when you press Apply");
        if (slot >= 0) {
            EnterCriticalSection(&g_lookLock);
            Look* L = &g_look[slot];
            lstrcpynW(isp, L->isp, 96);
            if (!a->pOn) ;                                     // keep the "will be switched off" line
            else if (L->pub4[0] || L->pub6[0]) {
                if (L->pub4[0]) { wcscpy(pubs, L"IPv4: "); lstrcpynW(val4, L->pub4, 64); }
                if (L->pub6[0]) {
                    if (L->pub4[0]) { wcscpy(pubs6, L"IPv6: "); lstrcpynW(val6, L->pub6, 80); }
                    else { wcscpy(pubs, L"IPv6: "); lstrcpynW(val4, L->pub6, 64); }
                }
            }
            else if (L->state <= 1) wcscpy(pubs, L"Looking up the provider…");
            if (a->pOn && val4[0] && !val6[0] && !a->ip6[0]) wcscpy(pubs6, L"IPv6: none on this connection");
            // it has an IPv6 address, but its public one isn't known (yet)
            else if (a->pOn && val4[0] && !val6[0] && a->ip6[0])
                wcscpy(pubs6, L->state <= 1 ? L"IPv6: looking it up…" : L"IPv6: no reply over IPv6 yet, trying again shortly");
            // a logo that would vanish into the card (a black mark on the dark theme, a white one on the light theme)
            // sits a little smaller on a soft rounded tile of the opposite shade, like an app icon
            if (L->logo && !L->lumDone) { L->lum = logoLum(L->logo, L->logoW, L->logoH); L->lumDone = TRUE; }
            // contrast ratio against the card (dark ≈ #2B2B2B, light ≈ #FBFBFB): under 2:1 it would vanish
            double bgLum = g_dark ? 0.024 : 0.96, lo = min((double)L->lum, bgLum), hi = max((double)L->lum, bgLum);
            BOOL tile = L->logo && (hi + 0.05) / (lo + 0.05) < 2.0;
            int sz = tile ? dp(28) : dp(36);
            if (L->logo && L->scaledSz != sz) { free(L->scaled); L->scaled = scaleLogo(L->logo, L->logoW, L->logoH, sz); L->scaledSz = L->scaled ? sz : 0; }
            if (L->scaled) {
                // centre what's visible of the logo (its file may have empty margins) between the card's border and the
                // name's first letter: equal gaps on both sides
                int vx0 = sz, vx1 = -1;
                for (int yy = 0; yy < sz; yy++)
                    for (int xx = 0; xx < sz; xx++)
                        if (L->scaled[((size_t)yy * sz + xx) * 4 + 3] > 128) { if (xx < vx0) vx0 = xx; if (xx > vx1) vx1 = xx; }
                int ox = ic.left;
                int inner = c.left + 1, nameInk = dp(76) + dp(2);          // the border line, and the name's ink (its side bearing)
                int cx = (inner + nameInk) / 2, cy = (ic.top + ic.bottom) / 2;
                if (tile) {
                    int ts = dp(40);
                    Col tc = g_dark ? (Col){ 0xF3, 0xF3, 0xF3, any ? 1.0 : 0.4 } : (Col){ 0x2B, 0x2B, 0x2B, any ? 1.0 : 0.4 };
                    fillRoundRect(cx - ts / 2, cy - ts / 2, cx - ts / 2 + ts, cy - ts / 2 + ts, dp(8), tc);
                    ox = cx - sz / 2;                                      // centred in the tile as a square
                } else if (vx1 >= vx0) ox = cx - (vx0 + vx1 + 1) / 2;
                for (int yy = 0; yy < sz; yy++)
                    for (int xx = 0; xx < sz; xx++) {
                        const BYTE* s = L->scaled + ((size_t)yy * sz + xx) * 4;
                        int dx = ox + xx, dy = cy - sz / 2 + yy;
                        if (!s[3] || dx < 0 || dy < 0 || dx >= g_sf->w || dy >= g_sf->h) continue;
                        BYTE* d = (BYTE*)g_sf->bits + ((size_t)dy * g_sf->w + dx) * 4;
                        double ia = 1.0 - s[3] / 255.0 * (any ? 1.0 : 0.4);
                        double k = any ? 1.0 : 0.4;
                        for (int ch = 0; ch < 4; ch++) d[ch] = (BYTE)min(255.0, s[ch] * k + d[ch] * ia);
                    }
                drewLogo = TRUE;
            }
            LeaveCriticalSection(&g_lookLock);
        }
        // just came up (net.c, GRACE_MS): say what it's still waiting for instead of "none"
        if (a->on && a->pOn) {
            if (a->linking) { wcscpy(pubs, L"Connecting: waiting for a network link…"); val4[0] = val6[0] = 0; pubs6[0] = 0; }
            else if (!a->ip4[0] && !a->ip6[0]) { wcscpy(pubs, L"Getting an address from the router…"); val4[0] = val6[0] = 0; pubs6[0] = 0; }
            else if (a->wait6 && a->ip4[0]) { wcscpy(pubs6, L"IPv6: getting an address from the router…"); val6[0] = 0; }
            else if (a->wait4 && a->ip6[0]) { wcscpy(pubs6, L"IPv4: getting an address from the router…"); val6[0] = 0; }
        }
        if (!drewLogo)
            drawText(&g_fIcon, a->ifType == IF_TYPE_IEEE80211 ? L"\xE701" : L"\xE839", ic, any ? textRGB() : disabledRGB(),
                     DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // the provider (or the adapter's name until it's known), then what Windows uses it for
        const wchar_t* head = isp[0] ? isp : a->name;
        int nx = dp(76), right = g_rc[rowId(i, R_ONOFF)].left - dp(8);
        int nw = min(textWidth(&g_fTitle, head), right - nx);
        RECT nm = { nx, c.top + dp(12), nx + nw + dp(2), c.top + dp(34) };
        drawText(&g_fTitle, head, nm, off ? mutedRGB() : textRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        RECT pr = { nx, c.top + dp(36), right, c.top + dp(57) };
        drawAddr(&g_fBody, pubs, val4, pr, off ? mutedRGB() : textRGB());
        RECT pr6 = { nx, c.top + dp(58), g_rc[rowId(i, R_IPSET)].left - dp(8), c.top + dp(79) };
        drawAddr(&g_fBody, pubs6, val6, pr6, (off || !val6[0]) ? mutedRGB() : textRGB());
        wchar_t badge[64] = L"";
        if (a->use4 && a->use6) wcscpy(badge, L"In use for IPv4 and IPv6");
        else if (a->use4) wcscpy(badge, L"In use for IPv4");
        else if (a->use6) wcscpy(badge, L"In use for IPv6");
        if (badge[0]) {
            RECT bd = { nm.right + dp(10), nm.top, right, nm.bottom };
            drawText(&g_fCaption, badge, bd, accentRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }
        wchar_t line[300], sp[32];
        speedText(a->speed, sp, 32);
        // the LAN address sits at the right edge; on the left, a long adapter name gets shortened, never the speed
        wchar_t tail[120], desc[160], lan[80] = L"";
        swprintf(tail, 120, L"%s%s", sp[0] ? L"  ·  " : L"", sp);
        if (a->ip4[0]) swprintf(lan, 80, L"IPv4: %s", a->ip4);
        int lanW = lan[0] ? textWidth(&g_fCaption, lan) : 0;
        // the short device name, then its chipset (PE Network Manager's chipset.c); the chipset goes first when
        // there isn't room, then the name is shortened
        wchar_t chip[128];
        lstrcpynW(desc, a->shortName[0] ? a->shortName : a->desc, 160);
        lstrcpynW(chip, a->chipset, 128);
        // "Marvell AQtion 10Gbit  ·  Marvell AQtion AQC113": when the chipset already names the maker or brand,
        // the device name says it twice; keep only the chipset (the more exact of the two)
        if (chip[0] && sameMaker(desc, chip) && wcscmp(chip, L"Intel CNVi")) { lstrcpynW(desc, chip, 160); chip[0] = 0; }
        int avail = (c.right - dp(16)) - nx - (lanW ? lanW + dp(16) : 0);
        for (;;) {
            swprintf(line, 300, L"%s  ·  %s%s%s%s", a->name, desc, chip[0] ? L"  ·  " : L"", chip, tail);
            size_t dl0 = wcslen(desc);
            if (textWidth(&g_fCaption, line) <= avail) break;
            if (chip[0]) { chip[0] = 0; continue; }
            if (dl0 < 4) break;
            desc[dl0 - (desc[dl0 - 1] == L'…' ? 2 : 1)] = 0;       // drop a character (keeping the "…")
            size_t d1 = wcslen(desc);
            while (d1 && desc[d1 - 1] == L' ') desc[--d1] = 0;
            desc[d1] = L'…'; desc[d1 + 1] = 0;
        }
        RECT dl = { nx, c.top + dp(81), c.right - dp(16), c.top + dp(99) };
        RECT dlL = dl;
        if (lanW) dlL.right -= lanW + dp(16);
        drawText(&g_fCaption, line, dlL, mutedRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (lan[0]) {
            drawText(&g_fCaption, lan, dl, mutedRGB(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);   // the LAN address: never blurred
            copySpot(a->ip4, dl.right - textWidth(&g_fCaption, a->ip4), dl.right, dl, mutedRGB());
        }

        // one line per protocol: on or off, its metric, Auto, Primary for that protocol alone, its cost
        for (int f = 0; f < 2; f++) {
            int o = f * R_STRIDE;
            BOOL pb = f ? a->pBind6 : a->pBind4, b = f ? a->bind6 : a->bind4, live = protoLive(a, f);
            drawChip(rowId(i, R_V4 + o), f ? L"IPv6" : L"IPv4", !off && pb, pb != b);
            RECT mr = g_rc[rowId(i, R_MINUS4 + o)];
            RECT ml = { dp(146), mr.top, mr.left - dp(6), mr.bottom };
            drawText(&g_fCaption, L"Metric", ml, live ? mutedRGB() : disabledRGB(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            drawGlyphButton(rowId(i, R_MINUS4 + o), L"\xE738");
            drawGlyphButton(rowId(i, R_PLUS4 + o), L"\xE710");
            wchar_t mv[32];
            BOOL ch = live && metricChangedF(a, f);
            if (!live) wcscpy(mv, L"–");
            else if (a->pAuto[f]) swprintf(mv, 32, L"%lu", curMetric(a, f));   // Windows' own value while it's automatic
            else swprintf(mv, 32, L"%lu", a->pMetric[f]);
            RECT mvr = { mr.right, mr.top, g_rc[rowId(i, R_PLUS4 + o)].left, mr.bottom };
            drawText(ch ? &g_fStrong : &g_fBody, mv, mvr, live ? (ch ? accentRGB() : textRGB()) : disabledRGB(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            drawChip(rowId(i, R_AUTO4 + o), L"Auto", live && a->pAuto[f], FALSE);
            drawButtonEx(rowId(i, R_PRI4 + o), L"Primary", FALSE, FALSE, TRUE);
            // the default route's cost, which is what Windows really compares, and whether it wins
            wchar_t cs[64];
            ULONG cost = costOf(a, f);
            BOOL use = f ? a->use6 : a->use4;
            if (off) wcscpy(cs, f ? L"" : (a->on ? L"Adapter switching off" : L"Adapter off"));
            else if (!pb) wcscpy(cs, b ? L"Switching off" : L"Off");
            else if (cost == ~0UL) wcscpy(cs, L"No route");
            else swprintf(cs, 64, L"Cost: %lu", cost);
            RECT cr = { g_rc[rowId(i, R_PRI4 + o)].right + dp(8), mr.top, c.right - dp(16), mr.bottom };
            if (use && !off && pb) {                                     // "In use" in the accent, the cost after it
                int cw = textWidth(&g_fCaption, cs);
                RECT ur = { cr.left, cr.top, cr.right - cw - dp(8), cr.bottom };
                drawText(&g_fCaption, L"In use", ur, accentRGB(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            }
            drawText(&g_fCaption, cs, cr, mutedRGB(), DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        drawButtonEx(rowId(i, R_PRIMARY), L"Make primary", FALSE, FALSE, TRUE);
        drawButton(rowId(i, R_IPSET), L"IP settings", FALSE, FALSE);
        drawToggle(rowId(i, R_ONOFF), a->pOn, a->pOn != a->on);
    }

    // Prefer IPv4 over IPv6
    RECT p = g_rc[W_PREFER];
    BOOL en = enabled(W_PREFER);
    double hv = anim(W_PREFER, en && g_hot == W_PREFER);
    RECT box = { p.left + dp(4), (p.top + p.bottom) / 2 - dp(10), p.left + dp(24), (p.top + p.bottom) / 2 + dp(10) };
    if (g_pPrefer4) {
        fillRoundRect(box.left, box.top, box.right, box.bottom, dp(4), colOf(accentRGB(), 1.0 - 0.1 * hv));
        drawText(&g_fGlyph, L"\xE73E", box, onAccentRGB(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        fillRoundRect(box.left, box.top, box.right, box.bottom, dp(4), lerpCol(ctlFill(), ctlHover(), hv));
        strokeRoundRect(box.left, box.top, box.right, box.bottom, dp(4), 1, g_dark ? mkc(255, 255, 255, 0.5442) : mkc(0, 0, 0, 0.4458));
    }
    wchar_t pl[200];
    swprintf(pl, 200, L"Prefer IPv4 over IPv6%s", g_pPrefer4 != g_prefer4 ? L"  (after a restart)" : g_prefer4 ? L"  (on)" : L"");
    RECT pt = { box.right + dp(10), p.top, p.right, p.bottom };
    drawText(&g_fBody, pl, pt, textRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // status, then the buttons
    RECT s = { dp(22), p.bottom + dp(4), dp(CW - 22), g_rc[W_APPLY].top - dp(4) };
    // hovering one of the small buttons in the top card says what it does
    const wchar_t* hint = NULL;
    if (g_hot == W_BLUR) hint = g_blurIps ? L"Show the public IP addresses again." : L"Blur the public IP addresses, for screenshots.";
    else if (g_hot == W_THEME) hint = g_dark ? L"Switch to the light theme." : L"Switch to the dark theme.";
#ifndef NO_UPDATES
    else if (g_hot == W_UPDATE && g_upd != UPD_CHECKING && g_upd != UPD_DOWNLOADING)
        hint = g_upd == UPD_AVAILABLE ? L"Download and install the new version. The app restarts by itself."
                                      : L"Check GitHub for a newer version of Adapter Priority.";
#endif
    drawText(&g_fCaption, hint ? hint : g_status, s, !hint && g_statusErr ? (g_dark ? RGB(255, 153, 164) : RGB(196, 43, 28)) : mutedRGB(),
             DT_LEFT | DT_WORDBREAK | DT_END_ELLIPSIS);
    drawButton(W_RESTORE, L"Restore original", FALSE, FALSE);
    drawButton(W_ALLAUTO, L"Automatic for all", FALSE, FALSE);
    drawButton(W_APPLY, g_busy ? L"Applying…" : L"Apply", TRUE, TRUE);
    // the version, small and muted, in the free space left of the buttons
    RECT vr = { dp(22), g_rc[W_RESTORE].top, g_rc[W_RESTORE].left - dp(8), g_rc[W_RESTORE].bottom };
    drawText(&g_fCaption, APP_VERSION, vr, mutedRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    if (g_needFrame) SetTimer(g_hwnd, TIMER_ANIM, 16, NULL);
    else KillTimer(g_hwnd, TIMER_ANIM);
}

// ---------- actions ----------
static void fitWindow(void);
static void applyDwmTheme(HWND h);

static BOOL g_scanPaused;                           // a scan was skipped while the window was minimized
static void rescan(void) {
    int was = g_nad, wasCards = nCards();
    scanAdapters();
    if (g_nad != was || nCards() != wasCards) layout();
    // every scan, not only when the counts change: an adapter being switched on is briefly up without an address
    // (so not listed) and the window could keep a size from that moment
    fitWindow();
    if (!g_busy && !g_statusErr && !g_statusKeep) defaultStatus();
    redraw();
}

static DWORD WINAPI waitThread(LPVOID p) {
    HANDLE proc = (HANDLE)p;
    WaitForSingleObject(proc, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(proc, &code);
    CloseHandle(proc);
    PostMessageW(g_hwnd, WM_APP_DONE, code, 0);
    return 0;
}

static BOOL g_preferChanged;

static void onApply(void) {
    if (!enabled(W_APPLY)) return;
    wchar_t exe[MAX_PATH], args[2400];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    buildApplyArgs(args, 2400);
    g_preferChanged = g_pPrefer4 != g_prefer4;
    SHELLEXECUTEINFOW se = { sizeof se };
    se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    se.hwnd = g_hwnd;
    se.lpVerb = L"runas";
    se.lpFile = exe;
    se.lpParameters = args;
    se.nShow = SW_HIDE;
    g_busy = TRUE;
    g_statusErr = FALSE;
    wcscpy(g_status, L"Waiting for permission…");
    redraw();
    UpdateWindow(g_hwnd);
    if (!ShellExecuteExW(&se) || !se.hProcess) {
        g_busy = FALSE;
        if (GetLastError() == ERROR_CANCELLED) defaultStatus();
        else { g_statusErr = TRUE; wcscpy(g_status, L"Couldn't get administrator rights. Nothing was changed."); }
        redraw();
        return;
    }
    wcscpy(g_status, L"Applying…");
    redraw();
    HANDLE t = CreateThread(NULL, 0, waitThread, se.hProcess, 0, NULL);
    if (t) CloseHandle(t);
}

static void onDone(DWORD code) {
    g_busy = FALSE;
    Sleep(700);                                     // Windows needs a moment to move its routes
    for (int i = 0; i < g_nad; i++) resetPending(&g_ad[i]);   // what was asked is now what's there: take it from Windows
    g_pPrefer4 = g_prefer4;
    scanAdapters();
    layout();
    fitWindow();
    g_statusErr = code != 0;
    if (code) {
        wchar_t msg[200] = L"";
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, msg, 200, NULL);
        for (wchar_t* c = msg; *c; c++) if (*c == L'\r' || *c == L'\n') *c = L' ';
        swprintf(g_status, 400, L"Some changes didn't go through (error %lu: %s). The list shows what Windows has now.", code, msg);
    } else {
        const Adapter* u4 = inUse(FALSE), *u6 = inUse(TRUE);
        swprintf(g_status, 400, L"Done. New connections now go through %s for IPv4 and %s for IPv6.%s",
                 u4 ? u4->name : L"no adapter", u6 ? u6->name : L"no adapter",
                 g_preferChanged ? L" Restart Windows for the IPv4 preference to take effect." : L" Restart an app if it keeps its old connections.");
    }
    ShowWindow(g_hwnd, SW_MINIMIZE);               // back in front after the UAC prompt
    ShowWindow(g_hwnd, SW_RESTORE);
    SetForegroundWindow(g_hwnd);
    redraw();
}

#include "ipdlg.c"                                  // the IP settings window

static void clicked(int id) {
    BOOL shift = GetKeyState(VK_SHIFT) < 0;
    if (id >= W_ROW0 && (id - W_ROW0) % R_N == R_IPSET) { ipOpen((id - W_ROW0) / R_N); return; }
    g_statusKeep = FALSE;                                     // any press: the status line follows what's done now
    if (id == W_APPLY) { onApply(); return; }
    if (id == W_BLUR) { g_blurIps = !g_blurIps; writePref(L"BlurIPs", g_blurIps); redraw(); return; }
#ifndef NO_UPDATES
    if (id == W_UPDATE) { updClicked(); redraw(); return; }
#endif
    if (id == W_THEME) {
        // flip dark/light; landing back on Windows' own theme means "follow Windows" again
        g_dark = !g_dark;
        g_themePref = g_dark == readDarkTheme() ? 0 : (g_dark ? 1 : 2);
        g_forceTheme = g_themePref != 0;
        writePref(L"Theme", (DWORD)g_themePref);
        applyDwmTheme(g_hwnd);
        redraw();
        return;
    }
    if (id == W_RESTORE) {
        restoreOriginal();
        if (g_themePref || g_blurIps) {                         // the two small buttons back to their defaults
            g_themePref = 0; g_forceTheme = FALSE; g_blurIps = FALSE;
            writePref(L"Theme", 0); writePref(L"BlurIPs", 0);
            g_dark = readDarkTheme();
            applyDwmTheme(g_hwnd);
        }
        g_statusErr = FALSE;
        defaultStatus();
        if (anyPending())
            swprintf(g_status, 400, L"The settings from the app's first launch%s%s are loaded. Press Apply to restore them.",
                     g_origWhen[0] ? L" on " : L"", g_origWhen);
        redraw();
        return;
    }
    if (id == W_PREFER) g_pPrefer4 = !g_pPrefer4;
    else if (id == W_ALLAUTO) { for (int i = 0; i < g_nad; i++) g_ad[i].pAuto[0] = g_ad[i].pAuto[1] = TRUE; }
    else if (id >= W_ROW0) {
        int i = (id - W_ROW0) / R_N, part = (id - W_ROW0) % R_N;
        Adapter* a = &g_ad[i];
        ULONG step = shift ? 10 : 1;
        if (part == R_PRIMARY) makePrimary(i);
        else if (part == R_ONOFF) a->pOn = !a->pOn;
        else if (part == R_V4) a->pBind4 = !a->pBind4;
        else if (part == R_V6) a->pBind6 = !a->pBind6;
        else {
            int f = part >= R_V6 ? 1 : 0, p = part - f * R_STRIDE;
            switch (p) {
            case R_MINUS4:
            case R_PLUS4:
                if (a->pAuto[f]) { a->pAuto[f] = FALSE; a->pMetric[f] = curMetric(a, f); }   // start from the automatic value
                if (p == R_MINUS4) a->pMetric[f] = a->pMetric[f] > step ? a->pMetric[f] - step : 1;
                else a->pMetric[f] = min(a->pMetric[f] + step, 9999UL);
                break;
            case R_AUTO4:
                a->pAuto[f] = !a->pAuto[f];
                if (!a->pAuto[f] && !a->pMetric[f]) a->pMetric[f] = curMetric(a, f);
                break;
            case R_PRI4: makePrimaryF(i, f); break;
            }
        }
    }
    g_statusErr = FALSE;
    defaultStatus();
    if (leavesNothing()) { g_statusErr = TRUE; wcscpy(g_status, L"At least one adapter must keep IPv4 or IPv6, or this PC has no network at all."); }
    redraw();
}

// ---------- window ----------
typedef HRESULT (WINAPI *PFN_DwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
typedef HRESULT (WINAPI *PFN_DwmExtendFrameIntoClientArea)(HWND, const MARGINS*);
static PFN_DwmSetWindowAttribute pDwmSetWindowAttribute;
static PFN_DwmExtendFrameIntoClientArea pDwmExtendFrame;

static void chooseLook(void) {
    HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (dwm) {
        pDwmSetWindowAttribute = (PFN_DwmSetWindowAttribute)(void*)GetProcAddress(dwm, "DwmSetWindowAttribute");
        pDwmExtendFrame = (PFN_DwmExtendFrameIntoClientArea)(void*)GetProcAddress(dwm, "DwmExtendFrameIntoClientArea");
    }
    g_dwmOn = pDwmSetWindowAttribute != NULL;
    g_gdiText = !textInit();
    typedef LONG (WINAPI *PFN_RtlGetVersion)(OSVERSIONINFOW*);
    PFN_RtlGetVersion rgv = (PFN_RtlGetVersion)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW v = { sizeof v };
    if (rgv) rgv(&v);
    g_mica = g_dwmOn && !g_gdiText && v.dwBuildNumber >= 22000;
}

static void applyDwmTheme(HWND h) {
    if (!pDwmSetWindowAttribute) return;
    BOOL dark = g_dark;
    if (FAILED(pDwmSetWindowAttribute(h, 20, &dark, sizeof dark))) pDwmSetWindowAttribute(h, 19, &dark, sizeof dark);
    if (!g_mica) return;
    int backdrop = 2;
    pDwmSetWindowAttribute(h, 38, &backdrop, sizeof backdrop);
    MARGINS m = { -1, -1, -1, -1 };
    if (pDwmExtendFrame) pDwmExtendFrame(h, &m);
}

#define WSTYLE (WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX)

// Sizes the window to its content. A minimized window is left alone (its restored size can't be set this way)
// and fitted again when it's restored.
static void fitWindow(void) {
    if (!g_hwnd || IsIconic(g_hwnd)) return;
    RECT cr;
    if (GetClientRect(g_hwnd, &cr) && cr.right == dp(CW) && cr.bottom == dp(clientH())) return;   // already right
    RECT r = { 0, 0, dp(CW), dp(clientH()) };
    typedef BOOL (WINAPI *PFN_Adjust)(LPRECT, DWORD, BOOL, DWORD, UINT);
    PFN_Adjust adj = (PFN_Adjust)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
    if (adj) adj(&r, WSTYLE, FALSE, 0, g_dpi); else AdjustWindowRectEx(&r, WSTYLE, FALSE, 0);
    SetWindowPos(g_hwnd, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static LRESULT CALLBACK wndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_hwnd = h;
        g_dpi = (int)GetDpiForWindow(h);
        allFonts();
        layout();
        fitWindow();
        applyDwmTheme(h);
        SetTimer(h, TIMER_SCAN, 5000, NULL);
        g_notify = h;
#ifndef NO_UPDATES
        updStartTimers(h);
#endif
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        renderMain();
        BitBlt(dc, 0, 0, g_main.w, g_main.h, g_main.dc, 0, 0, SRCCOPY);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ACTIVATE:
        g_active = LOWORD(wp) != WA_INACTIVE;
        if (g_active && !g_busy) rescan();
        redraw();
        break;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        allFonts();
        layout();
        const RECT* r = (const RECT*)lp;
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        fitWindow();
        redraw();
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (lp && !wcscmp((const wchar_t*)lp, L"ImmersiveColorSet")) {
            if (!g_forceTheme) g_dark = readDarkTheme();
            readAccent();
            applyDwmTheme(h);
            redraw();
        }
        return 0;
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        readAccent();
        redraw();
        return 0;
    case WM_SIZE:
        if (wp == SIZE_RESTORED && g_scanPaused) {      // nothing was read while minimized: catch up at once
            g_scanPaused = FALSE;
            if (!g_busy) rescan();
        }
        if (wp == SIZE_RESTORED) fitWindow();          // the list may have changed while it was minimized
        break;
    case WM_TIMER:
        // every 5 s (this also reads Wi-Fi's current speed); skipped while minimized, where nobody sees it
        if (wp == TIMER_SCAN) { if (IsIconic(h)) g_scanPaused = TRUE; else if (!g_busy) rescan(); }
        else if (wp == TIMER_ANIM) redraw();
#ifndef NO_UPDATES
        else if (wp == TIMER_UPD_SOON) { KillTimer(h, TIMER_UPD_SOON); updAuto(); }
        else if (wp == TIMER_UPD) updAuto();
#endif
        else if (wp == TIMER_COPIED) {                   // the "Copied" notice goes back to the usual line
            KillTimer(h, TIMER_COPIED);
            if (!g_busy) defaultStatus();
            redraw();
        }
        return 0;
    case WM_MOUSEMOVE: {
        int id = hitTest((short)LOWORD(lp), (short)HIWORD(lp));
        int cp = id == W_NONE ? copyAt((short)LOWORD(lp), (short)HIWORD(lp)) : -1;
        if (id != g_hot || cp != g_hotCopy) { g_hot = id; g_hotCopy = cp; redraw(); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_hot != W_NONE || g_hotCopy >= 0) { g_hot = W_NONE; g_hotCopy = -1; redraw(); }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_hotCopy >= 0) { SetCursor(LoadCursorW(NULL, IDC_HAND)); return TRUE; }
        break;
    case WM_LBUTTONDOWN:
        g_press = hitTest((short)LOWORD(lp), (short)HIWORD(lp));
        g_pressCopy = g_press ? -1 : copyAt((short)LOWORD(lp), (short)HIWORD(lp));
        if (g_press || g_pressCopy >= 0) SetCapture(h);
        redraw();
        return 0;
    case WM_LBUTTONUP: {
        int id = hitTest((short)LOWORD(lp), (short)HIWORD(lp)), was = g_press;
        int cp = copyAt((short)LOWORD(lp), (short)HIWORD(lp)), wasCopy = g_pressCopy;
        g_press = W_NONE; g_pressCopy = -1;
        if (GetCapture() == h) ReleaseCapture();
        redraw();
        if (was && id == was) clicked(id);
        else if (!was && wasCopy >= 0 && cp == wasCopy) copyClicked(cp);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g_press) { g_press = W_NONE; redraw(); }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { PostMessageW(h, WM_CLOSE, 0, 0); return 0; }
        if (wp == VK_F5) { rescan(); return 0; }
        break;
    case WM_APP_LOOK:
        redraw();
        return 0;
    case WM_APP_DONE:
        onDone((DWORD)wp);
        return 0;
#ifndef NO_UPDATES
    case WM_APP_UPD:                                     // the update check or download is done
        updDone(h);
        redraw();
        return 0;
#endif
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------- PNG (stored deflate, for --snap) ----------
static unsigned long crcTable[256];
static unsigned long crc32buf(unsigned long c, const BYTE* b, size_t n) {
    if (!crcTable[1]) for (unsigned i = 0; i < 256; i++) { unsigned long k = i; for (int j = 0; j < 8; j++) k = k & 1 ? 0xEDB88320UL ^ (k >> 1) : k >> 1; crcTable[i] = k; }
    c ^= 0xFFFFFFFFUL;
    for (size_t i = 0; i < n; i++) c = crcTable[(c ^ b[i]) & 255] ^ (c >> 8);
    return c ^ 0xFFFFFFFFUL;
}
static void be32(BYTE* p, unsigned long v) { p[0] = (BYTE)(v >> 24); p[1] = (BYTE)(v >> 16); p[2] = (BYTE)(v >> 8); p[3] = (BYTE)v; }
static void pngChunk(FILE* f, const char* type, const BYTE* data, unsigned long n) {
    BYTE hd[8]; be32(hd, n); memcpy(hd + 4, type, 4);
    fwrite(hd, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    unsigned long c = crc32buf(0, (const BYTE*)type, 4);
    c = crc32buf(c, data, n);
    BYTE t[4]; be32(t, c); fwrite(t, 1, 4, f);
}
static BOOL writePng(const wchar_t* path, const BYTE* bgra, int w, int h) {
    size_t raw = (size_t)(w * 3 + 1) * h;
    BYTE* r = (BYTE*)malloc(raw);
    for (int y = 0; y < h; y++) {
        BYTE* d = r + (size_t)y * (w * 3 + 1);
        *d++ = 0;
        for (int x = 0; x < w; x++) { const BYTE* s = bgra + ((size_t)y * w + x) * 4; *d++ = s[2]; *d++ = s[1]; *d++ = s[0]; }
    }
    size_t blocks = (raw + 65534) / 65535;
    BYTE* z = (BYTE*)malloc(2 + raw + blocks * 5 + 4);
    size_t o = 0;
    z[o++] = 0x78; z[o++] = 0x01;
    unsigned long a = 1, b = 0;
    for (size_t i = 0; i < raw; i += 65535) {
        size_t n = raw - i < 65535 ? raw - i : 65535;
        z[o++] = (i + n >= raw) ? 1 : 0;
        z[o++] = (BYTE)n; z[o++] = (BYTE)(n >> 8); z[o++] = (BYTE)~n; z[o++] = (BYTE)(~n >> 8);
        memcpy(z + o, r + i, n); o += n;
        for (size_t k = 0; k < n; k++) { a = (a + r[i + k]) % 65521; b = (b + a) % 65521; }
    }
    be32(z + o, (b << 16) | a); o += 4;
    FILE* f = _wfopen(path, L"wb");
    if (!f) { free(r); free(z); return FALSE; }
    static const BYTE sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    fwrite(sig, 1, 8, f);
    BYTE ihdr[13]; be32(ihdr, w); be32(ihdr + 4, h); ihdr[8] = 8; ihdr[9] = 2; ihdr[10] = ihdr[11] = ihdr[12] = 0;
    pngChunk(f, "IHDR", ihdr, 13);
    pngChunk(f, "IDAT", z, (unsigned long)o);
    pngChunk(f, "IEND", NULL, 0);
    fclose(f);
    free(r); free(z);
    return TRUE;
}

static void snapAll(const wchar_t* dir, const wchar_t* suffix) {
    for (int theme = 0; theme < 2; theme++) {
        g_dark = theme == 0;
        renderMain();
        int w = g_main.w, h = g_main.h;
        BYTE* out = (BYTE*)malloc((size_t)w * h * 4);
        COLORREF base = baseRGB();
        int bc[3] = { GetBValue(base), GetGValue(base), GetRValue(base) };
        for (int i = 0; i < w * h; i++) {
            const BYTE* s = (const BYTE*)g_main.bits + i * 4;
            for (int k = 0; k < 3; k++) out[i * 4 + k] = (BYTE)min(255, s[k] + bc[k] * (255 - s[3]) / 255);
        }
        wchar_t path[MAX_PATH];
        swprintf(path, MAX_PATH, L"%s\\%s%s.png", dir, g_dark ? L"dark" : L"light", suffix);
        writePng(path, out, w, h);
        free(out);
    }
}

static void snapDlg(const wchar_t* dir, const wchar_t* suffix) {
    BOOL dark = g_dark;
    for (int theme = 0; theme < 2; theme++) {
        g_dark = theme == 0;
        for (int k = 0; k < 15; k++) { dRender(); Sleep(16); }   // hover and focus fades finished
        int w = D.sf.w, hh = D.sf.h;
        BYTE* out = (BYTE*)malloc((size_t)w * hh * 4);
        COLORREF base = baseRGB();
        int bc[3] = { GetBValue(base), GetGValue(base), GetRValue(base) };
        for (int i = 0; i < w * hh; i++) {
            const BYTE* s = (const BYTE*)D.sf.bits + i * 4;
            for (int k = 0; k < 3; k++) out[i * 4 + k] = (BYTE)min(255, s[k] + bc[k] * (255 - s[3]) / 255);
        }
        wchar_t path[MAX_PATH];
        swprintf(path, MAX_PATH, L"%s\\%s%s.png", dir, g_dark ? L"dark" : L"light", suffix);
        writePng(path, out, w, hh);
        free(out);
    }
    g_dark = dark;
}

// ---------- start ----------
static const wchar_t* argVal(int argc, wchar_t** argv, const wchar_t* name) {
    size_t n = wcslen(name);
    for (int i = 1; i < argc; i++) if (!_wcsnicmp(argv[i], name, n) && argv[i][n] == L'=') return argv[i] + n + 1;
    return NULL;
}
static BOOL argFlag(int argc, wchar_t** argv, const wchar_t* name) {
    for (int i = 1; i < argc; i++) if (!_wcsicmp(argv[i], name)) return TRUE;
    return FALSE;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR cmd, int show) {
    (void)prev; (void)cmd;
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    InitializeCriticalSection(&g_lookLock);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    const wchar_t* v;
    if ((v = argVal(argc, argv, L"--apply"))) return applyMain(v, argVal(argc, argv, L"--prefer4"));
    if ((v = argVal(argc, argv, L"--ipset")))
        return ipsetMain(v, argVal(argc, argv, L"--v4"), argVal(argc, argv, L"--v6"), argVal(argc, argv, L"--dns"),
                         argVal(argc, argv, L"--enc"), argVal(argc, argv, L"--tmpl"));
    if (argFlag(argc, argv, L"--list")) {
        if (AttachConsole(ATTACH_PARENT_PROCESS)) { freopen("CONOUT$", "w", stdout); }
        scanAdapters();
        wprintf(L"Prefer IPv4 over IPv6: %s\n", g_prefer4 ? L"on" : L"off");
        for (int i = 0; i < g_nad; i++) {
            const Adapter* a = &g_ad[i];
            if (!a->on) { wprintf(L"%d. %s = %s (%s) idx %lu  switched OFF\n", i + 1, a->name, a->alias, a->desc, a->idx4); continue; }
            wprintf(L"%s = %s, LUID index %lu, %s  ·  %s\n", a->name, a->alias, (ULONG)a->luid.Info.NetLuidIndex, a->shortName, a->chipset);
            wprintf(L"%d. %s (%s) idx %lu  IPv4 %s metric %lu%s route %lu%s  IPv6 %s metric %lu%s route %lu%s%s%s\n", i + 1, a->alias, a->desc, a->idx4,
                    a->bind4 ? L"on" : L"off", a->m4, a->auto4 ? L" auto" : L"", a->r4, a->gw4 ? L"" : L"(none)",
                    a->bind6 ? L"on" : L"off", a->m6, a->auto6 ? L" auto" : L"", a->r6, a->gw6 ? L"" : L"(none)",
                    a->use4 ? L"  <- IPv4 in use" : L"", a->use6 ? L"  <- IPv6 in use" : L"");
        }
        fflush(stdout);
        return 0;
    }

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    chooseLook();
    g_dark = readDarkTheme();
    g_themePref = (int)readPref(L"Theme");                // the theme button's choice, if any
    if (g_themePref == 1 || g_themePref == 2) { g_dark = g_themePref == 1; g_forceTheme = TRUE; }
    g_blurIps = readPref(L"BlurIPs") != 0;
    if (argVal(argc, argv, L"--snap")) g_blurIps = FALSE;  // snapshots show the addresses (and a -blur one)
    if (argFlag(argc, argv, L"--dark")) { g_dark = TRUE; g_forceTheme = TRUE; }
    if (argFlag(argc, argv, L"--light")) { g_dark = FALSE; g_forceTheme = TRUE; }
    readAccent();
    scanAdapters();
    if (!argVal(argc, argv, L"--snap")) loadOrSaveOriginal();   // first launch: record the original settings
    defaultStatus();
#ifndef NO_UPDATES
    updAtStart(argFlag(argc, argv, L"--updated"));       // remove the replaced exe; after an update, say so
    if (argFlag(argc, argv, L"--updated")) { wcscpy(g_status, g_updMsg); g_statusKeep = TRUE; }
#endif

    WNDCLASSEXW wc = { sizeof wc };
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"AdapterPriority";
    RegisterClassExW(&wc);

    RECT work;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    HWND h = CreateWindowExW(0, wc.lpszClassName, APP_NAME, WSTYLE, work.left + 40, work.top + 40, 400, 300, NULL, NULL, inst, NULL);
    if (!h) return 1;
    RECT r;
    GetWindowRect(h, &r);
    SetWindowPos(h, NULL, (work.left + work.right - (r.right - r.left)) / 2, (work.top + work.bottom - (r.bottom - r.top)) / 2, 0, 0,
                 SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if ((v = argVal(argc, argv, L"--snap"))) {
        for (int i = 0; i < g_nad; i++) lookFor(g_ad[i].alias, g_ad[i].ip4, g_ad[i].ip6);
        for (int w = 0; w < 200; w++) {               // up to 20 s for the providers
            BOOL busy = FALSE;
            EnterCriticalSection(&g_lookLock);
            for (int i = 0; i < g_nlook; i++) if (g_look[i].state <= 1) busy = TRUE;
            LeaveCriticalSection(&g_lookLock);
            if (!busy) break;
            Sleep(100);
        }
        const wchar_t* dv = argVal(argc, argv, L"--dpi");  // e.g. --dpi=96 (100%) or --dpi=192 (200%)
        if (dv && _wtoi(dv) >= 48) { g_dpi = _wtoi(dv); g_snapDpi = TRUE; allFonts(); layout(); }
        snapAll(v, L"");
        // a preview of pending changes too: the second adapter made primary for IPv6 only, nothing applied
        if (nCards() > 1) {
            makePrimaryF(nCards() - 1, 1);
            defaultStatus();
            snapAll(v, L"-pending");
            // and one with the last adapter switched off (nothing applied)
            for (int i = 0; i < g_nad; i++) resetPending(&g_ad[i]);
            g_ad[nCards() - 1].pOn = FALSE;
            defaultStatus();
            snapAll(v, L"-off");
            // the mouse over the second adapter's Make primary (hover look, fully faded in)
            g_ad[nCards() - 1].pOn = g_ad[nCards() - 1].on;
            defaultStatus();
            g_hot = rowId(nCards() - 1, R_PRIMARY);
            for (int k = 0; k < 15; k++) { renderMain(); Sleep(16); }
            snapAll(v, L"-hover");
            g_hot = W_NONE;
            for (int k = 0; k < 15; k++) { renderMain(); Sleep(16); }
            g_blurIps = TRUE;
            snapAll(v, L"-blur");
            g_blurIps = FALSE;
            g_hot = W_NONE;
        }
        // the IP settings window of the first adapter: as it opens, all Manual and Custom, then a provider encrypted
        if (nCards()) {
            ipOpen(0);
            if (D.hwnd) {
                snapDlg(v, L"-ip");
                D.man4 = D.man6 = TRUE; D.dns = D_DNSCUSTOM; D.focus = F_DNS1; D.caretOn = TRUE;
                dLayout(); dFit();
                snapDlg(v, L"-ip-manual");
                D.man4 = D.man6 = FALSE; D.dns = 1; D.enc = 1; D.focus = -1;
                dLayout(); dFit();
                snapDlg(v, L"-ip-provider");
                dClose(FALSE);
            }
        }
        DestroyWindow(h);
        return 0;
    }
    ShowWindow(h, show);
    UpdateWindow(h);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
