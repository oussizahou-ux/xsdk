/* FILES oussi updater: a small program on its own. It checks GitHub for a newer FILES oussi, downloads it,
 * checks its SHA-256, and puts it in place of the app. The app itself is not running while this one runs. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/system.h"
#include "xsdk/text.h"
#include "xsdk/thread.h"
#include "xsdk/xam.h"

#include "fileops.h"
#include "update.h"
#include "update_tls.h"

#define UPDATE_MANIFEST "https://github.com/oussizahou-ux/FILES-oussi-updates/releases/latest/download/update.txt"
#define UPDATE_DIR "hdd:/FILES oussi/update"
#define TMP_XEX "hdd:/FILES oussi/update/FILES-oussi.xex"
#define TMP_TXT "hdd:/FILES oussi/update/update.txt"
#define INSTALL_XEX "hdd:/FILES oussi/FILES oussi.xex"
#define INSTALLED_TXT "hdd:/FILES oussi/installed.txt"
#define FIRST_VERSION "1.0.0"          /* the version of the app before this updater existed */

enum { BUFFERS = 2, SWAP_INTERVAL = 1, BEGIN_TIMEOUT_MS = 5000 };
static const uint32_t COL_BG = 0xFF090B10, COL_TITLE = 0xFFFFD60A, COL_TEXT = 0xFFE8EDF5,
                      COL_DIM = 0xFF8795AB, COL_OK = 0xFF30D158, COL_ERR = 0xFFFF6961;
static uint32_t g_w = 1280, g_h = 720;
static char g_line[3][160];
static uint32_t g_col[3];

/* one frame: three lines of text and a progress bar, then it is shown */
static void draw(void)
{
    uint32_t address;
    if (!NT_SUCCESS(xsdk_present_begin(&address, BEGIN_TIMEOUT_MS)))
        return;
    xsdk_gpu_set_target(g_w, g_h);
    xsdk_text_draw(60, 60, 2, COL_TITLE, "FILES oussi updater");
    for (int i = 0; i < 3; i++)
        xsdk_text_draw(60, 150 + i * 40, 1, g_col[i], g_line[i]);
    xsdk_gpu_resolve(address, g_w, g_h, COL_BG);
    xsdk_present_end();
}

static void say(int line, uint32_t col, const char *fmt, ...)
{
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    snprintf(g_line[line], sizeof g_line[line], "%s", buf);
    g_col[line] = col;
    draw();
}

/* the progress bar, as text: 30 cells */
static void bar(unsigned long done, unsigned long total)
{
    char cells[32];
    const int n = total ? (int)(done * 30 / total) : 0;
    for (int i = 0; i < 30; i++) cells[i] = i < n ? '#' : '.';
    cells[30] = 0;
    say(1, COL_TEXT, "[%s] %d%%", cells, total ? (int)(done * 100 / total) : 0);
}

static int mem_sink(void *ctx, const uint8_t *d, size_t n)
{
    struct { char buf[4096]; size_t len; } *m = ctx;
    if (m->len + n >= sizeof m->buf) return 1;
    memcpy(m->buf + m->len, d, n);
    m->len += n;
    m->buf[m->len] = 0;
    return 0;
}

typedef struct { FILE *f; unsigned long total, size, next; } FileSink;
static int file_sink(void *ctx, const uint8_t *d, size_t n)
{
    FileSink *s = ctx;
    if (fwrite(d, 1, n, s->f) != n) return 1;
    s->total += (unsigned long)n;
    if (s->total >= s->next || s->total == s->size) {
        bar(s->total, s->size);
        s->next = s->total + 128 * 1024;
    }
    return 0;
}

