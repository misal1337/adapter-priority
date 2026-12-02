// The adapters and what Windows does with them: their metrics, their IPv4/IPv6 bindings, and which one
// Windows actually sends new internet connections through. The elevated copy (--apply) makes changes.
//
// Windows picks the adapter for a connection by the lowest cost among default routes of that family:
// the route's metric plus the interface's. IPv4 and IPv6 are ranked separately, and apps try IPv6 first,
// so an adapter that is the only one with IPv6 carries most traffic whatever the IPv4 metrics say.

#define MAX_AD 12

typedef struct {
    NET_LUID luid;
    DWORD    idx4, idx6;             // interface index for each family (the same on current Windows)
    DWORD    ifType;
    wchar_t  alias[128];             // "Ethernet 2": Windows' connection name (kept for lookups, not shown for Ethernet)
    wchar_t  name[128];              // what the window shows: "eth0", "eth1"… for Ethernet (see ethNames), else the alias
    wchar_t  desc[160];              // "Killer E5000B 5 Gigabit Ethernet Controller"
    wchar_t  shortName[128];         // "Killer E5000B 5 Gigabit" (chipset.c, as PE Network Manager shows it)
    wchar_t  chipset[128];           // "Realtek RTL8126 (Killer E5000)", empty if not known
    ULONG64  speed;                  // bits per second; Wi-Fi: the rate it's connected at now, read every scan
    wchar_t  ip4[48], ip6[64];       // its own addresses: IPv4, and a global IPv6 (a stable one if it has one)
    BOOL     bind4, bind6;           // the protocol is ticked in the adapter's properties
    BOOL     gw4, gw6;               // it has a default route of that family
    ULONG    m4, m6;                 // interface metric
    BOOL     auto4, auto6;           // automatic metric
    ULONG    r4, r6;                 // its default route's metric
    BOOL     use4, use6;             // Windows sends new connections of that family through it
    BOOL     on;                     // the adapter is enabled (FALSE: listed only so it can be switched back on)
    BOOL     linking;                // just enabled or replugged: its link isn't up yet
    BOOL     wait4, wait6;           // just came up: Windows is still getting that address (DHCP, DHCPv6, SLAAC)

    // what Apply will do
    BOOL     pAuto[2];               // per protocol: [0] IPv4, [1] IPv6 (Windows ranks them separately)
    ULONG    pMetric[2];
    BOOL     pBind4, pBind6;
    BOOL     pOn;
} Adapter;

static Adapter g_ad[MAX_AD];
static int     g_nad;
static BOOL    g_prefer4, g_pPrefer4;   // "Prefer IPv4 over IPv6" (DisabledComponents bit 0x20)

#define TCPIP6_KEY L"SYSTEM\\CurrentControlSet\\Services\\Tcpip6\\Parameters"

static DWORD readDisabledComponents(void) {
    DWORD v = 0, cb = sizeof v;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, TCPIP6_KEY, L"DisabledComponents", RRF_RT_REG_DWORD, NULL, &v, &cb) != ERROR_SUCCESS) v = 0;
    return v;
}

// The cost Windows compares: route metric + interface metric, for one family. ~0 if it has no route.
static ULONG costOf(const Adapter* a, BOOL v6) {
    if (v6) return a->gw6 ? a->r6 + a->m6 : ~0UL;
    return a->gw4 ? a->r4 + a->m4 : ~0UL;
}
static ULONG sortCost(const Adapter* a) {
    if (!a->on) return ~0UL;                                         // switched off: last
    ULONG c = costOf(a, FALSE);
    if (c == ~0UL) c = costOf(a, TRUE);
    return c == ~0UL ? ~0UL - 1 : c;                                 // no internet route: before the switched-off ones
}
// The adapters with a card come first in g_ad; the switched-off ones follow.
static int nCards(void) { int n = 0; while (n < g_nad && g_ad[n].on) n++; return n; }

