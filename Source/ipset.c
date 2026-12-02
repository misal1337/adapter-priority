// An adapter's own IP settings, as Settings' "Edit IP settings" and "DNS server assignment": IPv4 from DHCP
// or typed in, IPv6 automatic or typed in, and DNS servers from the network, a public provider or typed in,
// with DNS over HTTPS (Windows 11). Reading needs no rights; the elevated copy (--ipset) makes the changes.
//
//   --ipset=<luid hex> --v4=-|dhcp|static,<ip>,<mask>,<gateway> --v6=-|auto|static,<ip>,<prefix>,<gateway>
//   --dns=-|auto|<server>,<server>... --enc=0|1|2 --tmpl=<https://... or empty>
// "-" leaves that part alone. Every address is checked again here; only numbers and checked addresses reach
// netsh, which is given the interface index, never a name.

typedef struct { const wchar_t *key, *title, *v4[2], *v6[2], *doh; } DnsProvider;
static const DnsProvider g_prov[] = {
    { L"cloudflare", L"Cloudflare", { L"1.1.1.1", L"1.0.0.1" }, { L"2606:4700:4700::1111", L"2606:4700:4700::1001" }, L"https://cloudflare-dns.com/dns-query" },
    { L"google", L"Google", { L"8.8.8.8", L"8.8.4.4" }, { L"2001:4860:4860::8888", L"2001:4860:4860::8844" }, L"https://dns.google/dns-query" },
    { L"quad9", L"Quad9", { L"9.9.9.9", L"149.112.112.112" }, { L"2620:fe::fe", L"2620:fe::9" }, L"https://dns.quad9.net/dns-query" },
    { L"opendns", L"OpenDNS", { L"208.67.222.222", L"208.67.220.220" }, { L"2620:119:35::35", L"2620:119:53::53" }, L"https://doh.opendns.com/dns-query" },
    { L"adguard", L"AdGuard", { L"94.140.14.14", L"94.140.15.15" }, { L"2a10:50c0::ad1:ff", L"2a10:50c0::ad2:ff" }, L"https://dns.adguard-dns.com/dns-query" },
};
#define N_PROV ((int)(sizeof g_prov / sizeof g_prov[0]))

// ---------- addresses ----------
static void trimW(wchar_t* s) {
    size_t n = wcslen(s), i = 0;
    while (n && iswspace(s[n - 1])) s[--n] = 0;
    while (s[i] && iswspace(s[i])) i++;
    if (i) memmove(s, s + i, (n - i + 1) * sizeof(wchar_t));
}
static BOOL parse4(const wchar_t* s, IN_ADDR* a) { return s && *s && InetPtonW(AF_INET, s, a) == 1; }
static BOOL parse6(const wchar_t* s, IN6_ADDR* a) { return s && *s && InetPtonW(AF_INET6, s, a) == 1; }
static BOOL isAddr(const wchar_t* s) { IN_ADDR a; IN6_ADDR b; return parse4(s, &a) || parse6(s, &b); }
static void str4(const IN_ADDR* a, wchar_t* out) { InetNtopW(AF_INET, (void*)a, out, 48); }
static void str6(const IN6_ADDR* a, wchar_t* out) { InetNtopW(AF_INET6, (void*)a, out, 64); }
// The same address however it was written (2606:4700:4700:0::1111 = 2606:4700:4700::1111).
static BOOL sameAddr6s(const wchar_t* x, const wchar_t* y) {
    IN_ADDR a, b; IN6_ADDR c, d;
    if (parse4(x, &a) && parse4(y, &b)) return a.s_addr == b.s_addr;
    if (parse6(x, &c) && parse6(y, &d)) return !memcmp(&c, &d, sizeof c);
    return FALSE;
}

