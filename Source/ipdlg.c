// The IP settings window, opened from a card's "IP settings" button: a Windows 11 dialog drawn like the main
// window, with Automatic / Manual switches, text boxes of its own (caret, selection of all, paste) and
// Save / Cancel. Save starts this exe elevated with --ipset (ipset.c), so the UAC prompt is the confirmation.
// The main window is disabled while it's open.

enum {
    D_NONE = 0, D_V4AUTO, D_V4MAN, D_V6AUTO, D_V6MAN,
    D_DNS0,                                  // DNS: Automatic, the providers, Custom
    D_ENC0 = D_DNS0 + 2 + N_PROV,            // encryption: Off, Encrypted only, Fallback allowed
    D_CANCEL = D_ENC0 + 3, D_SAVE,
    D_F0                                     // the text boxes
};
enum { F_IP4, F_MASK4, F_GW4, F_IP6, F_LEN6, F_GW6, F_DNS1, F_DNS2, F_DNS61, F_DNS62, F_TMPL, NF };
#define D_COUNT (D_F0 + NF)
#define D_DNSCUSTOM (1 + N_PROV)
#define D_HOV 430                            // anim slots: hover 430+id, press 470+id (main uses up to ~420)
#define D_PRS 470
#define WM_APP_IPDONE (WM_APP + 5)
#define DT_ANIM 1
#define DT_CARET 2

static const wchar_t* const g_fLabel[NF] = { L"IP address", L"Subnet mask", L"Gateway", L"IP address", L"Prefix length", L"Gateway",
                                             L"Preferred DNS", L"Alternate DNS", L"Preferred IPv6 DNS", L"Alternate IPv6 DNS", L"DoH template" };
static const wchar_t* const g_fHint[NF] = { L"192.168.1.50", L"255.255.255.0", L"192.168.1.1 (optional)", L"2001:db8::50", L"64",
                                            L"fe80::1 (optional)", L"1.1.1.1", L"(optional)", L"(optional)", L"(optional)",
                                            L"https://…/dns-query (optional)" };

typedef struct { wchar_t buf[200]; int len, caret, anchor; } Field;   // selected: between anchor and caret
typedef struct { const wchar_t* label; int y; } DRow;

static struct {
    HWND hwnd;
    Surface sf;
    NET_LUID luid;
    wchar_t name[128], sub[300];
    IpConf was;
    BOOL man4, man6, win11;
    int dns, enc, wasDns;                    // dns: 0 Automatic, 1..N_PROV a provider, D_DNSCUSTOM Custom
    Field f[NF];
    int focus;                               // a text box (F_x), or -1
    int drag;                                // the text box a mouse selection is being dragged in, or -1
    RECT rc[D_COUNT];
    DRow rows[24]; int nrows;
    RECT info[4]; wchar_t infoText[4][300]; int ninfo;
    RECT note;
    int footTop, h;
    int hot, press;
    wchar_t msg[300]; BOOL msgErr;
    BOOL busy, caretOn;
} D;

static BOOL dIsField(int id) { return id >= D_F0 && id < D_F0 + NF; }
static BOOL dEnabled(int id) {
    if (D.busy) return FALSE;
    if (id == D_V4AUTO || id == D_V4MAN) return D.was.has4;
    if (id == D_V6AUTO || id == D_V6MAN) return D.was.has6;
    if (id >= D_ENC0 && id < D_ENC0 + 3) return D.dns != 0 && D.win11;
    return D.rc[id].right > D.rc[id].left;
}

// ---------- text boxes ----------
static BOOL fieldChar(int fi, wchar_t c) {
    if (fi == F_TMPL) return c > L' ' && c != L'"' && c != L'\'' && c != L',' && c != L';' && c < 0x7F;
    if (fi == F_LEN6) return iswdigit(c) || c == L'/';
    return iswxdigit(c) || c == L'.' || c == L':' || c == L'/';
}
static int fieldMax(int fi) { return fi == F_TMPL ? 199 : fi == F_LEN6 ? 4 : 45; }
static void selOf(const Field* f, int* a, int* b) { *a = min(f->caret, f->anchor); *b = max(f->caret, f->anchor); }
static void fieldSelAll(int fi) { D.f[fi].anchor = 0; D.f[fi].caret = D.f[fi].len; }
// Removes the selected text; FALSE if nothing was selected.
static BOOL fieldDelSel(Field* f) {
    int a, b;
    selOf(f, &a, &b);
    if (a == b) return FALSE;
    memmove(f->buf + a, f->buf + b, (f->len - b + 1) * sizeof(wchar_t));
    f->len -= b - a;
    f->caret = f->anchor = a;
    return TRUE;
}
// The parts of an address: a run of letters and digits between dots, colons and slashes.
static BOOL isSep(wchar_t c) { return !iswalnum(c); }
static int segLeft(const Field* f, int p) {
    while (p > 0 && isSep(f->buf[p - 1])) p--;
    while (p > 0 && !isSep(f->buf[p - 1])) p--;
    return p;
}
static int segRight(const Field* f, int p) {
    while (p < f->len && !isSep(f->buf[p])) p++;
    while (p < f->len && isSep(f->buf[p])) p++;
    return p;
}
static void fieldSet(int fi, const wchar_t* s) {
    Field* f = &D.f[fi];
    lstrcpynW(f->buf, s ? s : L"", fieldMax(fi) + 1);
    f->len = f->caret = f->anchor = (int)wcslen(f->buf);
}
static void fieldInsert(int fi, const wchar_t* s) {
    Field* f = &D.f[fi];
    fieldDelSel(f);                                              // typing replaces the selection
    for (; *s; s++) {
        if (!fieldChar(fi, *s) || f->len >= fieldMax(fi)) continue;
        memmove(f->buf + f->caret + 1, f->buf + f->caret, (f->len - f->caret + 1) * sizeof(wchar_t));
        f->buf[f->caret++] = *s;
        f->len++;
    }
    f->anchor = f->caret;
}
static void fieldPaste(int fi) {
    if (!OpenClipboard(D.hwnd)) return;
    HANDLE m = GetClipboardData(CF_UNICODETEXT);
    const wchar_t* t = m ? (const wchar_t*)GlobalLock(m) : NULL;
    if (t) {
        wchar_t s[256];
        lstrcpynW(s, t, 256);
        GlobalUnlock(m);
        trimW(s);
        fieldInsert(fi, s);
    }
    CloseClipboard();
}
// Copies the selection (all of it when nothing is selected).
static void fieldCopy(int fi) {
    const Field* f = &D.f[fi];
    int a, b;
    selOf(f, &a, &b);
    if (a == b) { a = 0; b = f->len; }
    if (a == b || !OpenClipboard(D.hwnd)) return;
    HGLOBAL m = GlobalAlloc(GMEM_MOVEABLE, (b - a + 1) * sizeof(wchar_t));
    if (m) {
        wchar_t* d = (wchar_t*)GlobalLock(m);
        memcpy(d, f->buf + a, (b - a) * sizeof(wchar_t));
        d[b - a] = 0;
        GlobalUnlock(m);
        EmptyClipboard();
        if (!SetClipboardData(CF_UNICODETEXT, m)) GlobalFree(m);
    }
    CloseClipboard();
}
// The first character shown, so the caret stays inside the box.
static int fieldStart(int fi) {
    const Field* f = &D.f[fi];
    RECT b = D.rc[D_F0 + fi];
    int room = b.right - b.left - dp(22), start = 0;
    wchar_t s[200];
    for (;;) {
        lstrcpynW(s, f->buf + start, f->caret - start + 1);
        if (start >= f->caret || textWidth(&g_fBody, s) <= room) return start;
        start++;
    }
}
static int fieldHit(int fi, int x) {
    const Field* f = &D.f[fi];
    int start = fieldStart(fi), x0 = D.rc[D_F0 + fi].left + dp(11), best = f->len, bestD = 1 << 30;
    wchar_t s[200];
    for (int k = start; k <= f->len; k++) {
        lstrcpynW(s, f->buf + start, k - start + 1);
        int d = abs(x0 + textWidth(&g_fBody, s) - x);
        if (d < bestD) { bestD = d; best = k; }
    }
    return best;
}