// The adapter Windows assigns as the source of a connection to a public address: a UDP socket is
// "connected" (nothing is sent) and its local address names the adapter.
static BOOL probeSource(BOOL v6, SOCKADDR_STORAGE* out) {
    SOCKET s = socket(v6 ? AF_INET6 : AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return FALSE;
    BOOL ok = FALSE;
    if (v6) {
        struct sockaddr_in6 to = { 0 };
        to.sin6_family = AF_INET6;
        to.sin6_port = htons(53);
        static const BYTE cf[16] = { 0x26, 0x06, 0x47, 0x00, 0x47, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x11 };   // 2606:4700:4700::1111
        memcpy(&to.sin6_addr, cf, 16);
        ok = connect(s, (struct sockaddr*)&to, sizeof to) == 0;
    } else {
        struct sockaddr_in to = { 0 };
        to.sin_family = AF_INET;
        to.sin_port = htons(53);
        to.sin_addr.s_addr = htonl(0x01010101);                     // 1.1.1.1
        ok = connect(s, (struct sockaddr*)&to, sizeof to) == 0;
    }
    int len = sizeof *out;
    if (ok) ok = getsockname(s, (struct sockaddr*)out, &len) == 0;
    closesocket(s);
    return ok;
}

static BOOL sameAddr(const SOCKADDR* a, const SOCKADDR_STORAGE* b) {
    if (a->sa_family != b->ss_family) return FALSE;
    if (a->sa_family == AF_INET)
        return ((const struct sockaddr_in*)a)->sin_addr.s_addr == ((const struct sockaddr_in*)b)->sin_addr.s_addr;
    return !memcmp(&((const struct sockaddr_in6*)a)->sin6_addr, &((const struct sockaddr_in6*)b)->sin6_addr, 16);
}

static void readMetric(Adapter* a, ADDRESS_FAMILY fam) {
    MIB_IPINTERFACE_ROW r;
    InitializeIpInterfaceEntry(&r);
    r.Family = fam;
    r.InterfaceLuid = a->luid;
    if (GetIpInterfaceEntry(&r) != NO_ERROR) return;
    if (fam == AF_INET) { a->m4 = r.Metric; a->auto4 = r.UseAutomaticMetric; }
    else { a->m6 = r.Metric; a->auto6 = r.UseAutomaticMetric; }
}

static void readRoutes(ADDRESS_FAMILY fam) {
    PMIB_IPFORWARD_TABLE2 t = NULL;
    if (GetIpForwardTable2(fam, &t) != NO_ERROR || !t) return;
    for (ULONG i = 0; i < t->NumEntries; i++) {
        const MIB_IPFORWARD_ROW2* r = &t->Table[i];
        if (r->DestinationPrefix.PrefixLength != 0 || r->Loopback) continue;
        for (int k = 0; k < g_nad; k++) {
            Adapter* a = &g_ad[k];
            if (a->luid.Value != r->InterfaceLuid.Value) continue;
            if (fam == AF_INET && (!a->gw4 || r->Metric < a->r4)) { a->gw4 = TRUE; a->r4 = r->Metric; }
            if (fam == AF_INET6 && (!a->gw6 || r->Metric < a->r6)) { a->gw6 = TRUE; a->r6 = r->Metric; }
        }
    }
    FreeMibTable(t);
}

// The IPv6 address Windows would send internet traffic from on this adapter (GetBestRoute2 to a public address,
// limited to the adapter). An adapter can hold addresses from two providers' prefixes, as when a router hands
// out both lines' prefixes on one LAN; only the one Windows picks reaches the internet through this adapter,
// so that one is used for the provider lookup. FALSE leaves *a as it is.
static BOOL bestSource6(Adapter* a) {
    SOCKADDR_INET dst, src;
    memset(&dst, 0, sizeof dst);
    dst.Ipv6.sin6_family = AF_INET6;
    static const BYTE cf[16] = { 0x26, 0x06, 0x47, 0x00, 0x47, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x11 };   // 2606:4700:4700::1111
    memcpy(&dst.Ipv6.sin6_addr, cf, 16);
    MIB_IPFORWARD_ROW2 row;
    NET_LUID luid = a->luid;
    if (GetBestRoute2(&luid, 0, NULL, &dst, 0, &row, &src) != NO_ERROR || src.si_family != AF_INET6) return FALSE;
    const BYTE* b = src.Ipv6.sin6_addr.s6_addr;
    if ((b[0] & 0xE0) != 0x20) return FALSE;                                        // not a global address
    src.Ipv6.sin6_scope_id = 0;
    src.Ipv6.sin6_port = 0;
    wchar_t txt[64];
    DWORD n = 64;
    if (WSAAddressToStringW((LPSOCKADDR)&src.Ipv6, sizeof src.Ipv6, NULL, txt, &n)) return FALSE;
    lstrcpynW(a->ip6, txt, 64);
    return TRUE;
}

// Which adapters are worth listing: real network connections (Ethernet, Wi-Fi, PPP, mobile). Loopback, tunnels and
// software adapters (Tailscale, VPNs) are left out. Whether it's up is decided by the scan.
static BOOL listable(const IP_ADAPTER_ADDRESSES* p) {
    switch (p->IfType) {
    case IF_TYPE_ETHERNET_CSMACD: case IF_TYPE_IEEE80211: case IF_TYPE_PPP: case IF_TYPE_WWANPP: case IF_TYPE_WWANPP2:
        return TRUE;
    }
    return FALSE;
}

// ---------- an adapter that has just come up ----------
// Switched on, replugged or reconnected, an adapter is up for a few seconds before it has a link, then before DHCP
// gives it an IPv4 address and the router's RA / DHCPv6 an IPv6 one. For a while after it comes up (GRACE_MS) it
// keeps its card, saying what it's still waiting for, instead of dropping out of the list and back. What's already
// up without an address when the app starts is left out as before (it isn't waiting: it has none).
#define GRACE_MS (90 * 1000)
typedef struct { ULONG64 luid; ULONGLONG upSince, listedAt; BOOL wasUp, used; } Track;
static Track g_track[32];
static BOOL  g_scannedOnce;

static Track* track(ULONG64 luid) {
    Track* free_ = NULL;
    for (int i = 0; i < 32; i++) {
        if (g_track[i].used && g_track[i].luid == luid) return &g_track[i];
        if (!g_track[i].used && !free_) free_ = &g_track[i];
    }
    if (!free_) { free_ = &g_track[0]; for (int i = 1; i < 32; i++) if (g_track[i].listedAt < free_->listedAt) free_ = &g_track[i]; }
    memset(free_, 0, sizeof *free_);
    free_->used = TRUE; free_->luid = luid;
    return free_;
}
static BOOL recent(ULONGLONG t, ULONGLONG now) { return t && now - t < GRACE_MS; }

// Disabled adapters aren't listed with the connected ones. They are found in the interface table (not up),
// and only those whose device really is disabled (Device Manager's problem 22) are kept,
// and only the device's main interface (the class key's NetCfgInstanceId), so stale or virtual Wi-Fi
// interfaces of the same card don't show up.
#define NETCLASS L"{4D36E972-E325-11CE-BFC1-08002BE10318}"

static BOOL deviceDisabled(const GUID* ifGuid) {
    wchar_t g[64], key[256], inst[400];
    StringFromGUID2(ifGuid, g, 64);
    swprintf(key, 256, L"SYSTEM\\CurrentControlSet\\Control\\Network\\" NETCLASS L"\\%s\\Connection", g);
    DWORD cb = sizeof inst;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"PnPInstanceId", RRF_RT_REG_SZ, NULL, inst, &cb) != ERROR_SUCCESS) return FALSE;
    DEVINST dn;
    if (CM_Locate_DevNodeW(&dn, inst, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return FALSE;
    ULONG status = 0, problem = 0;
    if (CM_Get_DevNode_Status(&status, &problem, dn, 0) != CR_SUCCESS) return FALSE;
    if (!(status & DN_HAS_PROBLEM) || problem != CM_PROB_DISABLED) return FALSE;
    wchar_t drv[200], cfg[64];
    ULONG n = sizeof drv;
    if (CM_Get_DevNode_Registry_PropertyW(dn, CM_DRP_DRIVER, NULL, drv, &n, 0) != CR_SUCCESS) return FALSE;
    swprintf(key, 256, L"SYSTEM\\CurrentControlSet\\Control\\Class\\%s", drv);
    cb = sizeof cfg;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"NetCfgInstanceId", RRF_RT_REG_SZ, NULL, cfg, &cb) != ERROR_SUCCESS) return FALSE;
    return !_wcsicmp(cfg, g);
}