// The DNS over HTTPS address of a server one of the providers runs, or NULL.
static const wchar_t* knownDoH(const wchar_t* s) {
    for (int p = 0; p < N_PROV; p++)
        for (int k = 0; k < 2; k++)
            if (sameAddr6s(s, g_prov[p].v4[k]) || sameAddr6s(s, g_prov[p].v6[k])) return g_prov[p].doh;
    return NULL;
}

// Checks a typed-in IPv4 setting and writes it out tidily. The address may carry "/24"; the mask may be
// written as 255.255.255.0, 24 or /24. Returns NULL, or what's wrong.
static const wchar_t* check4(const wchar_t* ipIn, const wchar_t* maskIn, const wchar_t* gwIn, wchar_t* ip, wchar_t* mask, wchar_t* gw) {
    static wchar_t msg[160];
    wchar_t a[64], m[64], g[64];
    lstrcpynW(a, ipIn, 64); lstrcpynW(m, maskIn, 64); lstrcpynW(g, gwIn, 64);
    trimW(a); trimW(m); trimW(g);
    wchar_t* sl = wcschr(a, L'/');
    if (sl) { lstrcpynW(m, sl + 1, 64); *sl = 0; trimW(a); }
    IN_ADDR h;
    if (!parse4(a, &h)) return L"Enter an IPv4 address, like 192.168.1.50.";
    ULONG hv = ntohl(h.s_addr);
    if (hv == 0 || (hv >> 24) == 127 || (hv >> 28) >= 14) { swprintf(msg, 160, L"%s can't be an adapter's address.", a); return msg; }
    ULONG mv;
    const wchar_t* mt = m[0] == L'/' ? m + 1 : m;
    BOOL digits = *mt != 0;
    for (const wchar_t* c = mt; *c; c++) if (!iswdigit(*c)) digits = FALSE;
    if (digits) {
        int n = _wtoi(mt);
        if (n < 1 || n > 32) return L"A prefix length is from 1 to 32.";
        mv = n == 32 ? 0xFFFFFFFFUL : ~(0xFFFFFFFFUL >> n);
    } else {
        IN_ADDR mi;
        if (!parse4(m, &mi)) return L"Enter a subnet mask, like 255.255.255.0.";
        mv = ntohl(mi.s_addr);
        if (!mv || (~mv & (~mv + 1))) { swprintf(msg, 160, L"%s is not a subnet mask.", m); return msg; }   // ones, then zeros
    }
    ULONG net = hv & mv, bc = net | ~mv;
    if (mv != 0xFFFFFFFFUL && mv != 0xFFFFFFFEUL && (hv == net || hv == bc)) { swprintf(msg, 160, L"%s is the subnet's own address, not a host's.", a); return msg; }
    gw[0] = 0;
    if (g[0]) {
        IN_ADDR gi;
        if (!parse4(g, &gi)) return L"Enter the gateway as an IPv4 address, or leave it empty.";
        ULONG gv = ntohl(gi.s_addr);
        if (gv == hv) return L"The gateway can't be the adapter's own address.";
        if ((gv & mv) != net) { swprintf(msg, 160, L"The gateway %s is not in the subnet of %s.", g, a); return msg; }
        str4(&gi, gw);
    }
    str4(&h, ip);
    IN_ADDR mo; mo.s_addr = htonl(mv);
    str4(&mo, mask);
    return NULL;
}