// ---------- layout ----------
static int dRowsVisible(int* out) {               // the text boxes shown now, in order
    int n = 0;
    if (D.man4) { out[n++] = F_IP4; out[n++] = F_MASK4; out[n++] = F_GW4; }
    if (D.man6) { out[n++] = F_IP6; out[n++] = F_LEN6; out[n++] = F_GW6; }
    if (D.dns == D_DNSCUSTOM) { out[n++] = F_DNS1; out[n++] = F_DNS2; out[n++] = F_DNS61; out[n++] = F_DNS62; out[n++] = F_TMPL; }
    return n;
}

#define DW 540
#define DPAD 24
#define DLAB 156
static void dAddInfo(int* y, const wchar_t* text, int lines) {
    if (D.ninfo >= 4) return;
    int need = 1 + textWidth(&g_fCaption, text) / max(1, dp(DW - DPAD - DPAD - DLAB) - dp(8));   // a line it wraps onto
    if (!wcschr(text, L'\n') && need > lines) lines = need;
    SetRect(&D.info[D.ninfo], dp(DPAD + DLAB), dp(*y), dp(DW - DPAD), dp(*y + 18 * lines));
    lstrcpynW(D.infoText[D.ninfo++], text, 300);
    *y += 18 * lines + 10;
}
static void dRow(const wchar_t* label, int y) { if (D.nrows < 24) { D.rows[D.nrows].label = label; D.rows[D.nrows++].y = y; } }
static void dSeg(int id0, int n, int y) {
    int x0 = DPAD + DLAB, w = (DW - DPAD - x0) / n;
    for (int k = 0; k < n; k++) SetRect(&D.rc[id0 + k], dp(x0 + k * w), dp(y), dp(k == n - 1 ? DW - DPAD : x0 + (k + 1) * w), dp(y + 32));
}
static void dField(int fi, int* y) {
    dRow(g_fLabel[fi], *y);
    SetRect(&D.rc[D_F0 + fi], dp(DPAD + DLAB), dp(*y), dp(DW - DPAD), dp(*y + 32));
    *y += 40;
}