static void addDisabled(void) {
    PMIB_IF_TABLE2 t = NULL;
    if (GetIfTable2(&t) != NO_ERROR || !t) return;
    for (ULONG i = 0; i < t->NumEntries && g_nad < MAX_AD; i++) {
        const MIB_IF_ROW2* r = &t->Table[i];
        if (!r->InterfaceAndOperStatusFlags.HardwareInterface || r->InterfaceAndOperStatusFlags.FilterInterface) continue;
        if (r->Type != IF_TYPE_ETHERNET_CSMACD && r->Type != IF_TYPE_IEEE80211) continue;
        if (r->OperStatus == IfOperStatusUp || !deviceDisabled(&r->InterfaceGuid)) continue;   // disabled shows as Down or NotPresent
        BOOL dup = FALSE;
        for (int k = 0; k < g_nad; k++) if (g_ad[k].luid.Value == r->InterfaceLuid.Value) dup = TRUE;
        if (dup) continue;
        Track* tr = track(r->InterfaceLuid.Value);         // listed now: once switched on, it keeps a card while it connects
        tr->listedAt = GetTickCount64();
        tr->wasUp = FALSE;
        Adapter* a = &g_ad[g_nad++];
        memset(a, 0, sizeof *a);
        a->luid = r->InterfaceLuid;
        a->idx4 = a->idx6 = r->InterfaceIndex;
        a->ifType = r->Type;
        lstrcpynW(a->alias, r->Alias, 128);
        lstrcpynW(a->desc, r->Description, 160);
        adapterNames(r->InterfaceLuid.Value, &r->InterfaceGuid, a->desc, a->shortName, a->chipset);
        a->bind4 = a->bind6 = TRUE;         // unknown while disabled; Apply leaves the bindings alone
        a->auto4 = a->auto6 = TRUE;
    }
    FreeMibTable(t);
}