// The same for IPv6: the address may carry "/64"; the prefix length is 1 to 128 (64 when left empty).
static const wchar_t* check6(const wchar_t* ipIn, const wchar_t* lenIn, const wchar_t* gwIn, wchar_t* ip, int* len, wchar_t* gw) {
    wchar_t a[80], l[16], g[80];
    lstrcpynW(a, ipIn, 80); lstrcpynW(l, lenIn, 16); lstrcpynW(g, gwIn, 80);
    trimW(a); trimW(l); trimW(g);
    wchar_t* sl = wcschr(a, L'/');
    if (sl) { lstrcpynW(l, sl + 1, 16); *sl = 0; trimW(a); }
    IN6_ADDR h;
    if (!parse6(a, &h)) return L"Enter an IPv6 address, like 2001:db8::50.";
    static const BYTE zero[16] = { 0 }, one[16] = { 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1 };
    if (!memcmp(&h, zero, 16) || !memcmp(&h, one, 16) || h.u.Byte[0] == 0xFF) return L"That can't be an adapter's IPv6 address.";
    if (h.u.Byte[0] == 0xFE && (h.u.Byte[1] & 0xC0) == 0x80) return L"Windows makes the link-local (fe80::) address itself. Enter a global or ULA address.";
    const wchar_t* lt = l[0] == L'/' ? l + 1 : l;
    int n = lt[0] ? _wtoi(lt) : 64;
    for (const wchar_t* c = lt; *c; c++) if (!iswdigit(*c)) n = -1;
    if (n < 1 || n > 128) return L"An IPv6 prefix length is from 1 to 128 (usually 64).";
    gw[0] = 0;
    if (g[0]) {
        IN6_ADDR gi;
        if (!parse6(g, &gi)) return L"Enter the IPv6 gateway as an address (often fe80::1), or leave it empty.";
        if (!memcmp(&gi, zero, 16) || gi.u.Byte[0] == 0xFF) return L"That can't be a gateway.";
        if (!memcmp(&gi, &h, 16)) return L"The gateway can't be the adapter's own address.";
        str6(&gi, gw);
    }
    str6(&h, ip);
    *len = n;
    return NULL;
}

// ---------- the DNS settings API (netioapi.h; version 3 with DNS over HTTPS is Windows 11) ----------
#define DNSF_IPV6       0x0001
#define DNSF_NAMESERVER 0x0002
#define DNSF_DOH        0x1000
#define DOH_ENABLE_AUTO 0x1                  // use the template Windows knows for the server
#define DOH_ENABLE      0x2                  // use the template given
#define DOH_FALLBACK    0x4                  // plain DNS when HTTPS fails
typedef struct { PWSTR tmpl; ULONG64 flags; } DohSettings;
typedef struct { ULONG version, index; int type; DohSettings* doh; } DnsServerProp;
typedef struct {
    ULONG version; ULONG64 flags; PWSTR domain, nameServer, searchList;
    ULONG registrationEnabled, registerAdapterName, enableLLMNR, queryAdapterName;
    PWSTR profileNameServer; ULONG disableUnconstrainedQueries; PWSTR supplementalSearchList;
    ULONG cServerProperties; DnsServerProp* serverProperties;
    ULONG cProfileServerProperties; DnsServerProp* profileServerProperties;
} DnsIfSettings;
typedef DWORD (WINAPI *PFN_SetIfDns)(GUID, const DnsIfSettings*);
typedef DWORD (WINAPI *PFN_GetIfDns)(GUID, DnsIfSettings*);
typedef void (WINAPI *PFN_FreeIfDns)(DnsIfSettings*);

static DWORD winBuild(void) {
    typedef LONG (WINAPI *PFN_RtlGetVersion)(OSVERSIONINFOW*);
    PFN_RtlGetVersion rgv = (PFN_RtlGetVersion)(void*)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    OSVERSIONINFOW v = { sizeof v };
    if (rgv) rgv(&v);
    return v.dwBuildNumber;
}
static BOOL dohSupported(void) { return winBuild() >= 22000; }

// ---------- reading ----------
typedef struct {
    BOOL found, has4, has6;                  // the adapter, and whether IPv4 / IPv6 run on it
    BOOL dhcp4;
    wchar_t ip4[48], mask4[48], gw4[48];     // what it has now, from DHCP or typed in
    BOOL manual6;                            // it has a typed-in IPv6 address
    wchar_t ip6[64], gw6[64]; int len6;      // the typed-in one (gw6: a typed-in default route)
    wchar_t now6[64];                        // a global address it has now
    wchar_t dnsNow[400];                     // the servers it uses now, either family
    int n4, n6; wchar_t dns4[4][48], dns6[4][64];   // typed-in servers
    int enc;                                 // 0 plain, 1 encrypted only, 2 encrypted with fallback
    wchar_t tmpl[200];                       // a template typed in for a server no provider runs
} IpConf;

