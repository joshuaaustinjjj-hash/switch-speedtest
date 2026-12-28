// Internet Speed Test for Nintendo Switch (libnx homebrew, .nro)
// Measures ping, jitter, download and upload using Cloudflare's speed test servers.
// Controls: A = run test, B = cancel a running test, + = quit

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <switch.h>
#include <curl/curl.h>

#define HOST       "speed.cloudflare.com"
#define PING_URL   "https://" HOST "/__down?bytes=0"
#define DL_URL     "https://" HOST "/__down?bytes=25000000"
#define UL_URL     "https://" HOST "/__up"
#define TEST_SECS  10.0                 // each of download / upload runs this long
#define PING_COUNT 10
#define UL_CHUNK   (4 * 1024 * 1024)    // bytes per upload request

#define SAVE_DIR   "sdmc:/switch/speedtest"
#define SAVE_FILE  "sdmc:/switch/speedtest/results.txt"

#define C_RESET  "\x1b[0m"
#define C_RED    "\x1b[31;1m"
#define C_GREEN  "\x1b[32;1m"
#define C_YELLOW "\x1b[33;1m"
#define C_BLUE   "\x1b[34;1m"
#define C_PURPLE "\x1b[35;1m"
#define C_CYAN   "\x1b[36;1m"
#define C_WHITE  "\x1b[37;1m"
#define C_GREY   "\x1b[37m"

// Screen rows
#define ROW_PING  9
#define ROW_DOWN  14
#define ROW_UP    19
#define ROW_MSG   26

static char     ulBuf[UL_CHUNK];        // zeros, sent as upload payload
static PadState pad;
static CURL    *curl;

typedef struct {
    double start, lastDraw;
    double base;        // bytes finished in earlier requests
    double current;     // base + bytes of the request in flight
    bool   upload, cancelled, timeUp;
    int    row;
    const char *colour;
} Xfer;

// ---------- helpers ----------
static double nowSec(void) {
    return (double)armGetSystemTick() / (double)armGetSystemTickFreq();
}

static void at(int col, int row) { printf("\x1b[%d;%dH", row, col); }

static void clearLine(int row) { at(1, row); printf("%79s", ""); }

static void drawBar(int row, double mbps, double secs, const char *colour) {
    // Bar scale: full width = 500 Mbps
    const int width = 40;
    int filled = (int)(mbps / 500.0 * width);
    if (filled > width) filled = width;
    if (filled < 0) filled = 0;
    at(6, row);
    printf("%s[", C_GREY);
    printf("%s", colour);
    for (int i = 0; i < width; i++) putchar(i < filled ? '=' : ' ');
    printf("%s]  %s%7.1f Mbps" C_GREY "   %4.1fs " C_RESET, C_GREY, C_WHITE, mbps, secs);
}

static void message(const char *colour, const char *text) {
    clearLine(ROW_MSG);
    at(4, ROW_MSG);
    printf("%s%s" C_RESET, colour, text);
}

// ---------- curl callbacks ----------
static size_t discardCb(char *ptr, size_t size, size_t nmemb, void *ud) {
    (void)ptr; (void)ud;
    return size * nmemb;
}

static int progressCb(void *p, curl_off_t dlt, curl_off_t dln, curl_off_t ult, curl_off_t uln) {
    (void)dlt; (void)ult;
    Xfer *x = p;
    if (!x) return 0;   // ping requests don't track progress

    double t  = nowSec();
    double el = t - x->start;
    x->current = x->base + (double)(x->upload ? uln : dln);

    if (t - x->lastDraw >= 0.1) {
        x->lastDraw = t;
        drawBar(x->row + 1, el > 0 ? x->current * 8.0 / el / 1e6 : 0, el, x->colour);
        consoleUpdate(NULL);

        padUpdate(&pad);
        if ((padGetButtonsDown(&pad) & HidNpadButton_B) || !appletMainLoop()) {
            x->cancelled = true;
            return 1;
        }
    }
    if (el >= TEST_SECS) { x->timeUp = true; return 1; }
    return 0;
}

// ---------- tests ----------
static bool runPing(double *avgMs, double *jitterMs) {
    at(4, ROW_PING); printf(C_CYAN "PING" C_RESET "      measuring...");
    consoleUpdate(NULL);

    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, NULL);
    curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    curl_easy_setopt(curl, CURLOPT_URL, PING_URL);

    double samples[PING_COUNT];
    int n = 0;
    // The first request opens the connection (DNS + TLS), so it isn't counted.
    for (int i = 0; i <= PING_COUNT; i++) {
        CURLcode r = curl_easy_perform(curl);
        if (r != CURLE_OK) {
            char err[96];
            snprintf(err, sizeof(err), "Ping failed: %s", curl_easy_strerror(r));
            message(C_RED, err);
            return false;
        }
        double total = 0;
        curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME, &total);
        if (i > 0) samples[n++] = total * 1000.0;

        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_B) return false;
    }

    double sum = 0, jit = 0;
    for (int i = 0; i < n; i++) sum += samples[i];
    for (int i = 1; i < n; i++) jit += abs((int)(samples[i] - samples[i - 1]));
    *avgMs = sum / n;
    *jitterMs = n > 1 ? jit / (n - 1) : 0;

    clearLine(ROW_PING);
    at(4, ROW_PING);
    printf(C_CYAN "PING" C_RESET "      " C_WHITE "%.0f ms" C_GREY "    jitter %.0f ms" C_RESET,
           *avgMs, *jitterMs);
    return true;
}

