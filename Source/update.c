// Updates: the app asks GitHub for the newest release of this app by itself, 10 seconds after it starts and every
// 6 hours (a failed check, e.g. with the network not up yet, is retried after 2 minutes, then less often), and the
// button in the top card asks at once. If it's newer, the button lights up; pressing it downloads it, checks it
// against the SHA-256 GitHub publishes for the file, puts it in place of this exe (this one is renamed to .old,
// which a running exe allows) and starts it. Where the folder can't be written to, the release page opens
// instead. Nothing is installed without a press. Builds made with NO_UPDATES leave all of this out.

#ifndef NO_UPDATES
#include "version.h"
#define UPD_REPO   L"misal1337/adapter-priority"
#define UPD_ASSET  "Adapter.Priority.exe"
#define WM_APP_UPD (WM_APP + 3)
#define TIMER_UPD       7                     // every 6 hours
#define TIMER_UPD_SOON  8                     // once: 10 s after start, or a retry after a failed check
#define UPD_EVERY_MS    (6 * 60 * 60 * 1000)
#define UPD_RETRY_MS    (2 * 60 * 1000)
#define UPD_RETRY_MAX   (30 * 60 * 1000)
#define UPD_WIDEN2(x) L##x
#define UPD_WIDEN(x) UPD_WIDEN2(x)
#define UPD_VER UPD_WIDEN(VER_STR)              // L"1.0"

enum { UPD_IDLE, UPD_CHECKING, UPD_CURRENT, UPD_AVAILABLE, UPD_DOWNLOADING, UPD_FAILED };
static volatile LONG g_upd = UPD_IDLE;
static wchar_t g_updTag[32];                 // "v1.1"
static wchar_t g_updUrl[400];                // the exe's download address
static char    g_updSha[65];                 // its SHA-256 in hex, "" if GitHub gave none
static wchar_t g_updMsg[300];                // what to say in the status line when the work is done
static volatile LONG g_updQuiet;             // the check running now was started by the app, not the button
static UINT    g_updRetry = UPD_RETRY_MS;    // the wait before the next try after a failed automatic check

static void exePath(wchar_t* out) { GetModuleFileNameW(NULL, out, MAX_PATH); }

// "v1.12" -> 1, 12 (FALSE if it isn't a version)
static BOOL parseVer(const wchar_t* tag, int* ma, int* mi) {
    if (*tag == L'v' || *tag == L'V') tag++;
    wchar_t* e;
    *ma = (int)wcstol(tag, &e, 10);
    if (e == tag || *e != L'.') return FALSE;
    *mi = (int)wcstol(e + 1, NULL, 10);
    return TRUE;
}

// The value of "key" in the JSON text from p on (a string), into out. NULL if not found before end.
static const char* jsonStrAfter(const char* p, const char* end, const char* key, char* out, int cch) {
    char pat[48];
    snprintf(pat, sizeof pat, "\"%s\"", key);
    const char* k = strstr(p, pat);
    if (!k || (end && k > end)) return NULL;
    k = strchr(k + strlen(pat), ':');
    if (!k) return NULL;
    while (*++k == ' ');
    if (*k != '"') return NULL;
    int n = 0;
    for (k++; *k && *k != '"' && n < cch - 1; k++) out[n++] = *k;
    out[n] = 0;
    return k;
}