static BOOL famUp(NET_LUID luid, ADDRESS_FAMILY fam) {
    MIB_IPINTERFACE_ROW r;
    InitializeIpInterfaceEntry(&r);
    r.Family = fam;
    r.InterfaceLuid = luid;
    return GetIpInterfaceEntry(&r) == NO_ERROR;
}

static void splitServers(const wchar_t* list, BOOL v6, IpConf* c) {
    wchar_t buf[400];
    lstrcpynW(buf, list ? list : L"", 400);
    wchar_t* ctx = NULL;
    for (wchar_t* t = wcstok(buf, L", ", &ctx); t; t = wcstok(NULL, L", ", &ctx)) {
        if (v6 && c->n6 < 4) { IN6_ADDR a; if (parse6(t, &a)) str6(&a, c->dns6[c->n6++]); }
        else if (!v6 && c->n4 < 4) { IN_ADDR a; if (parse4(t, &a)) str4(&a, c->dns4[c->n4++]); }
    }
}

static void readDnsSettings(NET_LUID luid, IpConf* c) {
    GUID g;
    if (ConvertInterfaceLuidToGuid(&luid, &g) != NO_ERROR) return;
    PFN_GetIfDns get = (PFN_GetIfDns)sysProc(L"iphlpapi.dll", "GetInterfaceDnsSettings");
    PFN_FreeIfDns fre = (PFN_FreeIfDns)sysProc(L"iphlpapi.dll", "FreeInterfaceDnsSettings");
    if (!get || !fre) return;
    BOOL v3 = dohSupported();
    for (int f = 0; f < 2; f++) {
        DnsIfSettings s;
        memset(&s, 0, sizeof s);
        s.version = v3 ? 3 : 1;
        s.flags = f ? DNSF_IPV6 : 0;
        if (get(g, &s) != NO_ERROR) continue;
        splitServers(s.nameServer, f, c);
        if (v3)
            for (ULONG k = 0; k < s.cServerProperties; k++) {
                const DnsServerProp* p = &s.serverProperties[k];
                if (p->type != 1 || !p->doh || !(p->doh->flags & (DOH_ENABLE | DOH_ENABLE_AUTO))) continue;
                c->enc = (p->doh->flags & DOH_FALLBACK) ? 2 : 1;
                if ((p->doh->flags & DOH_ENABLE) && p->doh->tmpl && p->doh->tmpl[0] && !c->tmpl[0]) {
                    BOOL prov = FALSE;
                    for (int q = 0; q < N_PROV; q++) if (!_wcsicmp(p->doh->tmpl, g_prov[q].doh)) prov = TRUE;
                    if (!prov) lstrcpynW(c->tmpl, p->doh->tmpl, 200);
                }
            }
        fre(&s);
    }
}

