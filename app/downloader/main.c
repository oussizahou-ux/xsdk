/* FILES oussi downloader: downloads one direct https link to the console, with a progress bar.
 * The link is read from hdd:/FILES oussi/download_link.txt (edit it with the app's text editor).
 * It does not read web pages: only the file behind the link. */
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

#define LINK_FILE "hdd:/FILES oussi/download_link.txt"
#define DOWNLOAD_DIR "hdd:/FILES oussi/downloads"
#define EXAMPLE_LINK "https://example.com/file.bin"

enum { BUFFERS = 2, SWAP_INTERVAL = 1, BEGIN_TIMEOUT_MS = 5000 };
static const uint32_t COL_BG = 0xFF090B10, COL_TITLE = 0xFFFFD60A, COL_TEXT = 0xFFE8EDF5,
                      COL_DIM = 0xFF8795AB, COL_OK = 0xFF30D158, COL_ERR = 0xFFFF6961;
static uint32_t g_w = 1280, g_h = 720;
static char g_line[3][200];
static uint32_t g_col[3];

static void draw(void)
{
    uint32_t address;
    if (!NT_SUCCESS(xsdk_present_begin(&address, BEGIN_TIMEOUT_MS)))
        return;
    xsdk_gpu_set_target(g_w, g_h);
    xsdk_text_draw(60, 60, 2, COL_TITLE, "FILES oussi downloader");
    for (int i = 0; i < 3; i++)
        xsdk_text_draw(60, 150 + i * 40, 1, g_col[i], g_line[i]);
    xsdk_gpu_resolve(address, g_w, g_h, COL_BG);
    xsdk_present_end();
}

static void say(int line, uint32_t col, const char *fmt, ...)
{
    char buf[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    snprintf(g_line[line], sizeof g_line[line], "%s", buf);
    g_col[line] = col;
    draw();
}

static void bar(unsigned long done, unsigned long total)
{
    char cells[32];
    const int n = total ? (int)(done * 30 / total) : 0;
    for (int i = 0; i < 30; i++) cells[i] = i < n ? '#' : '.';
    cells[30] = 0;
    say(1, COL_TEXT, "[%s] %d%%  %lu KB", cells, total ? (int)(done * 100 / total) : 0, done / 1024);
}

typedef struct { FILE *f; unsigned long total, next; } FileSink;
static int file_sink(void *ctx, const uint8_t *d, size_t n)
{
    FileSink *s = ctx;
    if (fwrite(d, 1, n, s->f) != n) return 1;
    s->total += (unsigned long)n;
    if (s->total >= s->next) {
        bar(s->total, 0);
        s->next = s->total + 256 * 1024;
    }
    return 0;
}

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

/* the link: the first line that starts with https://. The file is made with an example if missing. */
static int read_link(char out[512])
{
    FILE *f = fopen(LINK_FILE, "r");
    if (!f) {
        fo_mkdirs("hdd:/FILES oussi");
        f = fopen(LINK_FILE, "w");
        if (f) { fprintf(f, "%s\n", EXAMPLE_LINK); fclose(f); }
        return 0;
    }
    char line[512] = "";
    if (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (strncmp(p, "https://", 8) == 0) { snprintf(out, 512, "%s", p); fclose(f); return 1; }
    }
    fclose(f);
    return 0;
}

/* the file name from the end of the link, without the query, or "download.bin" */
static void name_from(const char *url, char out[128])
{
    snprintf(out, 128, "download.bin");
    char tmp[512];
    snprintf(tmp, sizeof tmp, "%s", url);
    char *q = strchr(tmp, '?');
    if (q) *q = 0;
    char *slash = strrchr(tmp, '/');
    if (!slash || !slash[1]) return;
    char clean[128];
    int k = 0;
    for (const char *c = slash + 1; *c && k < 100; c++) {
        const char ch = *c;
        if (ch == '/' || ch == '\\' || ch == ':' || ch == '*' || ch == '?' || ch == '"' || ch == '<' || ch == '>' || ch == '|') continue;
        clean[k++] = ch;
    }
    clean[k] = 0;
    if (k) snprintf(out, 128, "%s", clean);
}

static void run(void)
{
    char url[512];
    if (!read_link(url)) {
        say(0, COL_ERR, "No https:// link found in download_link.txt");
        say(2, COL_DIM, "Edit the file with the editor, then open the app again. Press B to close");
        return;
    }
    char name[128], path[700];
    name_from(url, name);
    fo_mkdirs(DOWNLOAD_DIR);
    snprintf(path, sizeof path, "%s/%s", DOWNLOAD_DIR, name);
    say(0, COL_TEXT, "Downloading %s", name);
    say(2, COL_DIM, "Link: %.150s", url);
    FILE *f = fopen(path, "wb");
    if (!f) { say(0, COL_ERR, "Cannot write to the downloads folder"); return; }
    FileSink fs = { f, 0, 256 * 1024 };
    const int rc = update_https_get(url, file_sink, &fs);
    fclose(f);
    if (rc == 200) {
        say(0, COL_OK, "Done: %s (%lu KB)", name, fs.total / 1024);
        say(2, COL_DIM, "Saved in FILES oussi/downloads. Press B to close");
    } else {
        remove(path);
        say(0, COL_ERR, "Download failed (%d, detail %d)", rc, update_tls_detail);
        say(2, COL_DIM, "Press B to close");
    }
}

int main(void)
{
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