static void dLayout(void) {
    memset(D.rc, 0, sizeof D.rc);
    D.nrows = D.ninfo = 0;
    wchar_t t[300];
    int y = DPAD + 28 + 22 + 18;
    // IPv4
    dRow(L"IPv4", y);
    dSeg(D_V4AUTO, 2, y);
    y += 42;
    if (D.man4) { dField(F_IP4, &y); dField(F_MASK4, &y); dField(F_GW4, &y); }
    else if (!D.was.has4) dAddInfo(&y, L"IPv4 is off on this adapter.", 1);
    else if (!D.was.dhcp4) dAddInfo(&y, L"The address will come from the router (DHCP) after Save.", 1);
    else {
        swprintf(t, 300, L"Now %s  ·  mask %s  ·  gateway %s", D.was.ip4[0] ? D.was.ip4 : L"none", D.was.mask4[0] ? D.was.mask4 : L"–",
                 D.was.gw4[0] ? D.was.gw4 : L"none");
        dAddInfo(&y, t, 1);
    }
    y += 6;
    // IPv6
    dRow(L"IPv6", y);
    dSeg(D_V6AUTO, 2, y);
    y += 42;
    if (D.man6) { dField(F_IP6, &y); dField(F_LEN6, &y); dField(F_GW6, &y); }
    else if (!D.was.has6) dAddInfo(&y, L"IPv6 is off on this adapter.", 1);
    else if (D.was.manual6) dAddInfo(&y, L"The typed-in address goes; the router's stay.", 1);
    else {
        swprintf(t, 300, D.was.now6[0] ? L"Now %s (from the router)" : L"No global IPv6 address from the router%s", D.was.now6);
        dAddInfo(&y, t, 1);
    }
    y += 6;
    // DNS: chips that wrap
    dRow(L"DNS servers", y);
    int x = DPAD + DLAB;
    for (int k = 0; k < 2 + N_PROV; k++) {
        const wchar_t* lb = k == 0 ? L"Automatic" : k == D_DNSCUSTOM ? L"Custom" : g_prov[k - 1].title;
        int w = (int)lround(textWidth(&g_fCaption, lb) * 96.0 / g_dpi) + 28;
        if (x + w > DW - DPAD) { x = DPAD + DLAB; y += 36; }
        SetRect(&D.rc[D_DNS0 + k], dp(x), dp(y), dp(x + w), dp(y + 28));
        x += w + 6;
    }
    y += 38;
    if (D.dns == D_DNSCUSTOM) {
        dField(F_DNS1, &y); dField(F_DNS2, &y); dField(F_DNS61, &y); dField(F_DNS62, &y);
        if (D.win11) dField(F_TMPL, &y);
    } else if (D.dns == 0) {
        swprintf(t, 300, L"From the network: %s", D.was.dnsNow[0] ? D.was.dnsNow : L"none yet");
        dAddInfo(&y, t, 2);
    } else {
        const DnsProvider* p = &g_prov[D.dns - 1];
        swprintf(t, 300, L"IPv4: %s, %s\nIPv6: %s, %s", p->v4[0], p->v4[1], p->v6[0], p->v6[1]);
        dAddInfo(&y, t, 2);
    }
    y += 6;
    // encryption
    dRow(L"Encryption", y);
    dSeg(D_ENC0, 3, y);
    y += 42;
    const wchar_t* why = !D.win11 ? L"DNS over HTTPS needs Windows 11."
        : D.dns == 0 ? L"Pick a provider or Custom to encrypt DNS."
        : D.enc == 0 ? L"DNS queries go out unencrypted."
        : D.enc == 1 ? L"DNS over HTTPS only: a server without it isn't used."
        : L"DNS over HTTPS, and plain DNS when HTTPS fails.";
    dAddInfo(&y, why, 1);
    SetRect(&D.note, dp(DPAD), dp(y), dp(DW - DPAD), dp(y + 38));
    y += 44;
    D.footTop = y;
    int bw = (DW - 2 * DPAD - 8) / 2;
    SetRect(&D.rc[D_SAVE], dp(DPAD), dp(y + 24), dp(DPAD + bw), dp(y + 56));
    SetRect(&D.rc[D_CANCEL], dp(DW - DPAD - bw), dp(y + 24), dp(DW - DPAD), dp(y + 56));
    D.h = y + 80;
}

