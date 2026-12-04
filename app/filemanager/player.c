#include "player.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef PLAYER_XSDK
#include "xsdk/thread.h"
#define IDLE_MS(ms) ((void)xsdk_thread_sleep(ms))      /* the console: xsdk's sleep (usleep is not in its C library) */
#else
#include <unistd.h>
#define IDLE_MS(ms) usleep((ms) * 1000)
#endif

enum { RATE = 48000, RING = 1 << 16 };       /* ring: 65536 stereo frames, about 1.4 s */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static char list[PLAYER_MAX_TRACKS][PLAYER_PATH];
static int count, index_;
static FILE *file;
static uint32_t data_at, data_left, channels;     /* where the samples start, and how many remain in the file */
static int16_t ring[RING][2];
static uint32_t ring_r, ring_w, ring_fill;        /* in frames */
static bool paused, at_eof, open_ok;
static uint32_t played_frames;
static char error_text[128];
static PlayerInfo info;
static pthread_t reader;
static volatile int reader_quit;
static bool reader_running;

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t le16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }

static void close_file(void)
{
    if (file) { fclose(file); file = NULL; }
    open_ok = false;
    at_eof = false;
    ring_r = ring_w = ring_fill = 0;
    played_frames = 0;
}

/* Reads the RIFF header of path: sets data_at/data_left/channels. */
static bool open_wav(const char *path)
{
    close_file();
    error_text[0] = 0;
    file = fopen(path, "rb");
    if (!file) { snprintf(error_text, sizeof error_text, "cannot open the file"); return false; }
    uint8_t h[12];
    if (fread(h, 1, 12, file) != 12 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVE", 4)) {
        snprintf(error_text, sizeof error_text, "not a WAV file"); close_file(); return false;
    }
    bool have_fmt = false;
    uint16_t fmt = 0, ch = 0, bits = 0;
    uint32_t rate = 0;
    for (;;) {
        uint8_t c[8];
        if (fread(c, 1, 8, file) != 8) break;
        uint32_t size = le32(c + 4);
        if (!memcmp(c, "fmt ", 4)) {
            uint8_t f[40] = { 0 };
            if (size > sizeof f || fread(f, 1, size, file) != size) break;
            fmt = le16(f); ch = le16(f + 2); rate = le32(f + 4); bits = le16(f + 14);
            have_fmt = true;
            if (size & 1) fseek(file, 1, SEEK_CUR);
        } else if (!memcmp(c, "data", 4)) {
            if (!have_fmt) { snprintf(error_text, sizeof error_text, "no format before the data"); close_file(); return false; }
            if (fmt != 1 && fmt != 0xFFFE) { snprintf(error_text, sizeof error_text, "only plain PCM WAV"); close_file(); return false; }
            if (bits != 16 || (ch != 1 && ch != 2)) { snprintf(error_text, sizeof error_text, "needs 16-bit mono or stereo"); close_file(); return false; }
            if (rate != RATE) { snprintf(error_text, sizeof error_text, "needs 48 kHz (this is %u)", (unsigned)rate); close_file(); return false; }
            data_at = (uint32_t)ftell(file);
            data_left = size;
            channels = ch;
            open_ok = true;
            return true;
        } else {
            fseek(file, (long)(size + (size & 1)), SEEK_CUR);
        }
    }
    snprintf(error_text, sizeof error_text, "no sound data in the file");
    close_file();
    return false;
}

/* Fills the info (title and artist from the file name: "Title - Artist.wav") and the length. */
static void fill_info(const char *path)
{
    memset(&info, 0, sizeof info);
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    char name[256];
    snprintf(name, sizeof name, "%.255s", base);
    char *dot = strrchr(name, '.');
    if (dot) *dot = 0;
    char *sep = strstr(name, " - ");
    if (sep) {
        *sep = 0;
        snprintf(info.title, sizeof info.title, "%.255s", name);
        snprintf(info.artist, sizeof info.artist, "%.255s", sep + 3);
    } else {
        snprintf(info.title, sizeof info.title, "%.255s", name);
        info.artist[0] = 0;
    }
    info.seconds = data_left / (RATE * 2 * (channels ? channels : 1));
}