static BOOL ipRead(NET_LUID luid, IpConf* c) {
    memset(c, 0, sizeof *c);
    ULONG cb = 32 * 1024;
    IP_ADAPTER_ADDRESSES* buf = NULL;
    for (int t = 0; t < 4; t++) {
        free(buf);
        buf = (IP_ADAPTER_ADDRESSES*)malloc(cb);
        if (!buf) return FALSE;
        ULONG r = GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST, NULL, buf, &cb);
        if (r == NO_ERROR) break;
        if (r != ERROR_BUFFER_OVERFLOW) { free(buf); return FALSE; }
    }
    for (IP_ADAPTER_ADDRESSES* p = buf; p; p = p->Next) {
        if (p->Luid.Value != luid.Value) continue;
        c->found = TRUE;
        c->dhcp4 = (p->Flags & IP_ADAPTER_DHCP_ENABLED) != 0;
        for (IP_ADAPTER_UNICAST_ADDRESS* u = p->FirstUnicastAddress; u; u = u->Next) {
            const SOCKADDR* sa = u->Address.lpSockaddr;
            if (sa->sa_family == AF_INET && !c->ip4[0]) {
                str4(&((const SOCKADDR_IN*)sa)->sin_addr, c->ip4);
                ULONG m = 0;
                ConvertLengthToIpv4Mask(u->OnLinkPrefixLength, &m);
                IN_ADDR mi; mi.s_addr = m;
                str4(&mi, c->mask4);
            } else if (sa->sa_family == AF_INET6) {
                const IN6_ADDR* a = &((const SOCKADDR_IN6*)sa)->sin6_addr;
                if (u->PrefixOrigin == IpPrefixOriginManual && !c->manual6) {
                    c->manual6 = TRUE;
                    str6(a, c->ip6);
                    c->len6 = u->OnLinkPrefixLength;
                } else if ((a->u.Byte[0] & 0xE0) == 0x20 && !c->now6[0]) str6(a, c->now6);
            }
        }
        for (IP_ADAPTER_GATEWAY_ADDRESS* g = p->FirstGatewayAddress; g; g = g->Next)
            if (g->Address.lpSockaddr->sa_family == AF_INET && !c->gw4[0]) str4(&((const SOCKADDR_IN*)g->Address.lpSockaddr)->sin_addr, c->gw4);
        int n = 0;
        for (int pass = 0; pass < 2; pass++)                    // IPv4 servers first
            for (IP_ADAPTER_DNS_SERVER_ADDRESS* d = p->FirstDnsServerAddress; d; d = d->Next) {
                const SOCKADDR* sa = d->Address.lpSockaddr;
                wchar_t s[64] = L"";
                if (pass == 0 && sa->sa_family == AF_INET) str4(&((const SOCKADDR_IN*)sa)->sin_addr, s);
                if (pass == 1 && sa->sa_family == AF_INET6) {
                    str6(&((const SOCKADDR_IN6*)sa)->sin6_addr, s);
                    if (!wcsncmp(s, L"fec0:0:0:ffff::", 15)) s[0] = 0;    // Windows' placeholder when there is none
                }
                if (s[0] && n < 380) n += swprintf(c->dnsNow + n, 400 - n, L"%s%s", n ? L", " : L"", s);
            }
        break;
    }
    free(buf);
    if (!c->found) return FALSE;
    c->has4 = famUp(luid, AF_INET);
    c->has6 = famUp(luid, AF_INET6);
    if (c->manual6) {                                            // its typed-in IPv6 gateway: a manual default route
        PMIB_IPFORWARD_TABLE2 t = NULL;
        if (GetIpForwardTable2(AF_INET6, &t) == NO_ERROR) {
            for (ULONG i = 0; i < t->NumEntries; i++) {
                const MIB_IPFORWARD_ROW2* r = &t->Table[i];
                if (r->InterfaceLuid.Value == luid.Value && r->DestinationPrefix.PrefixLength == 0 && r->Protocol == MIB_IPPROTO_NETMGMT) {
                    str6(&r->NextHop.Ipv6.sin6_addr, c->gw6);
                    break;
                }
            }
            FreeMibTable(t);
        }
    }
    readDnsSettings(luid, c);
    return TRUE;
}

// ---------- changing (elevated) ----------
#define IPSET_ERR_V4    1001                 // netsh refused the IPv4 address
#define IPSET_ERR_V6    1002                 // or the IPv6 address
#define IPSET_ERR_GW6   1003                 // or the IPv6 gateway

static DWORD runNetsh(const wchar_t* args) {
    wchar_t exe[MAX_PATH], cmd[1024];
    GetSystemDirectoryW(exe, MAX_PATH);
    wcscat(exe, L"\\netsh.exe");
    swprintf(cmd, 1024, L"\"%s\" %s", exe, args);
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return GetLastError();
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, 60000);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return code;
}