/* the B button (or Start) ends the program; read the same way the app reads it */
static int wait_for_exit(void)
{
    static uint16_t prev;
    for (;;) {
        INPUT_STATE in = { 0 };
        if (XamInputGetState(0, 0, &in) == ERROR_SUCCESS) {
            const uint16_t b = (uint16_t)in.gamepad.buttons;
            if ((b & 0x2000) && !(prev & 0x2000)) return 0;     /* B */
            if ((b & 0x0010) && !(prev & 0x0010)) return 0;     /* Start */
            prev = b;
        }
        xsdk_thread_sleep(50);
    }
}

static void installed_version(char out[32])
{
    snprintf(out, 32, "%s", FIRST_VERSION);
    FILE *f = fopen(INSTALLED_TXT, "r");
    if (!f) return;
    if (fgets(out, 32, f)) out[strcspn(out, "\r\n")] = 0;
    fclose(f);
}

static void run(void)
{
    say(0, COL_DIM, "Checking for an update...");
    struct { char buf[4096]; size_t len; } m;
    memset(&m, 0, sizeof m);
    int rc = update_https_get(UPDATE_MANIFEST, mem_sink, &m);
    if (rc != 200) { say(0, COL_ERR, "Could not reach the update server (%d, detail %d)", rc, update_tls_detail); if (update_tls_sample[0]) say(1, COL_TEXT, "Got: %s", update_tls_sample); say(2, COL_DIM, "Press B to close"); return; }
    UpdateInfo info;
    if (update_parse(m.buf, &info) != 0) { say(0, COL_ERR, "The update file is damaged"); say(2, COL_DIM, "Press B to close"); return; }
    char have[32];
    installed_version(have);
    if (!update_newer(info.version, have)) {
        say(0, COL_OK, "You have the latest version (%s)", have);
        say(2, COL_DIM, "Press B to close");
        return;
    }
    say(0, COL_TEXT, "New version %s (you have %s)", info.version, have);
    fo_mkdirs(UPDATE_DIR);
    FILE *f = fopen(TMP_XEX, "wb");
    if (!f) { say(0, COL_ERR, "Cannot write to the update folder"); say(2, COL_DIM, "Press B to close"); return; }
    FileSink fs = { f, 0, info.size, 0 };
    rc = update_https_get(info.url, file_sink, &fs);
    fclose(f);
    if (rc != 200 || (info.size && fs.total != info.size)) {
        remove(TMP_XEX);
        say(0, COL_ERR, "Download failed (%d, detail %d)", rc, update_tls_detail);
        say(2, COL_DIM, "Press B to close");
        return;
    }
    say(0, COL_TEXT, "Checking the file...");
    if (!update_verify(TMP_XEX, info.sha256)) {
        remove(TMP_XEX);
        say(0, COL_ERR, "The file failed the check, it was not installed");
        say(2, COL_DIM, "Press B to close");
        return;
    }
    say(0, COL_TEXT, "Installing...");
    remove(INSTALL_XEX);
    if (rename(TMP_XEX, INSTALL_XEX) != 0) {
        say(0, COL_ERR, "Could not put the new file in place");
        say(2, COL_DIM, "Press B to close");
        return;
    }
    FILE *v = fopen(INSTALLED_TXT, "w");
    if (v) { fprintf(v, "%s\n", info.version); fclose(v); }
    remove(TMP_TXT);
    say(0, COL_OK, "Updated to %s", info.version);
    say(2, COL_DIM, "Open FILES oussi again. Press B to close");
}

int main(void)
{
    xsdk_log_write("updater: start");
    NTSTATUS st = xsdk_gpu_open();
    if (!NT_SUCCESS(st)) return 1;
    st = xsdk_present_open(XSDK_DISPLAY_720P, BUFFERS, SWAP_INTERVAL, &g_w, &g_h);
    if (!NT_SUCCESS(st)) { xsdk_gpu_close(); return 1; }
    st = xsdk_text_open();
    if (!NT_SUCCESS(st)) { xsdk_present_close(); xsdk_gpu_close(); return 1; }
    run();
    wait_for_exit();
    xsdk_text_close();
    xsdk_present_close();
    xsdk_gpu_close();
    return 0;
}