static DWORD WINAPI updCheckThread(LPVOID p) {
    (void)p;
    char* js = runCurl(L"-L -H \"Accept: application/vnd.github+json\" https://api.github.com/repos/" UPD_REPO L"/releases/latest", NULL);
    LONG st = UPD_FAILED;
    wcscpy(g_updMsg, L"Couldn't reach GitHub to check for updates. Try again later.");
    char tag[32] = "", url[400] = "", dig[80] = "";
    if (js && jsonStrAfter(js, NULL, "tag_name", tag, 32)) {
        // the exe among the release's files: in its entry, "digest" comes after its name and before its
        // "browser_download_url", which ends the entry
        const char* a = strstr(js, "\"name\":\"" UPD_ASSET "\"");
        if (!a) a = strstr(js, "\"name\": \"" UPD_ASSET "\"");
        if (a) {
            const char* u = strstr(a, "\"browser_download_url\"");
            if (u) jsonStrAfter(a, u, "digest", dig, 80);
            // the download: the asset's own API address (its "url", which opens its entry, before the name). It is
            // unique to this upload; the browser address of a re-released tag can serve the old file from a cache
            const char* k = NULL;
            for (const char* q = js; (q = strstr(q, "\"url\":")) && q < a; q++) k = q;
            if (k) jsonStrAfter(k, NULL, "url", url, 400);
            if (!strstr(url, "/releases/assets/")) jsonStrAfter(a, NULL, "browser_download_url", url, 400);
        }
        MultiByteToWideChar(CP_UTF8, 0, tag, -1, g_updTag, 32);
        int ma, mi;
        if (!parseVer(g_updTag, &ma, &mi)) wcscpy(g_updMsg, L"GitHub's answer didn't name a version. Try again later.");
        else if (ma > VER_MAJOR || (ma == VER_MAJOR && mi > VER_MINOR)) {
            if (!url[0]) wcscpy(g_updMsg, L"A newer version is out, but its download wasn't found. Try again later.");
            else {
                MultiByteToWideChar(CP_UTF8, 0, url, -1, g_updUrl, 400);
                g_updSha[0] = 0;
                if (!strncmp(dig, "sha256:", 7) && strlen(dig + 7) == 64) strcpy(g_updSha, dig + 7);
                swprintf(g_updMsg, 300, L"Adapter Priority %s is available (this is v" UPD_VER L"). Press the update button "
                         L"to download and install it; the app restarts by itself.", g_updTag);
                st = UPD_AVAILABLE;
            }
        } else {
            wcscpy(g_updMsg, L"Adapter Priority is up to date (v" UPD_VER L").");
            st = UPD_CURRENT;
        }
    }
    free(js);
    InterlockedExchange(&g_upd, st);
    if (g_notify) PostMessageW(g_notify, WM_APP_UPD, 0, 0);
    return 0;
}

// The file's SHA-256 in lower-case hex.
static BOOL fileSha256(const wchar_t* path, char* hex) {
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hh = NULL;
    BOOL ok = FALSE;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) return FALSE;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 && BCryptCreateHash(alg, &hh, NULL, 0, NULL, 0, 0) == 0) {
        static BYTE buf[1 << 16];
        DWORD got;
        ok = TRUE;
        while (ReadFile(f, buf, sizeof buf, &got, NULL) && got) if (BCryptHashData(hh, buf, got, 0)) { ok = FALSE; break; }
        BYTE h[32];
        if (ok && BCryptFinishHash(hh, h, 32, 0) == 0) for (int i = 0; i < 32; i++) sprintf(hex + i * 2, "%02x", h[i]);
        else ok = FALSE;
    }
    if (hh) BCryptDestroyHash(hh);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    return ok;
}

static void openReleasePage(void) {
    ShellExecuteW(NULL, L"open", L"https://github.com/" UPD_REPO L"/releases/latest", NULL, NULL, SW_SHOWNORMAL);
}

static DWORD WINAPI updDownloadThread(LPVOID p) {
    (void)p;
    wchar_t exe[MAX_PATH], newf[MAX_PATH + 8], oldf[MAX_PATH + 8], args[MAX_PATH + 500];
    exePath(exe);
    swprintf(newf, MAX_PATH + 8, L"%s.new", exe);
    swprintf(oldf, MAX_PATH + 8, L"%s.old", exe);
    LONG st = UPD_FAILED;
    swprintf(args, MAX_PATH + 500, L"-L -H \"Accept: application/octet-stream\" -o \"%s\" -w \"%%{http_code}\" \"%s\"", newf, g_updUrl);
    DWORD code = 1;
    char* out = runCurl(args, &code);
    int http = out ? atoi(out) : 0;
    free(out);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    BOOL got = !code && http == 200 && GetFileAttributesExW(newf, GetFileExInfoStandard, &fa) && fa.nFileSizeLow > 100 * 1024;
    char hex[65] = "";
    if (!got) {
        DeleteFileW(newf);
        openReleasePage();
        swprintf(g_updMsg, 300, L"The download didn't finish here. The release page is open in your browser: download "
                 L"Adapter.Priority.exe from it and replace this one.");
    } else if (g_updSha[0] && (!fileSha256(newf, hex) || _stricmp(hex, g_updSha))) {
        DeleteFileW(newf);
        swprintf(g_updMsg, 300, L"The downloaded file didn't match the fingerprint GitHub publishes for it, so it wasn't used. Try again later.");
    } else {
        DeleteFileW(oldf);
        if (!MoveFileExW(exe, oldf, MOVEFILE_REPLACE_EXISTING)) {
            DeleteFileW(newf);
            openReleasePage();
            swprintf(g_updMsg, 300, L"This folder can't be changed by the app. The release page is open in your browser: download "
                     L"Adapter.Priority.exe from it and replace this one.");
        } else if (!MoveFileExW(newf, exe, MOVEFILE_REPLACE_EXISTING)) {
            MoveFileExW(oldf, exe, MOVEFILE_REPLACE_EXISTING);         // put this one back
            DeleteFileW(newf);
            swprintf(g_updMsg, 300, L"The new version couldn't be put in place. Nothing was changed.");
        } else {
            st = UPD_CURRENT;                                         // the window closes and the new exe starts
            ShellExecuteW(NULL, L"open", exe, L"--updated", NULL, SW_SHOWNORMAL);
            InterlockedExchange(&g_upd, st);
            if (g_notify) PostMessageW(g_notify, WM_CLOSE, 0, 0);
            return 0;
        }
    }
    InterlockedExchange(&g_upd, st);
    if (g_notify) PostMessageW(g_notify, WM_APP_UPD, 0, 0);
    return 0;
}