// Removes the IPv6 addresses and default routes typed in earlier, leaving what the router hands out.
static void clearManual6(NET_LUID luid, DWORD idx) {
    wchar_t a[64], cmd[300];
    PMIB_UNICASTIPADDRESS_TABLE ut = NULL;
    if (GetUnicastIpAddressTable(AF_INET6, &ut) == NO_ERROR) {
        for (ULONG i = 0; i < ut->NumEntries; i++) {
            const MIB_UNICASTIPADDRESS_ROW* r = &ut->Table[i];
            if (r->InterfaceLuid.Value != luid.Value || r->PrefixOrigin != IpPrefixOriginManual) continue;
            str6(&r->Address.Ipv6.sin6_addr, a);
            swprintf(cmd, 300, L"interface ipv6 delete address interface=%lu address=%s", idx, a);
            runNetsh(cmd);
        }
        FreeMibTable(ut);
    }
    PMIB_IPFORWARD_TABLE2 ft = NULL;
    if (GetIpForwardTable2(AF_INET6, &ft) == NO_ERROR) {
        for (ULONG i = 0; i < ft->NumEntries; i++) {
            const MIB_IPFORWARD_ROW2* r = &ft->Table[i];
            if (r->InterfaceLuid.Value != luid.Value || r->DestinationPrefix.PrefixLength != 0 || r->Protocol != MIB_IPPROTO_NETMGMT) continue;
            str6(&r->NextHop.Ipv6.sin6_addr, a);
            swprintf(cmd, 300, L"interface ipv6 delete route ::/0 interface=%lu nexthop=%s", idx, a);
            runNetsh(cmd);
        }
        FreeMibTable(ft);
    }
}

// Gives one family of the adapter these servers (none: from the network), encrypted or not.
static DWORD setDns(GUID g, BOOL v6, wchar_t servers[][64], int n, int enc, const wchar_t* tmpl) {
    PFN_SetIfDns set = (PFN_SetIfDns)sysProc(L"iphlpapi.dll", "SetInterfaceDnsSettings");
    if (!set) return ERROR_NOT_SUPPORTED;
    BOOL doh = dohSupported();
    wchar_t list[400] = L"";
    for (int i = 0; i < n; i++) { if (i) wcscat(list, L","); wcscat(list, servers[i]); }
    DnsIfSettings s;
    memset(&s, 0, sizeof s);
    s.version = doh ? 3 : 1;
    s.flags = DNSF_NAMESERVER | (v6 ? DNSF_IPV6 : 0) | (doh ? DNSF_DOH : 0);   // every server's encryption is set, off ones too
    s.nameServer = list;
    DohSettings ds[8];
    DnsServerProp props[8];
    int np = 0;
    if (doh && enc)
        for (int i = 0; i < n && np < 8; i++) {
            const wchar_t* t = knownDoH(servers[i]);
            if (!t && tmpl && tmpl[0]) t = tmpl;
            ds[np].tmpl = (PWSTR)t;
            ds[np].flags = (t ? DOH_ENABLE : DOH_ENABLE_AUTO) | (enc == 2 ? DOH_FALLBACK : 0);
            props[np].version = 1; props[np].index = (ULONG)i; props[np].type = 1; props[np].doh = &ds[np];
            np++;
        }
    if (np) { s.cServerProperties = (ULONG)np; s.serverProperties = props; }
    return set(g, &s);
}

// --v4=static,<ip>,<mask>,<gw>: the fields, empty ones kept.
static int splitArgs(wchar_t* s, wchar_t** out, int max) {
    int n = 0;
    while (n < max) {
        out[n++] = s;
        wchar_t* c = wcschr(s, L',');
        if (!c) break;
        *c = 0;
        s = c + 1;
    }
    return n;
}