static void *reader_main(void *arg)
{
    (void)arg;
    int16_t tmp[4096][2];
    while (!reader_quit) {
        pthread_mutex_lock(&lock);
        uint32_t room = RING - ring_fill;
        bool go = open_ok && file && !paused && !at_eof && room >= 2048;
        if (!go) {
            pthread_mutex_unlock(&lock);
            IDLE_MS(5);
            continue;
        }
        uint32_t want = room < 4096 ? room : 4096;
        uint32_t bytes = want * channels * 2;
        if (bytes > data_left) bytes = data_left;
        pthread_mutex_unlock(&lock);

        /* read outside the lock: the file may be slow */
        uint8_t raw[4096 * 4];
        size_t got = fread(raw, 1, bytes, file);
        uint32_t frames = (uint32_t)(got / (channels * 2));

        pthread_mutex_lock(&lock);
        if (!open_ok) { pthread_mutex_unlock(&lock); continue; }
        for (uint32_t i = 0; i < frames; i++) {
            if (channels == 2) {
                tmp[i][0] = (int16_t)(raw[4 * i] | (raw[4 * i + 1] << 8));
                tmp[i][1] = (int16_t)(raw[4 * i + 2] | (raw[4 * i + 3] << 8));
            } else {
                int16_t m = (int16_t)(raw[2 * i] | (raw[2 * i + 1] << 8));
                tmp[i][0] = tmp[i][1] = m;
            }
        }
        for (uint32_t i = 0; i < frames; i++) {
            ring[ring_w][0] = tmp[i][0];
            ring[ring_w][1] = tmp[i][1];
            ring_w = (ring_w + 1) % RING;
        }
        ring_fill += frames;
        data_left -= (uint32_t)got;
        if (got == 0 || data_left == 0 || got < bytes) at_eof = true;
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

void player_init(void)
{
    if (!reader_running) {
        reader_quit = 0;
        if (pthread_create(&reader, NULL, reader_main, NULL) == 0)
            reader_running = true;
    }
}

void player_shutdown(void)
{
    if (reader_running) {
        reader_quit = 1;
        pthread_join(reader, NULL);
        reader_running = false;
    }
    pthread_mutex_lock(&lock);
    close_file();
    pthread_mutex_unlock(&lock);
}

bool player_set_list(const char (*paths)[PLAYER_PATH], int n, int start)
{
    if (n < 0 || n > PLAYER_MAX_TRACKS) return false;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < n; i++) memcpy(list[i], paths[i], PLAYER_PATH);
    count = n;
    index_ = start < 0 ? 0 : (start >= n ? n - 1 : start);
    pthread_mutex_unlock(&lock);
    return true;
}

bool player_play(void)
{
    pthread_mutex_lock(&lock);
    if (count == 0) { pthread_mutex_unlock(&lock); return false; }
    char path[PLAYER_PATH];
    memcpy(path, list[index_], PLAYER_PATH);
    bool ok = open_wav(path);
    if (ok) {
        fill_info(path);
        paused = false;
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

void player_toggle_pause(void) { pthread_mutex_lock(&lock); paused = !paused; pthread_mutex_unlock(&lock); }

void player_next(void)
{
    pthread_mutex_lock(&lock);
    if (index_ + 1 < count) index_++;
    pthread_mutex_unlock(&lock);
    player_play();
}

void player_prev(void)
{
    pthread_mutex_lock(&lock);
    bool back = played_frames > RATE * 3 || index_ == 0;      /* after 3 s, Back restarts the song */
    if (!back) index_--;
    pthread_mutex_unlock(&lock);
    if (back) {
        pthread_mutex_lock(&lock);
        char path[PLAYER_PATH];
        if (count) memcpy(path, list[index_], PLAYER_PATH); else path[0] = 0;
        pthread_mutex_unlock(&lock);
        if (path[0]) { pthread_mutex_lock(&lock); open_wav(path); fill_info(path); paused = false; pthread_mutex_unlock(&lock); }
        return;
    }
    player_play();
}

void player_stop(void)
{
    pthread_mutex_lock(&lock);
    close_file();
    pthread_mutex_unlock(&lock);
}

bool player_active(void) { pthread_mutex_lock(&lock); bool a = open_ok; pthread_mutex_unlock(&lock); return a; }
bool player_paused(void) { pthread_mutex_lock(&lock); bool p = paused; pthread_mutex_unlock(&lock); return p; }
int player_index(void) { pthread_mutex_lock(&lock); int i = index_; pthread_mutex_unlock(&lock); return i; }
int player_count(void) { pthread_mutex_lock(&lock); int c = count; pthread_mutex_unlock(&lock); return c; }
uint32_t player_position_seconds(void) { pthread_mutex_lock(&lock); uint32_t s = played_frames / RATE; pthread_mutex_unlock(&lock); return s; }
PlayerInfo player_info(void) { pthread_mutex_lock(&lock); PlayerInfo i = info; pthread_mutex_unlock(&lock); return i; }
const char *player_error(void) { return error_text; }

void player_mix(float *left, float *right, uint32_t n, float volume)
{
    if (pthread_mutex_trylock(&lock) != 0)
        return;                                   /* never wait in the audio thread: this block stays quiet */
    if (!open_ok || paused) { pthread_mutex_unlock(&lock); return; }
    for (uint32_t i = 0; i < n; i++) {
        if (ring_fill == 0) break;
        left[i] += ring[ring_r][0] * (volume / 32768.0f);
        right[i] += ring[ring_r][1] * (volume / 32768.0f);
        ring_r = (ring_r + 1) % RING;
        ring_fill--;
        played_frames++;
    }
    pthread_mutex_unlock(&lock);
}

bool player_track_ended(void)
{
    pthread_mutex_lock(&lock);
    bool e = open_ok && at_eof && ring_fill == 0;
    pthread_mutex_unlock(&lock);
    return e;
}

void player_restart_list(void)
{
    pthread_mutex_lock(&lock);
    index_ = 0;
    pthread_mutex_unlock(&lock);
    player_play();
}