// The update button was pressed: check, or (once a newer version is known) download and install it.
static void updClicked(void) {
    LONG st = g_upd;
    if (st == UPD_CHECKING && g_updQuiet) {          // the automatic check is running: show its answer
        InterlockedExchange(&g_updQuiet, FALSE);
        wcscpy(g_status, L"Checking for updates…");
        g_statusErr = FALSE;
        g_statusKeep = TRUE;
        return;
    }
    if (st == UPD_CHECKING || st == UPD_DOWNLOADING) return;
    HANDLE t;
    if (st == UPD_AVAILABLE) {
        InterlockedExchange(&g_upd, UPD_DOWNLOADING);
        swprintf(g_status, 400, L"Downloading Adapter Priority %s…", g_updTag);
        t = CreateThread(NULL, 0, updDownloadThread, NULL, 0, NULL);
    } else {
        InterlockedExchange(&g_upd, UPD_CHECKING);
        wcscpy(g_status, L"Checking for updates…");
        t = CreateThread(NULL, 0, updCheckThread, NULL, 0, NULL);
    }
    g_statusErr = FALSE;
    g_statusKeep = TRUE;
    if (t) CloseHandle(t); else InterlockedExchange(&g_upd, UPD_FAILED);
}

// The app's own check (timers): quiet unless a newer version is found. Skipped while one is known or running.
static void updAuto(void) {
    LONG st = g_upd;
    if (st == UPD_CHECKING || st == UPD_DOWNLOADING || st == UPD_AVAILABLE) return;
    InterlockedExchange(&g_updQuiet, TRUE);
    InterlockedExchange(&g_upd, UPD_CHECKING);
    HANDLE t = CreateThread(NULL, 0, updCheckThread, NULL, 0, NULL);
    if (t) CloseHandle(t);
    else { InterlockedExchange(&g_upd, st); InterlockedExchange(&g_updQuiet, FALSE); }
}

// The timers, set when the window is made.
static void updStartTimers(HWND h) {
    SetTimer(h, TIMER_UPD_SOON, 10 * 1000, NULL);
    SetTimer(h, TIMER_UPD, UPD_EVERY_MS, NULL);
}

// A check or download finished (WM_APP_UPD). An automatic check that found nothing new says nothing; a failed one
// is tried again later.
static void updDone(HWND h) {
    if (InterlockedExchange(&g_updQuiet, FALSE) && g_upd != UPD_AVAILABLE) {
        if (g_upd == UPD_FAILED) {
            InterlockedExchange(&g_upd, UPD_IDLE);
            SetTimer(h, TIMER_UPD_SOON, g_updRetry, NULL);
            g_updRetry = min(g_updRetry * 2, UPD_RETRY_MAX);
        } else g_updRetry = UPD_RETRY_MS;
        return;
    }
    g_updRetry = UPD_RETRY_MS;
    wcscpy(g_status, g_updMsg);
    g_statusErr = g_upd == UPD_FAILED;
    g_statusKeep = TRUE;
}

// At start: the exe this one replaced is gone once it has exited; after an update, say so.
static void updAtStart(BOOL updated) {
    wchar_t exe[MAX_PATH], oldf[MAX_PATH + 8];
    exePath(exe);
    swprintf(oldf, MAX_PATH + 8, L"%s.old", exe);
    for (int i = 0; i < 20 && GetFileAttributesW(oldf) != INVALID_FILE_ATTRIBUTES && !DeleteFileW(oldf); i++) Sleep(150);
    if (updated) { wcscpy(g_updMsg, L"Updated to Adapter Priority v" UPD_VER L"."); InterlockedExchange(&g_upd, UPD_CURRENT); }
}
#endif