static int ipsetMain(const wchar_t* luidHex, const wchar_t* v4, const wchar_t* v6, const wchar_t* dns, const wchar_t* encS, const wchar_t* tmpl) {
    NET_LUID luid;
    luid.Value = _wcstoui64(luidHex, NULL, 16);
    NET_IFINDEX idx = 0;
    if (ConvertInterfaceLuidToIndex(&luid, &idx) != NO_ERROR || !idx) return ERROR_NOT_FOUND;
    GUID g;
    if (ConvertInterfaceLuidToGuid(&luid, &g) != NO_ERROR) return ERROR_NOT_FOUND;
    wchar_t buf[400], cmd[600], ip[64], mask[48], gw[64];
    wchar_t* f[5];
    DWORD first = NO_ERROR;

    if (v4 && v4[0] && v4[0] != L'-') {
        lstrcpynW(buf, v4, 400);
        int n = splitArgs(buf, f, 5);
        if (!wcscmp(f[0], L"dhcp")) swprintf(cmd, 600, L"interface ipv4 set address name=%lu source=dhcp", idx);
        else if (!wcscmp(f[0], L"static") && n == 4 && !check4(f[1], f[2], f[3], ip, mask, gw))
            swprintf(cmd, 600, L"interface ipv4 set address name=%lu source=static address=%s mask=%s gateway=%s", idx, ip, mask, gw[0] ? gw : L"none");
        else return ERROR_INVALID_PARAMETER;
        if (runNetsh(cmd)) first = IPSET_ERR_V4;
    }
    if (v6 && v6[0] && v6[0] != L'-') {
        lstrcpynW(buf, v6, 400);
        int n = splitArgs(buf, f, 5), len = 64;
        BOOL st = !wcscmp(f[0], L"static");
        if (st && (n != 4 || check6(f[1], f[2], f[3], ip, &len, gw))) return ERROR_INVALID_PARAMETER;
        if (!st && wcscmp(f[0], L"auto")) return ERROR_INVALID_PARAMETER;
        clearManual6(luid, idx);
        if (st) {
            swprintf(cmd, 600, L"interface ipv6 add address interface=%lu address=%s/%d", idx, ip, len);
            if (runNetsh(cmd) && !first) first = IPSET_ERR_V6;
            if (gw[0]) {
                swprintf(cmd, 600, L"interface ipv6 add route ::/0 interface=%lu nexthop=%s", idx, gw);
                if (runNetsh(cmd) && !first) first = IPSET_ERR_GW6;
            }
        }
    }
    if (dns && dns[0] && dns[0] != L'-') {
        wchar_t s4[8][64], s6[8][64];
        int n4 = 0, n6 = 0;
        if (wcscmp(dns, L"auto")) {
            lstrcpynW(buf, dns, 400);
            wchar_t* ctx = NULL;
            for (wchar_t* t = wcstok(buf, L",", &ctx); t; t = wcstok(NULL, L",", &ctx)) {
                IN_ADDR a; IN6_ADDR b;
                if (parse4(t, &a) && n4 < 8) str4(&a, s4[n4++]);
                else if (parse6(t, &b) && n6 < 8) str6(&b, s6[n6++]);
                else return ERROR_INVALID_PARAMETER;
            }
        }
        int enc = encS ? _wtoi(encS) : 0;
        if (enc < 0 || enc > 2) enc = 0;
        const wchar_t* tp = tmpl && !wcsncmp(tmpl, L"https://", 8) && !wcspbrk(tmpl, L" \"',;") ? tmpl : NULL;
        DWORD e;
        if (famUp(luid, AF_INET) && (e = setDns(g, FALSE, s4, n4, enc, tp)) && !first) first = e;
        if (famUp(luid, AF_INET6) && (e = setDns(g, TRUE, s6, n6, enc, tp)) && !first) first = e;
    }
    return (int)first;
}