static void dFit(void) {
    RECT r = { 0, 0, dp(DW), dp(D.h) };
    typedef BOOL (WINAPI *PFN_Adjust)(LPRECT, DWORD, BOOL, DWORD, UINT);
    PFN_Adjust adj = (PFN_Adjust)(void*)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
    DWORD st = (DWORD)GetWindowLongPtrW(D.hwnd, GWL_STYLE), ex = (DWORD)GetWindowLongPtrW(D.hwnd, GWL_EXSTYLE);
    if (adj) adj(&r, st, FALSE, ex, GetDpiForWindow(D.hwnd)); else AdjustWindowRectEx(&r, st, FALSE, ex);
    RECT w;
    GetWindowRect(D.hwnd, &w);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    // keep it on its monitor's work area
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoW(MonitorFromWindow(D.hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    int top = w.top;
    if (top + wh > mi.rcWork.bottom) top = max((int)mi.rcWork.top, (int)mi.rcWork.bottom - wh);
    SetWindowPos(D.hwnd, NULL, w.left, top, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
}
static void dRelayout(void) {
    dLayout();
    dFit();
    InvalidateRect(D.hwnd, NULL, FALSE);
}

// ---------- painting ----------
static void dSegDraw(int id0, int n, int sel, const wchar_t* const* labels) {
    RECT a = D.rc[id0], z = D.rc[id0 + n - 1];
    BOOL en = dEnabled(id0);
    fillRoundRect(a.left, a.top, z.right, z.bottom, dp(4), en ? ctlFill() : ctlDisabled());
    strokeRoundRectElev(a.left, a.top, z.right, z.bottom, dp(4), 1, ctlStroke(), ctlStrokeBottom());
    for (int k = 0; k < n; k++) {
        RECT b = D.rc[id0 + k];
        double hv = anim(D_HOV + id0 + k, en && D.hot == id0 + k);
        double pr = anim(D_PRS + id0 + k, en && D.hot == id0 + k && D.press == id0 + k);
        int in = dp(3);
        COLORREF tc;
        if (k == sel && en) {
            fillRoundRect(b.left + in, b.top + in, b.right - in, b.bottom - in, dp(3), colOf(accentRGB(), 1.0 - 0.1 * hv - 0.1 * pr));
            tc = onAccentRGB();
        } else {
            if (en && (hv > 0 || pr > 0))
                fillRoundRect(b.left + in, b.top + in, b.right - in, b.bottom - in, dp(3), lerpCol(lerpCol(mkc(0, 0, 0, 0), subtleHover(), hv), subtlePressed(), pr));
            tc = !en ? disabledRGB() : k == sel ? textRGB() : mutedRGB();
            if (!en && k == sel) tc = mutedRGB();
        }
        drawText(&g_fCaption, labels[k], b, tc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
}

static void dChip(int id, const wchar_t* label, BOOL on) {
    RECT b = D.rc[id];
    BOOL en = dEnabled(id);
    double hv = anim(D_HOV + id, en && D.hot == id), pr = anim(D_PRS + id, en && D.hot == id && D.press == id);
    if (on) {
        fillRoundRect(b.left, b.top, b.right, b.bottom, dp(14), colOf(accentRGB(), 1.0 - 0.1 * hv - 0.1 * pr));
        drawText(&g_fCaption, label, b, onAccentRGB(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        fillRoundRect(b.left, b.top, b.right, b.bottom, dp(14), en ? lerpCol(lerpCol(ctlFill(), ctlHover(), hv), ctlPressed(), pr) : ctlDisabled());
        strokeRoundRect(b.left, b.top, b.right, b.bottom, dp(14), 1, ctlStrokeBottom());
        drawText(&g_fCaption, label, b, en ? textRGB() : disabledRGB(), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

static void dFieldDraw(int fi) {
    int id = D_F0 + fi;
    RECT b = D.rc[id];
    const Field* f = &D.f[fi];
    BOOL foc = D.focus == fi && !D.busy;
    double hv = anim(D_HOV + id, !D.busy && D.hot == id && !foc);
    double fo = anim(D_PRS + id, foc);
    Col fill = D.busy ? ctlDisabled() : lerpCol(lerpCol(ctlFill(), ctlHover(), hv), g_dark ? mkc(30, 30, 30, 0.70) : mkc(255, 255, 255, 1.0), fo);
    fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), fill);
    strokeRoundRect(b.left, b.top, b.right, b.bottom, dp(4), 1, ctlStroke());
    // the bottom line: thin and grey, thick and accent when typing in it
    int lw = fo > 0.5 ? max(2, dp(2)) : max(1, dp(1));
    Col line = lerpCol(g_dark ? mkc(255, 255, 255, 0.5442) : mkc(0, 0, 0, 0.4458), colOf(accentRGB(), 1.0), fo);
    fillRoundRect(b.left + dp(1), b.bottom - lw, b.right - dp(1), b.bottom, 0, line);
    RECT t = { b.left + dp(11), b.top, b.right - dp(11), b.bottom };
    if (!f->len) {
        drawText(&g_fBody, g_fHint[fi], t, disabledRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        if (foc && D.caretOn) fillRect(t.left, b.top + dp(8), t.left + max(1, dp(1)), b.bottom - dp(8), colOf(textRGB(), 1));
        return;
    }
    int start = foc ? fieldStart(fi) : 0, sa, sb;
    selOf(f, &sa, &sb);
    sa = max(sa, start); sb = max(sb, start);
    COLORREF tc = D.busy ? disabledRGB() : textRGB();
    if (!foc || sa == sb) {
        drawText(&g_fBody, f->buf + start, t, tc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | (foc ? 0 : DT_END_ELLIPSIS));
    } else {
        // the selection: an accent band with its text in the on-accent colour, the rest drawn either side of it
        wchar_t s[200];
        int xs[3];
        int cut[4] = { start, sa, sb, f->len };
        int x = t.left;
        for (int k = 0; k < 3; k++) {
            xs[k] = x;
            lstrcpynW(s, f->buf + cut[k], cut[k + 1] - cut[k] + 1);
            x += textWidth(&g_fBody, s);
        }
        fillRect(xs[1], b.top + dp(7), min(xs[2], (int)t.right), b.bottom - dp(7), colOf(accentRGB(), 1.0));
        for (int k = 0; k < 3; k++) {
            if (cut[k + 1] <= cut[k] || xs[k] >= t.right) continue;
            lstrcpynW(s, f->buf + cut[k], cut[k + 1] - cut[k] + 1);
            RECT r = { xs[k], t.top, t.right, t.bottom };
            drawText(&g_fBody, s, r, k == 1 ? onAccentRGB() : tc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
    }
    if (foc && D.caretOn) {
        wchar_t s[200];
        lstrcpynW(s, f->buf + start, f->caret - start + 1);
        int cx = t.left + textWidth(&g_fBody, s);
        fillRect(cx, b.top + dp(8), cx + max(1, dp(1)), b.bottom - dp(8), colOf(textRGB(), 1));
    }
}

static void dRender(void) {
    RECT rc;
    GetClientRect(D.hwnd, &rc);
    if (g_snapDpi) SetRect(&rc, 0, 0, dp(DW), dp(D.h));
    surfaceSize(&D.sf, rc.right, rc.bottom);
    Surface* was = g_sf;
    BOOL mainNeed = g_needFrame;
    g_sf = &D.sf;
    g_needFrame = FALSE;
    clearSurface(baseRGB(), !g_mica);

    RECT tt = { dp(DPAD), dp(DPAD), dp(DW - DPAD), dp(DPAD + 28) };
    drawText(&g_fDlgTitle, L"IP settings", tt, textRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT st = { dp(DPAD), dp(DPAD + 30), dp(DW - DPAD), dp(DPAD + 50) };
    drawText(&g_fCaption, D.sub, st, mutedRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    for (int r = 0; r < D.nrows; r++) {
        RECT l = { dp(DPAD), dp(D.rows[r].y), dp(DPAD + DLAB - 8), dp(D.rows[r].y + 32) };
        BOOL head = !wcscmp(D.rows[r].label, L"IPv4") || !wcscmp(D.rows[r].label, L"IPv6") || !wcscmp(D.rows[r].label, L"DNS servers") ||
                    !wcscmp(D.rows[r].label, L"Encryption");
        drawText(head ? &g_fStrong : &g_fBody, D.rows[r].label, l, head ? textRGB() : mutedRGB(), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    static const wchar_t* const seg4[] = { L"Automatic (DHCP)", L"Manual" };
    static const wchar_t* const seg6[] = { L"Automatic", L"Manual" };
    static const wchar_t* const segE[] = { L"Off", L"Encrypted only", L"Fallback allowed" };
    dSegDraw(D_V4AUTO, 2, D.man4, seg4);
    dSegDraw(D_V6AUTO, 2, D.man6, seg6);
    for (int k = 0; k < 2 + N_PROV; k++)
        dChip(D_DNS0 + k, k == 0 ? L"Automatic" : k == D_DNSCUSTOM ? L"Custom" : g_prov[k - 1].title, D.dns == k);
    dSegDraw(D_ENC0, 3, D.dns ? D.enc : -1, segE);
    for (int k = 0; k < D.ninfo; k++) drawText(&g_fCaption, D.infoText[k], D.info[k], mutedRGB(), DT_LEFT | DT_WORDBREAK);
    for (int fi = 0; fi < NF; fi++) if (D.rc[D_F0 + fi].right) dFieldDraw(fi);
    if (D.msg[0])
        drawText(&g_fCaption, D.msg, D.note, D.msgErr ? (g_dark ? RGB(255, 153, 164) : RGB(196, 43, 28)) : mutedRGB(), DT_LEFT | DT_VCENTER | DT_WORDBREAK);

    // the footer band, as WinUI's ContentDialog
    fillRect(0, dp(D.footTop), D.sf.w, D.sf.h, g_dark ? mkc(0, 0, 0, 0.18) : mkc(0, 0, 0, 0.035));
    fillRect(0, dp(D.footTop), D.sf.w, dp(D.footTop) + max(1, dp(1)), cardStroke());
    int ids[2] = { D_SAVE, D_CANCEL };
    for (int k = 0; k < 2; k++) {
        int id = ids[k];
        RECT b = D.rc[id];
        BOOL en = !D.busy || id == D_CANCEL;
        if (D.busy && id == D_CANCEL) en = FALSE;
        double hv = anim(D_HOV + id, en && D.hot == id), pr = anim(D_PRS + id, en && D.hot == id && D.press == id);
        COLORREF tc;
        if (id == D_SAVE && en) {
            fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), colOf(accentRGB(), 1.0 - 0.1 * hv - 0.1 * pr));
            strokeRoundRectElev(b.left, b.top, b.right, b.bottom, dp(4), 1, mkc(255, 255, 255, 0.08), mkc(0, 0, 0, g_dark ? 0.14 : 0.40));
            tc = onAccentRGB();
        } else {
            fillRoundRect(b.left, b.top, b.right, b.bottom, dp(4), en ? lerpCol(lerpCol(ctlFill(), ctlHover(), hv), ctlPressed(), pr) : ctlDisabled());
            strokeRoundRectElev(b.left, b.top, b.right, b.bottom, dp(4), 1, ctlStroke(), en ? ctlStrokeBottom() : ctlStroke());
            tc = en ? textRGB() : disabledRGB();
        }
        const wchar_t* lb = id == D_CANCEL ? L"Cancel" : D.busy ? L"Saving…" : L"Save";
        int iconW = (id == D_SAVE && en && g_shield) ? dp(24) : 0, tw = textWidth(&g_fBody, lb);
        int x0 = (b.left + b.right - iconW - tw) / 2;
        if (iconW) DrawIconEx(D.sf.dc, x0, (b.top + b.bottom - dp(16)) / 2, g_shield, dp(16), dp(16), 0, NULL, DI_NORMAL);
        RECT t = { x0 + iconW, b.top, x0 + iconW + tw + dp(2), b.bottom };
        if (!tw) t = b;
        drawText(&g_fBody, lb, t, tc, (tw ? DT_LEFT : DT_CENTER) | DT_VCENTER | DT_SINGLELINE);
    }

    if (g_needFrame) SetTimer(D.hwnd, DT_ANIM, 16, NULL);
    else KillTimer(D.hwnd, DT_ANIM);
    g_needFrame = mainNeed;
    g_sf = was;
}

// ---------- Save ----------
static void dSay(const wchar_t* s, BOOL err) { lstrcpynW(D.msg, s, 300); D.msgErr = err; InvalidateRect(D.hwnd, NULL, FALSE); }

// The servers chosen, both families, for --dns (empty: from the network); NULL with msg set when one is wrong.
static BOOL dDnsList(wchar_t* out, int cch, const wchar_t** msg) {
    out[0] = 0;
    *msg = NULL;
    int n = 0;
    if (D.dns == 0) return TRUE;
    if (D.dns != D_DNSCUSTOM) {
        const DnsProvider* p = &g_prov[D.dns - 1];
        swprintf(out, cch, L"%s,%s,%s,%s", p->v4[0], p->v4[1], p->v6[0], p->v6[1]);
        return TRUE;
    }
    static wchar_t m[160];
    for (int fi = F_DNS1; fi <= F_DNS62; fi++) {
        wchar_t s[64], c[64];
        lstrcpynW(s, D.f[fi].buf, 64);
        trimW(s);
        if (!s[0]) continue;
        BOOL v6 = fi >= F_DNS61;
        IN_ADDR a; IN6_ADDR b;
        if (v6 ? !parse6(s, &b) : !parse4(s, &a)) {
            swprintf(m, 160, v6 ? L"%s is not an IPv6 DNS server address." : L"%s is not an IPv4 DNS server address.", s);
            *msg = m;
            return FALSE;
        }
        if (v6) str6(&b, c); else str4(&a, c);
        n += swprintf(out + n, cch - n, L"%s%s", n ? L"," : L"", c);
    }
    if (!n) { *msg = L"Enter at least one DNS server."; return FALSE; }
    wchar_t tp[200];
    lstrcpynW(tp, D.f[F_TMPL].buf, 200);
    trimW(tp);
    if (tp[0] && (wcsncmp(tp, L"https://", 8) || wcslen(tp) < 12)) { *msg = L"A DoH template starts with https://, like https://dns.example/dns-query."; return FALSE; }
    return TRUE;
}

// The servers typed into Windows now, as --dns would give them, to see whether DNS changes at all.
static void dWasDns(wchar_t* out, int cch) {
    int n = 0;
    out[0] = 0;
    for (int k = 0; k < D.was.n4; k++) n += swprintf(out + n, cch - n, L"%s%s", n ? L"," : L"", D.was.dns4[k]);
    for (int k = 0; k < D.was.n6; k++) n += swprintf(out + n, cch - n, L"%s%s", n ? L"," : L"", D.was.dns6[k]);
}

static DWORD WINAPI dWaitThread(LPVOID p) {
    HANDLE proc = (HANDLE)p;
    WaitForSingleObject(proc, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(proc, &code);
    CloseHandle(proc);
    PostMessageW(D.hwnd, WM_APP_IPDONE, code, 0);
    return 0;
}

static void dClose(BOOL saved);

static void dSave(void) {
    if (D.busy) return;
    wchar_t ip[64], mask[48], gw[64], v4[300] = L"-", v6[300] = L"-", dns[400] = L"-", tp[200] = L"";
    const wchar_t* e;
    if (D.man4) {
        if ((e = check4(D.f[F_IP4].buf, D.f[F_MASK4].buf, D.f[F_GW4].buf, ip, mask, gw))) { dSay(e, TRUE); D.focus = F_IP4; return; }
        if (D.was.dhcp4 || wcscmp(ip, D.was.ip4) || wcscmp(mask, D.was.mask4) || wcscmp(gw, D.was.gw4))
            swprintf(v4, 300, L"static,%s,%s,%s", ip, mask, gw);
    } else if (!D.was.dhcp4 && D.was.has4) wcscpy(v4, L"dhcp");
    if (D.man6) {
        int len = 64;
        if ((e = check6(D.f[F_IP6].buf, D.f[F_LEN6].buf, D.f[F_GW6].buf, ip, &len, gw))) { dSay(e, TRUE); D.focus = F_IP6; return; }
        if (!D.was.manual6 || wcscmp(ip, D.was.ip6) || len != D.was.len6 || wcscmp(gw, D.was.gw6))
            swprintf(v6, 300, L"static,%s,%d,%s", ip, len, gw);
    } else if (D.was.manual6) wcscpy(v6, L"auto");
    wchar_t list[400], wasList[400];
    if (!dDnsList(list, 400, &e)) { dSay(e, TRUE); D.focus = F_DNS1; return; }
    if (D.man4 && D.dns == 0 && !D.was.n4 && !D.was.n6) {
        dSay(L"With a manual IPv4 address the network hands out no DNS servers. Pick a provider or Custom.", TRUE);
        return;
    }
    if (D.dns == D_DNSCUSTOM) { lstrcpynW(tp, D.f[F_TMPL].buf, 200); trimW(tp); }
    int enc = D.dns && D.win11 ? D.enc : 0;
    dWasDns(wasList, 400);
    if (wcscmp(list, wasList) || (list[0] && (enc != D.was.enc || wcscmp(tp, D.was.tmpl))))
        wcscpy(dns, list[0] ? list : L"auto");
    if (!wcscmp(v4, L"-") && !wcscmp(v6, L"-") && !wcscmp(dns, L"-")) { dClose(FALSE); return; }

    wchar_t exe[MAX_PATH], args[1400];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    swprintf(args, 1400, L"--ipset=%llx --v4=%s --v6=%s --dns=%s --enc=%d \"--tmpl=%s\"", D.luid.Value, v4, v6, dns, enc, tp);
    SHELLEXECUTEINFOW se = { sizeof se };
    se.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
    se.hwnd = D.hwnd;
    se.lpVerb = L"runas";
    se.lpFile = exe;
    se.lpParameters = args;
    se.nShow = SW_HIDE;
    D.busy = TRUE;
    dSay(L"Waiting for permission…", FALSE);
    UpdateWindow(D.hwnd);
    if (!ShellExecuteExW(&se) || !se.hProcess) {
        D.busy = FALSE;
        dSay(GetLastError() == ERROR_CANCELLED ? L"Nothing was changed." : L"Couldn't get administrator rights. Nothing was changed.", GetLastError() != ERROR_CANCELLED);
        return;
    }
    dSay(L"Saving… the connection may drop for a moment.", FALSE);
    HANDLE t = CreateThread(NULL, 0, dWaitThread, se.hProcess, 0, NULL);
    if (t) CloseHandle(t);
}

static void dDone(DWORD code) {
    D.busy = FALSE;
    if (!code) { dClose(TRUE); return; }
    wchar_t m[300], sys[200] = L"";
    if (code == IPSET_ERR_V4) wcscpy(m, L"Windows didn't take the IPv4 settings (is the address used by another adapter?).");
    else if (code == IPSET_ERR_V6) wcscpy(m, L"Windows didn't take the IPv6 address.");
    else if (code == IPSET_ERR_GW6) wcscpy(m, L"The IPv6 address was set, but Windows didn't take the IPv6 gateway.");
    else {
        FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, sys, 200, NULL);
        for (wchar_t* c = sys; *c; c++) if (*c == L'\r' || *c == L'\n') *c = L' ';
        trimW(sys);
        swprintf(m, 300, L"Some settings didn't go through (error %lu: %s).", code, sys);
    }
    dSay(m, TRUE);
}

// ---------- the window ----------
static void dClose(BOOL saved) {
    if (!D.hwnd) return;
    EnableWindow(g_hwnd, TRUE);
    DestroyWindow(D.hwnd);
    D.hwnd = NULL;
    SetForegroundWindow(g_hwnd);
    if (saved) {
        Sleep(500);
        rescan();
        g_statusErr = FALSE;
        swprintf(g_status, 400, L"Saved the IP settings of %s.", D.name);
        g_statusKeep = TRUE;
        redraw();
    }
}

static void dClick(int id) {
    if (id == D_SAVE) { dSave(); return; }
    if (id == D_CANCEL) { dClose(FALSE); return; }
    D.msg[0] = 0;
    if (id == D_V4AUTO || id == D_V4MAN) D.man4 = id == D_V4MAN;
    else if (id == D_V6AUTO || id == D_V6MAN) D.man6 = id == D_V6MAN;
    else if (id >= D_DNS0 && id < D_DNS0 + 2 + N_PROV) D.dns = id - D_DNS0;
    else if (id >= D_ENC0 && id < D_ENC0 + 3) D.enc = id - D_ENC0;
    int vis[NF], nv = dRowsVisible(vis), keep = 0;
    for (int k = 0; k < nv; k++) if (vis[k] == D.focus) keep = 1;
    if (!keep) D.focus = -1;
    // a section just switched to Manual or Custom: start typing in its first box
    if (id == D_V4MAN) D.focus = F_IP4;
    if (id == D_V6MAN) D.focus = F_IP6;
    if (id == D_DNS0 + D_DNSCUSTOM) D.focus = F_DNS1;
    if (D.focus >= 0) fieldSelAll(D.focus);
    dRelayout();
}

static int dHit(int x, int y) {
    POINT p = { x, y };
    for (int id = 1; id < D_COUNT; id++) if (D.rc[id].right > D.rc[id].left && PtInRect(&D.rc[id], p) && dEnabled(id)) return id;
    return D_NONE;
}

static void dCaretReset(void) {
    D.caretOn = TRUE;
    SetTimer(D.hwnd, DT_CARET, GetCaretBlinkTime(), NULL);
}

static void dFocusNext(BOOL back) {
    int vis[NF], nv = dRowsVisible(vis);
    if (!nv) return;
    int at = -1;
    for (int k = 0; k < nv; k++) if (vis[k] == D.focus) at = k;
    at = at < 0 ? (back ? nv - 1 : 0) : (at + (back ? nv - 1 : 1)) % nv;
    D.focus = vis[at];
    fieldSelAll(D.focus);
    dCaretReset();
}

static LRESULT CALLBACK dProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        dRender();
        BitBlt(dc, 0, 0, D.sf.w, D.sf.h, D.sf.dc, 0, 0, SRCCOPY);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wp == DT_CARET) D.caretOn = !D.caretOn;
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_SETTINGCHANGE:
    case WM_DWMCOLORIZATIONCOLORCHANGED:
        applyDwmTheme(h);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    case WM_MOUSEMOVE: {
        if (D.drag >= 0) {                                       // dragging a selection
            Field* f = &D.f[D.drag];
            int p = fieldHit(D.drag, (short)LOWORD(lp));
            if (p != f->caret) { f->caret = p; dCaretReset(); InvalidateRect(h, NULL, FALSE); }
        }
        int id = dHit((short)LOWORD(lp), (short)HIWORD(lp));
        if (id != D.hot) { D.hot = id; InvalidateRect(h, NULL, FALSE); }
        TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (D.hot) { D.hot = D_NONE; InvalidateRect(h, NULL, FALSE); }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && dIsField(D.hot)) { SetCursor(LoadCursorW(NULL, IDC_IBEAM)); return TRUE; }
        break;
    case WM_LBUTTONDOWN: {
        int x = (short)LOWORD(lp), id = dHit(x, (short)HIWORD(lp));
        D.press = id;
        if (dIsField(id)) {
            // as a Windows text box: a click puts the caret there, Shift+click selects up to it, dragging selects
            int fi = id - D_F0;
            Field* f = &D.f[fi];
            BOOL keep = D.focus == fi && GetKeyState(VK_SHIFT) < 0;
            D.focus = fi;
            f->caret = fieldHit(fi, x);
            if (!keep) f->anchor = f->caret;
            D.drag = fi;
            SetCapture(h);
            dCaretReset();
        } else if (id) SetCapture(h);
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        // a double-click selects one part of the address: the octet or group under the pointer
        int x = (short)LOWORD(lp), id = dHit(x, (short)HIWORD(lp));
        if (dIsField(id)) {
            int fi = id - D_F0;
            Field* f = &D.f[fi];
            D.focus = fi;
            int p = fieldHit(fi, x), a = p, b = p;
            if (p < f->len && isSep(f->buf[p]) && (p == 0 || isSep(f->buf[p - 1]))) b = p + 1;   // on a separator alone
            else {
                while (a > 0 && !isSep(f->buf[a - 1])) a--;
                while (b < f->len && !isSep(f->buf[b])) b++;
            }
            f->anchor = a; f->caret = b;
            D.drag = -1;
            dCaretReset();
            InvalidateRect(h, NULL, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        int id = dHit((short)LOWORD(lp), (short)HIWORD(lp)), was = D.press;
        D.press = D_NONE;
        D.drag = -1;
        if (GetCapture() == h) ReleaseCapture();
        InvalidateRect(h, NULL, FALSE);
        if (was && id == was && !dIsField(id)) dClick(id);
        return 0;
    }
    case WM_KEYDOWN: {
        if (wp == VK_ESCAPE) { if (!D.busy) dClose(FALSE); return 0; }
        if (wp == VK_RETURN) { dSave(); return 0; }
        if (wp == VK_TAB) { dFocusNext(GetKeyState(VK_SHIFT) < 0); InvalidateRect(h, NULL, FALSE); return 0; }
        if (D.focus < 0 || D.busy) return 0;
        Field* f = &D.f[D.focus];
        // Shift extends the selection; Ctrl moves by a part of the address (an octet or group)
        BOOL shift = GetKeyState(VK_SHIFT) < 0, ctrl = GetKeyState(VK_CONTROL) < 0;
        int a, b;
        selOf(f, &a, &b);
        switch (wp) {
        case VK_LEFT:
            if (a != b && !shift && !ctrl) f->caret = a;
            else f->caret = ctrl ? segLeft(f, f->caret) : max(0, f->caret - 1);
            break;
        case VK_RIGHT:
            if (a != b && !shift && !ctrl) f->caret = b;
            else f->caret = ctrl ? segRight(f, f->caret) : min(f->len, f->caret + 1);
            break;
        case VK_HOME: f->caret = 0; break;
        case VK_END: f->caret = f->len; break;
        case VK_DELETE:
            if (!fieldDelSel(f) && f->caret < f->len) {
                int e = ctrl ? segRight(f, f->caret) : f->caret + 1;
                memmove(f->buf + f->caret, f->buf + e, (f->len - e + 1) * sizeof(wchar_t));
                f->len -= e - f->caret;
            }
            shift = FALSE;
            break;
        default: return 0;
        }
        if (!shift) f->anchor = f->caret;
        dCaretReset();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_CHAR: {
        if (D.focus < 0 || D.busy) return 0;
        Field* f = &D.f[D.focus];
        wchar_t c = (wchar_t)wp;
        if (c == 1) fieldSelAll(D.focus);                        // Ctrl+A
        else if (c == 3) fieldCopy(D.focus);                     // Ctrl+C
        else if (c == 0x16) fieldPaste(D.focus);                 // Ctrl+V: replaces the selection
        else if (c == 0x18) {                                    // Ctrl+X: the selection, or all of it
            int a, b;
            selOf(f, &a, &b);
            if (a == b) fieldSelAll(D.focus);
            fieldCopy(D.focus);
            fieldDelSel(f);
        } else if (c == 8 || c == 0x7F) {                        // Backspace, Ctrl+Backspace
            if (!fieldDelSel(f) && f->caret > 0) {
                int s = c == 0x7F ? segLeft(f, f->caret) : f->caret - 1;
                memmove(f->buf + s, f->buf + f->caret, (f->len - f->caret + 1) * sizeof(wchar_t));
                f->len -= f->caret - s;
                f->caret = f->anchor = s;
            }
        } else if (c >= L' ') { wchar_t s[2] = { c, 0 }; fieldInsert(D.focus, s); }
        if (D.msgErr) D.msg[0] = 0;
        dCaretReset();
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED:
        D.drag = -1;
        return 0;
    case WM_APP_IPDONE:
        dDone((DWORD)wp);
        return 0;
    case WM_CLOSE:
        if (!D.busy) dClose(FALSE);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// Opens the window for the adapter on card i.
static void ipOpen(int i) {
    if (D.hwnd || i < 0 || i >= g_nad) return;
    const Adapter* a = &g_ad[i];
    IpConf c;
    if (!ipRead(a->luid, &c)) { g_statusErr = TRUE; wcscpy(g_status, L"Couldn't read this adapter's IP settings."); redraw(); return; }
    memset(&D.f, 0, sizeof D.f);
    D.was = c;
    D.luid = a->luid;
    lstrcpynW(D.name, a->name, 128);
    swprintf(D.sub, 300, L"%s  ·  %s", a->name, a->shortName[0] ? a->shortName : a->desc);
    D.win11 = dohSupported();
    D.man4 = c.has4 && !c.dhcp4;
    D.man6 = c.manual6;
    D.focus = D.drag = -1;
    D.hot = D.press = D_NONE;
    D.msg[0] = 0;
    D.busy = FALSE;
    D.enc = c.enc;
    // the boxes start with what it has now, as Settings does
    fieldSet(F_IP4, c.ip4); fieldSet(F_MASK4, c.mask4); fieldSet(F_GW4, c.gw4);
    fieldSet(F_IP6, c.manual6 ? c.ip6 : L"");
    wchar_t len[8];
    swprintf(len, 8, L"%d", c.manual6 ? c.len6 : 64);
    fieldSet(F_LEN6, len);
    fieldSet(F_GW6, c.gw6);
    // DNS: typed-in servers that all belong to one provider are that provider; any others are Custom
    D.dns = 0;
    if (c.n4 || c.n6) {
        D.dns = D_DNSCUSTOM;
        for (int p = 0; p < N_PROV; p++) {
            BOOL all = TRUE;
            for (int k = 0; k < c.n4; k++) if (!sameAddr6s(c.dns4[k], g_prov[p].v4[0]) && !sameAddr6s(c.dns4[k], g_prov[p].v4[1])) all = FALSE;
            for (int k = 0; k < c.n6; k++) if (!sameAddr6s(c.dns6[k], g_prov[p].v6[0]) && !sameAddr6s(c.dns6[k], g_prov[p].v6[1])) all = FALSE;
            if (all) { D.dns = 1 + p; break; }
        }
    }
    D.wasDns = D.dns;
    fieldSet(F_DNS1, c.n4 > 0 ? c.dns4[0] : L""); fieldSet(F_DNS2, c.n4 > 1 ? c.dns4[1] : L"");
    fieldSet(F_DNS61, c.n6 > 0 ? c.dns6[0] : L""); fieldSet(F_DNS62, c.n6 > 1 ? c.dns6[1] : L"");
    fieldSet(F_TMPL, c.tmpl);

    static BOOL reg;
    if (!reg) {
        WNDCLASSEXW wc = { sizeof wc };
        wc.style = CS_DBLCLKS;
        wc.lpfnWndProc = dProc;
        wc.hInstance = GetModuleHandleW(NULL);
        wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
        wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
        wc.lpszClassName = L"AdapterPriorityIP";
        RegisterClassExW(&wc);
        reg = TRUE;
    }
    wchar_t title[200];
    swprintf(title, 200, L"IP settings - %s", a->name);
    RECT mr;
    GetWindowRect(g_hwnd, &mr);
    D.hwnd = CreateWindowExW(0, L"AdapterPriorityIP", title, WS_POPUP | WS_CAPTION | WS_SYSMENU, mr.left + dp(40), mr.top + dp(30), 100, 100,
                             g_hwnd, NULL, GetModuleHandleW(NULL), NULL);
    if (!D.hwnd) return;
    applyDwmTheme(D.hwnd);
    dLayout();
    dFit();
    // centred over the main window
    RECT w;
    GetWindowRect(D.hwnd, &w);
    int x = (mr.left + mr.right - (w.right - w.left)) / 2, y = mr.top + dp(40);
    MONITORINFO mi = { sizeof mi };
    GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTONEAREST), &mi);
    if (y + (w.bottom - w.top) > mi.rcWork.bottom) y = max((int)mi.rcWork.top, (int)mi.rcWork.bottom - (w.bottom - w.top));
    SetWindowPos(D.hwnd, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    EnableWindow(g_hwnd, FALSE);
    ShowWindow(D.hwnd, SW_SHOW);
    SetFocus(D.hwnd);
}