static bool runTransfer(bool upload, double *mbps) {
    Xfer x = {0};
    x.upload = upload;
    x.row    = upload ? ROW_UP : ROW_DOWN;
    x.colour = upload ? C_PURPLE : C_BLUE;

    at(4, x.row);
    printf("%s%s" C_RESET, x.colour, upload ? "UPLOAD" : "DOWNLOAD");
    consoleUpdate(NULL);

    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &x);
    x.start = x.lastDraw = nowSec();

    // Keep sending requests back to back until TEST_SECS have passed.
    while (!x.timeUp && !x.cancelled) {
        if (upload) {
            curl_easy_setopt(curl, CURLOPT_URL, UL_URL);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, ulBuf);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)UL_CHUNK);
        } else {
            curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
            curl_easy_setopt(curl, CURLOPT_URL, DL_URL);
        }

        CURLcode r = curl_easy_perform(curl);
        if (r == CURLE_ABORTED_BY_CALLBACK) break;
        if (r != CURLE_OK) {
            char err[96];
            snprintf(err, sizeof(err), "%s failed: %s", upload ? "Upload" : "Download",
                     curl_easy_strerror(r));
            message(C_RED, err);
            return false;
        }
        curl_off_t sz = 0;
        curl_easy_getinfo(curl, upload ? CURLINFO_SIZE_UPLOAD_T : CURLINFO_SIZE_DOWNLOAD_T, &sz);
        x.base += (double)sz;
        x.current = x.base;
    }
    if (x.cancelled) return false;

    double el = nowSec() - x.start;
    *mbps = el > 0 ? x.current * 8.0 / el / 1e6 : 0;
    drawBar(x.row + 1, *mbps, el, x.colour);
    at(4, x.row);
    printf("%s%s" C_RESET "  %s%.1f Mbps" C_RESET "      ", x.colour,
           upload ? "UPLOAD  " : "DOWNLOAD", C_WHITE, *mbps);
    return true;
}

static void saveResult(double ping, double jitter, double down, double up) {
    mkdir(SAVE_DIR, 0777);
    FILE *f = fopen(SAVE_FILE, "a");
    if (!f) return;
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    char date[32];
    strftime(date, sizeof(date), "%Y-%m-%d %H:%M", tm);
    fprintf(f, "%s  ping %.0f ms  jitter %.0f ms  down %.1f Mbps  up %.1f Mbps\n",
            date, ping, jitter, down, up);
    fclose(f);
}

static const char *verdict(double ping, double down) {
    if (down >= 50 && ping < 40) return "Excellent - great for online play and big downloads";
    if (down >= 15 && ping < 80) return "Good - fine for online play";
    if (down >= 5)               return "OK - downloads will be slow, online play may lag";
    return "Poor - try moving closer to your router";
}

// ---------- screens ----------
static void drawHeader(void) {
    consoleClear();
    at(1, 1);
    printf(C_CYAN "  ===========================================================================" C_RESET);
    at(1, 2);
    printf(C_WHITE "                          SWITCH  INTERNET  SPEED TEST" C_RESET);
    at(1, 3);
    printf(C_CYAN "  ===========================================================================" C_RESET);

    NifmInternetConnectionType type;
    u32 strength = 0;
    NifmInternetConnectionStatus status;
    at(4, 5);
    if (R_SUCCEEDED(nifmGetInternetConnectionStatus(&type, &strength, &status)) &&
        status == NifmInternetConnectionStatus_Connected) {
        if (type == NifmInternetConnectionType_WiFi) {
            printf(C_GREY "Connection: " C_GREEN "Wi-Fi " C_WHITE);
            for (u32 i = 0; i < 3; i++) printf(i < strength ? "|" : C_GREY "." C_WHITE);
        } else {
            printf(C_GREY "Connection: " C_GREEN "Wired (LAN)");
        }
    } else {
        printf(C_GREY "Connection: " C_RED "Not connected to the internet");
    }
    printf(C_GREY "      Server: " C_WHITE HOST C_RESET);

    at(1, 45);
    printf(C_GREY "  A: start test     B: cancel     +: quit       Results saved to /switch/speedtest/" C_RESET);
}

static void runFullTest(void) {
    drawHeader();
    message(C_YELLOW, "Testing... keep the Switch still and close to your router.");
    consoleUpdate(NULL);

    double ping = 0, jitter = 0, down = 0, up = 0;
    if (!runPing(&ping, &jitter)) goto stopped;
    consoleUpdate(NULL);
    if (!runTransfer(false, &down)) goto stopped;
    consoleUpdate(NULL);
    if (!runTransfer(true, &up)) goto stopped;

    saveResult(ping, jitter, down, up);
    message(C_GREEN, verdict(ping, down));
    at(4, ROW_MSG + 2);
    printf(C_GREY "Press A to test again." C_RESET);
    return;

stopped:
    at(4, ROW_MSG + 2);
    printf(C_GREY "Test stopped. Press A to try again." C_RESET);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    consoleInit(NULL);
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);

    socketInitializeDefault();
    nifmInitialize(NifmServiceType_User);
    curl_global_init(CURL_GLOBAL_ALL);

    curl = curl_easy_init();
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "SwitchSpeedTest/1.0");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discardCb);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progressCb);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    // The Switch homebrew environment has no CA certificate store, so certificate
    // checks are turned off. Only zeros are sent, so nothing private is exposed.
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);

    drawHeader();
    message(C_WHITE, "Press A to start the speed test.");

    while (appletMainLoop()) {
        padUpdate(&pad);
        u64 down = padGetButtonsDown(&pad);
        if (down & HidNpadButton_Plus) break;
        if (down & HidNpadButton_A) runFullTest();
        consoleUpdate(NULL);
    }

    curl_easy_cleanup(curl);
    curl_global_cleanup();
    nifmExit();
    socketExit();
    consoleExit(NULL);
    return 0;
}