// What Windows has now, per protocol f (0 IPv4, 1 IPv6). With the protocol off there is no IP interface:
// its metric then follows the other protocol's (or automatic), so nothing changes for it.
static BOOL curAuto(const Adapter* a, int f) { return f ? (a->bind6 ? a->auto6 : a->auto4) : (a->bind4 ? a->auto4 : a->auto6); }
static ULONG curMetric(const Adapter* a, int f) { return f ? (a->bind6 ? a->m6 : a->m4) : (a->bind4 ? a->m4 : a->m6); }
static BOOL metricChangedF(const Adapter* a, int f) {
    return a->pAuto[f] != curAuto(a, f) || (!a->pAuto[f] && a->pMetric[f] != curMetric(a, f));
}
// Pending = what Windows has now (after a scan, or once Apply is done).
static void resetPending(Adapter* a) {
    for (int f = 0; f < 2; f++) { a->pAuto[f] = curAuto(a, f); a->pMetric[f] = curMetric(a, f); }
    a->pBind4 = a->bind4;
    a->pBind6 = a->bind6;
    a->pOn = a->on;
}

// Ethernet adapters are named eth0, eth1, eth2… instead of their connection names (which anyone can rename),
// in the order Windows created them: the interface LUID's index, which is the order Windows' own defaults
// "Ethernet", "Ethernet 2", "Ethernet 3" follow. Every physical Ethernet card counts, unplugged or switched off
// too, so one going away doesn't renumber the others.
static void ethNames(void) {
    ULONG idx[32];
    int n = 0;
    PMIB_IF_TABLE2 t = NULL;
    if (GetIfTable2(&t) == NO_ERROR && t) {
        for (ULONG i = 0; i < t->NumEntries && n < 32; i++) {
            const MIB_IF_ROW2* r = &t->Table[i];
            if (r->Type != IF_TYPE_ETHERNET_CSMACD || !r->InterfaceAndOperStatusFlags.HardwareInterface ||
                r->InterfaceAndOperStatusFlags.FilterInterface) continue;
            idx[n++] = (ULONG)r->InterfaceLuid.Info.NetLuidIndex;
        }
        FreeMibTable(t);
    }
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && idx[j] < idx[j - 1]; j--) { ULONG x = idx[j]; idx[j] = idx[j - 1]; idx[j - 1] = x; }
    for (int k = 0; k < g_nad; k++) {
        Adapter* a = &g_ad[k];
        lstrcpynW(a->name, a->alias, 128);
        if (a->ifType != IF_TYPE_ETHERNET_CSMACD) continue;
        ULONG mine = (ULONG)a->luid.Info.NetLuidIndex;
        int pos = 0;
        BOOL found = FALSE;
        for (int i = 0; i < n; i++) { if (idx[i] == mine) found = TRUE; if (idx[i] < mine) pos++; }
        if (found) swprintf(a->name, 128, L"eth%d", pos);
    }
}

// Reads everything afresh. Pending changes are kept for adapters still there (by LUID).
static void scanAdapters(void) {
    Adapter old[MAX_AD];
    int nold = g_nad;
    memcpy(old, g_ad, sizeof old);
    g_nad = 0;

    ULONG cb = 32 * 1024;
    IP_ADAPTER_ADDRESSES* buf = NULL;
    for (int tries = 0; tries < 3; tries++) {
        free(buf);
        buf = (IP_ADAPTER_ADDRESSES*)malloc(cb);
        if (!buf) return;
        ULONG r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER, NULL, buf, &cb);
        if (r == NO_ERROR) break;
        if (r != ERROR_BUFFER_OVERFLOW) { free(buf); return; }
    }
    SOCKADDR_STORAGE src4, src6;
    BOOL have4 = probeSource(FALSE, &src4), have6 = probeSource(TRUE, &src6);

    ULONGLONG now = GetTickCount64();
    for (IP_ADAPTER_ADDRESSES* p = buf; p && g_nad < MAX_AD; p = p->Next) {
        if (!listable(p)) continue;
        Track* tr = track(p->Luid.Value);
        BOOL up = p->OperStatus == IfOperStatusUp;
        if (up && !tr->wasUp) tr->upSince = g_scannedOnce ? now : 0;      // came up now (at the app's start: long ago)
        tr->wasUp = up;
        if (!up) {
            // enabled but no link yet: only an adapter listed moments ago (just switched on, or replugged), and never
            // one whose device is switched off (that one gets its slim row from addDisabled)
            if (!g_scannedOnce || !recent(tr->listedAt, now)) continue;
            wchar_t gs[64]; GUID g;
            MultiByteToWideChar(CP_ACP, 0, p->AdapterName, -1, gs, 64);
            if (CLSIDFromString(gs, &g) == NOERROR && deviceDisabled(&g)) continue;
        }
        Adapter* a = &g_ad[g_nad++];
        memset(a, 0, sizeof *a);
        a->on = TRUE;
        a->linking = !up;
        a->luid = p->Luid;
        a->idx4 = p->IfIndex;
        a->idx6 = p->Ipv6IfIndex ? p->Ipv6IfIndex : p->IfIndex;
        a->ifType = p->IfType;
        lstrcpynW(a->alias, p->FriendlyName, 128);
        lstrcpynW(a->desc, p->Description, 160);
        a->speed = p->TransmitLinkSpeed != ~0ULL ? p->TransmitLinkSpeed : 0;
        {
            wchar_t gs[64]; GUID g;
            MultiByteToWideChar(CP_ACP, 0, p->AdapterName, -1, gs, 64);
            if (CLSIDFromString(gs, &g) == NOERROR) {
                adapterNames(p->Luid.Value, &g, a->desc, a->shortName, a->chipset);
                // Wi-Fi's rate follows the signal; the interface table keeps the rate it connected at
                if (p->IfType == IF_TYPE_IEEE80211 && up) { ULONG64 w = wifiRate(&g); if (w) a->speed = w; }
            } else shortAdapterName(a->desc, a->shortName, 128);
        }
        a->bind4 = (p->Flags & IP_ADAPTER_IPV4_ENABLED) != 0;
        a->bind6 = (p->Flags & IP_ADAPTER_IPV6_ENABLED) != 0;
        if (a->bind4) readMetric(a, AF_INET);
        if (a->bind6) readMetric(a, AF_INET6);
        BOOL stable6 = FALSE;
        for (IP_ADAPTER_UNICAST_ADDRESS* u = p->FirstUnicastAddress; u; u = u->Next) {
            if (have4 && sameAddr(u->Address.lpSockaddr, &src4)) a->use4 = TRUE;
            if (have6 && sameAddr(u->Address.lpSockaddr, &src6)) a->use6 = TRUE;
            const SOCKADDR* sa = u->Address.lpSockaddr;
            wchar_t txt[64];
            DWORD n = 64;
            if (sa->sa_family == AF_INET && !a->ip4[0]) {
                const BYTE* b4 = (const BYTE*)&((const struct sockaddr_in*)sa)->sin_addr;
                if (b4[0] == 169 && b4[1] == 254) continue;                  // self-assigned (APIPA): no DHCP, not valid
                if (!WSAAddressToStringW((LPSOCKADDR)sa, u->Address.iSockaddrLength, NULL, txt, &n)) lstrcpynW(a->ip4, txt, 48);
            } else if (sa->sa_family == AF_INET6 && u->DadState == IpDadStatePreferred) {
                const BYTE* b = ((const struct sockaddr_in6*)sa)->sin6_addr.s6_addr;
                BOOL global = (b[0] & 0xE0) == 0x20;                       // 2000::/3, not link-local or ULA
                BOOL stable = u->SuffixOrigin != IpSuffixOriginRandom;     // not a rotating privacy address
                if (global && (!a->ip6[0] || (stable && !stable6))) {
                    struct sockaddr_in6 bare = *(const struct sockaddr_in6*)sa;
                    bare.sin6_scope_id = 0;
                    if (!WSAAddressToStringW((LPSOCKADDR)&bare, sizeof bare, NULL, txt, &n)) { lstrcpynW(a->ip6, txt, 64); stable6 = stable; }
                }
            }
        }
        if (a->ip6[0]) bestSource6(a);                // the one Windows really sends from, if it has an internet route
    }
    free(buf);
    // only adapters with a valid address get a card (a real IPv4, not 169.254, or a global IPv6, not still being
    // checked by Windows), and ones that came up moments ago and are still getting theirs
    int keep = 0;
    for (int i = 0; i < g_nad; i++) {
        Adapter* a = &g_ad[i];
        Track* tr = track(a->luid.Value);
        BOOL fresh = a->linking || recent(tr->upSince, now);
        a->wait4 = fresh && a->bind4 && !a->ip4[0];
        a->wait6 = fresh && a->bind6 && !a->ip6[0];
        if (a->ip4[0] || a->ip6[0] || a->wait4 || a->wait6) { tr->listedAt = now; g_ad[keep++] = *a; }
    }
    g_nad = keep;
    readRoutes(AF_INET);
    readRoutes(AF_INET6);
    addDisabled();                           // switched-off adapters: always after the others (see sortCost)
    ethNames();

    // in the order Windows ranks them: the cheapest default route first, adapters without one last
    for (int i = 1; i < g_nad; i++)
        for (int j = i; j > 0 && sortCost(&g_ad[j]) < sortCost(&g_ad[j - 1]); j--) {
            Adapter t = g_ad[j]; g_ad[j] = g_ad[j - 1]; g_ad[j - 1] = t;
        }

    for (int i = 0; i < g_nad; i++) {
        Adapter* a = &g_ad[i];
        resetPending(a);
        for (int k = 0; k < nold; k++) {
            if (old[k].luid.Value != a->luid.Value) continue;
            if (old[k].pOn != old[k].on && old[k].on == a->on) a->pOn = old[k].pOn;
            // keep what the user set but hasn't applied yet, if it still differs from what's there
            for (int f = 0; f < 2; f++)
                if (metricChangedF(&old[k], f)) { a->pAuto[f] = old[k].pAuto[f]; a->pMetric[f] = old[k].pMetric[f]; }
            if (old[k].pBind4 != old[k].bind4) a->pBind4 = old[k].pBind4;
            if (old[k].pBind6 != old[k].bind6) a->pBind6 = old[k].pBind6;
        }
    }
    g_scannedOnce = TRUE;
    BOOL wasPrefer = g_prefer4;
    g_prefer4 = (readDisabledComponents() & 0x20) != 0;
    if (g_pPrefer4 == wasPrefer || !nold) g_pPrefer4 = g_prefer4;
}

static BOOL metricChanged(const Adapter* a) { return metricChangedF(a, 0) || metricChangedF(a, 1); }
static BOOL anyPending(void) {
    if (g_pPrefer4 != g_prefer4) return TRUE;
    for (int i = 0; i < g_nad; i++) {
        const Adapter* a = &g_ad[i];
        if (metricChanged(a) || a->pBind4 != a->bind4 || a->pBind6 != a->bind6 || a->pOn != a->on) return TRUE;
    }
    return FALSE;
}

// Makes adapter i the one Windows prefers for protocol f (0 IPv4, 1 IPv6): manual metrics for that
// protocol, i at 5, the rest after it (25, 35, … or higher where their route metric is lower) in the
// order Windows ranks them for that protocol now. The other protocol is not touched. Adapters that are off (or being switched off) are left alone.
static void makePrimaryF(int i, int f) {
    int order[MAX_AD], n = 0;
    for (int k = 0; k < g_nad; k++)                           // only adapters that have (and keep) this protocol
        if (g_ad[k].on && g_ad[k].pOn && (f ? g_ad[k].bind6 && g_ad[k].pBind6 : g_ad[k].bind4 && g_ad[k].pBind4)) order[n++] = k;
    for (int x = 1; x < n; x++)                               // by this protocol's cost now, no route last
        for (int y = x; y > 0 && costOf(&g_ad[order[y]], f) < costOf(&g_ad[order[y - 1]], f); y--) { int t = order[y]; order[y] = order[y - 1]; order[y - 1] = t; }
    // Windows compares route metric + interface metric, and routers hand out different route metrics
    // (an IPv6 router advertising "medium" preference gives 256, "high" gives 16). So each adapter's metric
    // is chosen so its total cost lands at least 10 above the one before it, i first.
    Adapter* p = &g_ad[i];
    ULONG rp = f ? (p->gw6 ? p->r6 : 0) : (p->gw4 ? p->r4 : 0);
    p->pAuto[f] = FALSE; p->pMetric[f] = 5;
    ULONG last = rp + 5, next = 25;
    for (int x = 0; x < n; x++) {
        if (order[x] == i) continue;
        Adapter* a = &g_ad[order[x]];
        BOOL gw = f ? a->gw6 : a->gw4;
        ULONG r = gw ? (f ? a->r6 : a->r4) : 0;
        ULONG m = next;
        if (gw && r + m < last + 10) m = last + 10 - r;
        if (m > 9999) m = 9999;
        a->pAuto[f] = FALSE; a->pMetric[f] = m;
        if (gw) last = r + m;
        next = m + 10;
    }
}
// Both protocols, but only those the adapter can reach the internet with (a cellular IPv4-only line
// leaves IPv6 as it is).
static void makePrimary(int i) {
    BOOL r4 = costOf(&g_ad[i], 0) != ~0UL, r6 = costOf(&g_ad[i], 1) != ~0UL;
    if (r4 || !r6) makePrimaryF(i, 0);
    if (r6 || !r4) makePrimaryF(i, 1);
}

// ---------- the elevated part ----------
// --apply=<luid hex>,<IPv4 metric a|n|->,<IPv6 metric a|n|->,<IPv4 1|0|->,<IPv6 1|0|->,<adapter 1|0|->;...
//   and  --prefer4=0|1|-
// ("-" = leave as it is). Returns 0, or the first Windows error.

static DWORD setMetric(NET_LUID luid, ADDRESS_FAMILY fam, BOOL useAuto, ULONG metric) {
    MIB_IPINTERFACE_ROW r;
    InitializeIpInterfaceEntry(&r);
    r.Family = fam;
    r.InterfaceLuid = luid;
    DWORD e = GetIpInterfaceEntry(&r);
    if (e != NO_ERROR) return e == ERROR_NOT_FOUND ? NO_ERROR : e;   // that protocol is off on this adapter
    r.UseAutomaticMetric = useAuto ? TRUE : FALSE;
    if (!useAuto) r.Metric = metric;
    if (fam == AF_INET) r.SitePrefixLength = 0;                      // must be 0 for IPv4, or it fails
    return SetIpInterfaceEntry(&r);
}

// Ticks or unticks a protocol in the adapter's properties. Windows' own cmdlet does the binding change,
// found by interface index (a number, so nothing in an adapter's name can change the command).
static DWORD setBinding(DWORD idx, const wchar_t* component, BOOL on) {
    wchar_t ps[MAX_PATH], cmd[600];
    GetSystemDirectoryW(ps, MAX_PATH);
    wcscat(ps, L"\\WindowsPowerShell\\v1.0\\powershell.exe");
    swprintf(cmd, 600, L"\"%s\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \""
             L"try { Get-NetAdapter -InterfaceIndex %lu -ErrorAction Stop | %s-NetAdapterBinding -ComponentID %s -ErrorAction Stop; exit 0 } catch { exit 1 }\"",
             ps, idx, on ? L"Enable" : L"Disable", component);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(ps, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return GetLastError();
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return code ? ERROR_GEN_FAILURE : NO_ERROR;
}

// Switches the whole adapter on or off (Device Manager's Enable/Disable), with Windows' own cmdlet.
static DWORD setAdapter(DWORD idx, BOOL on) {
    wchar_t ps[MAX_PATH], cmd[600];
    GetSystemDirectoryW(ps, MAX_PATH);
    wcscat(ps, L"\\WindowsPowerShell\\v1.0\\powershell.exe");
    swprintf(cmd, 600, L"\"%s\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \""
             L"try { Get-NetAdapter -InterfaceIndex %lu -ErrorAction Stop | %s-NetAdapter -Confirm:$false -ErrorAction Stop; exit 0 } catch { exit 1 }\"",
             ps, idx, on ? L"Enable" : L"Disable");
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(ps, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return GetLastError();
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return code ? ERROR_GEN_FAILURE : NO_ERROR;
}

// After switching an adapter on: wait (up to 15 s) until its IPv4 or IPv6 interface exists, so metrics can be set.
static void waitForInterface(NET_LUID luid) {
    for (int i = 0; i < 60; i++) {
        MIB_IPINTERFACE_ROW r;
        InitializeIpInterfaceEntry(&r);
        r.Family = AF_INET;
        r.InterfaceLuid = luid;
        if (GetIpInterfaceEntry(&r) == NO_ERROR) return;
        r.Family = AF_INET6;
        if (GetIpInterfaceEntry(&r) == NO_ERROR) return;
        Sleep(250);
    }
}

static DWORD findIndex(NET_LUID luid) {
    NET_IFINDEX idx = 0;
    return ConvertInterfaceLuidToIndex(&luid, &idx) == NO_ERROR ? idx : 0;
}

static int applyMain(const wchar_t* spec, const wchar_t* prefer) {
    DWORD first = NO_ERROR;
    wchar_t buf[2048];
    lstrcpynW(buf, spec ? spec : L"", 2048);
    wchar_t* ctx = NULL;
    for (wchar_t* item = wcstok(buf, L";", &ctx); item; item = wcstok(NULL, L";", &ctx)) {
        wchar_t* f[6] = { 0 };
        wchar_t* c2 = NULL;
        int n = 0;
        for (wchar_t* t = wcstok(item, L",", &c2); t && n < 6; t = wcstok(NULL, L",", &c2)) f[n++] = t;
        if (n != 6) { if (!first) first = ERROR_INVALID_PARAMETER; continue; }
        NET_LUID luid;
        luid.Value = _wcstoui64(f[0], NULL, 16);
        DWORD idx = findIndex(luid);
        if (!idx) { if (!first) first = ERROR_NOT_FOUND; continue; }
        wchar_t en = f[5][0];
        DWORD e;
        if (en == L'0') {                                            // switching off: nothing else matters
            if ((e = setAdapter(idx, FALSE)) && !first) first = e;
            continue;
        }
        if (en == L'1') {
            if ((e = setAdapter(idx, TRUE)) && !first) first = e;
            waitForInterface(luid);
        }
        BOOL on4 = f[3][0] == L'1', on6 = f[4][0] == L'1', off4 = f[3][0] == L'0', off6 = f[4][0] == L'0';
        // turn protocols on before setting their metrics, and off after
        if (on4 && (e = setBinding(idx, L"ms_tcpip", TRUE)) && !first) first = e;
        if (on6 && (e = setBinding(idx, L"ms_tcpip6", TRUE)) && !first) first = e;
        for (int fam = 0; fam < 2; fam++) {                       // f[1] = IPv4's metric, f[2] = IPv6's
            const wchar_t* m = f[1 + fam];
            if (m[0] == L'-') continue;
            BOOL useAuto = m[0] == L'a';
            ULONG v = useAuto ? 0 : (ULONG)wcstoul(m, NULL, 10);
            if (!useAuto && (v < 1 || v > 9999)) { if (!first) first = ERROR_INVALID_PARAMETER; continue; }
            if ((e = setMetric(luid, fam ? AF_INET6 : AF_INET, useAuto, v)) && !first) first = e;
        }
        if (off4 && (e = setBinding(idx, L"ms_tcpip", FALSE)) && !first) first = e;
        if (off6 && (e = setBinding(idx, L"ms_tcpip6", FALSE)) && !first) first = e;
    }
    if (prefer && (prefer[0] == L'0' || prefer[0] == L'1')) {
        DWORD v = readDisabledComponents();
        DWORD nv = prefer[0] == L'1' ? (v | 0x20) : (v & ~0x20u);
        if (nv != v) {
            LSTATUS r;
            if (nv) r = RegSetKeyValueW(HKEY_LOCAL_MACHINE, TCPIP6_KEY, L"DisabledComponents", REG_DWORD, &nv, sizeof nv);
            else r = RegDeleteKeyValueW(HKEY_LOCAL_MACHINE, TCPIP6_KEY, L"DisabledComponents");
            if (r != ERROR_SUCCESS && !first) first = (DWORD)r;
        }
    }
    return (int)first;
}

// The command line for the elevated copy: only the adapters with something to change.
static void buildApplyArgs(wchar_t* out, int cch) {
    int n = swprintf(out, cch, L"--apply=");
    for (int i = 0; i < g_nad; i++) {
        const Adapter* a = &g_ad[i];
        BOOL live = a->on && a->pOn;
        BOOL mc[2] = { live && metricChangedF(a, 0), live && metricChangedF(a, 1) };
        BOOL c4 = live && a->pBind4 != a->bind4, c6 = live && a->pBind6 != a->bind6;
        BOOL ce = a->pOn != a->on;
        if (!mc[0] && !mc[1] && !c4 && !c6 && !ce) continue;
        wchar_t m[2][16];
        for (int f = 0; f < 2; f++) {
            if (!mc[f]) wcscpy(m[f], L"-");
            else if (a->pAuto[f]) wcscpy(m[f], L"a");
            else swprintf(m[f], 16, L"%lu", a->pMetric[f]);
        }
        n += swprintf(out + n, cch - n, L"%llx,%s,%s,%c,%c,%c;", a->luid.Value, m[0], m[1],
                      c4 ? (a->pBind4 ? L'1' : L'0') : L'-', c6 ? (a->pBind6 ? L'1' : L'0') : L'-',
                      ce ? (a->pOn ? L'1' : L'0') : L'-');
    }
    swprintf(out + n, cch - n, L" --prefer4=%c", g_pPrefer4 != g_prefer4 ? (g_pPrefer4 ? L'1' : L'0') : L'-');
}

// Would Apply leave the PC without any internet protocol on any adapter?
static BOOL leavesNothing(void) {
    if (!g_nad) return FALSE;
    for (int i = 0; i < g_nad; i++) if (g_ad[i].pOn && (g_ad[i].pBind4 || g_ad[i].pBind6)) return FALSE;
    return TRUE;
}
