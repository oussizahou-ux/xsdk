/* File Manager for the Xbox 360 (xsdk): browse, copy, move, delete, new folder, unzip.
 * FILES oussi, by oussixit. English / Spanish / Tounsi (Tunisian in Latin letters). Controller only.
 *
 *   D-pad / left stick  move        A   open / confirm      B   back / cancel
 *   X   mark            Y   menu    LB/RB  change language   Back  exit
 */
#include <pthread.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "xsdk/audio.h"
#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/system.h"
#include "xsdk/thread.h"
#include "xsdk/text.h"

#include "fileops.h"
#include "ftpd.h"
#include "player.h"
#ifdef PLAYER_XSDK
#include "xsdk/xam.h"
#endif
#include "music.h"
#include "wallpaper.h"
#include "update.h"
#include "net_http.h"
#include "stream_audio.h"
#include "iso9660.h"
#include "tar_x.h"
#include "gzip_x.h"
#include "zipcore.h"
#ifdef H264_ENABLED
#include "prefetch.h"
#endif
#ifdef H264_ENABLED
#include "video_play.h"
#endif
#include "update_http.h"
#ifdef UPDATE_TLS
#include "update_tls.h"
#endif
#ifndef UI_CLASSIC
#include "ui2d.h"
#include "userfont.h"
#endif

/* ------------------------------------------------------------ buttons (XInput layout) */

enum {
    PAD_UP = 0x0001, PAD_DOWN = 0x0002, PAD_LEFT = 0x0004, PAD_RIGHT = 0x0008,
    PAD_START = 0x0010, PAD_BACK = 0x0020,
    PAD_LB = 0x0100, PAD_RB = 0x0200,
    PAD_A = 0x1000, PAD_B = 0x2000, PAD_X = 0x4000, PAD_Y = 0x8000,
    PAD_LT = 0x0400, PAD_RT = 0x0800
};
_Static_assert((int)INPUT_GAMEPAD_A == (int)PAD_A, "button layout differs from XInput");
_Static_assert((int)INPUT_GAMEPAD_BACK == (int)PAD_BACK, "button layout differs from XInput");

/* ------------------------------------------------------------ languages */

enum { LANG_EN, LANG_ES, LANG_TN, LANG_AR, LANG_COUNT };

/* Tounsi = Tunisian Arabic written with Latin letters and numbers (3 = ع, 5 = خ, 7 = ح, 8 = غ, 9 = ق). */
#define STRINGS(X) \
    X(S_TITLE,      "FILES oussi",                      "FILES oussi",                          "FILES oussi") \
    X(S_DEV,        "Developer: oussixit",              "Desarrollador: oussixit",              "Moutawer: oussixit") \
    X(S_DRIVES,     "Drives",                           "Unidades",                             "Les disques") \
    X(S_EMPTY,      "(empty)",                          "(vacío)",                              "(far8a)") \
    X(S_NOT_READY,  "Cannot open this drive or folder", "No se puede abrir esta unidad o carpeta", "Ma najjamch nefta7 el disque walla el dossier") \
    X(S_HELP,       "A Open   B Back   X Mark   Y Menu   LB/RB Language   Back Settings", \
                    "A Abrir   B Atrás   X Marcar   Y Menú   LB/RB Idioma   Back Ajustes", \
                    "A Ofta7   B Raja3   X 3alem   Y Menu   LB/RB Lo8a   Back Settings") \
    X(S_MENU,       "Menu",                             "Menú",                                 "Menu") \
    X(S_COPY,       "Copy",                             "Copiar",                               "Nse5 (copie)") \
    X(S_MOVE,       "Move (cut)",                       "Mover (cortar)",                       "Na9el (couper)") \
    X(S_PASTE,      "Paste here",                       "Pegar aquí",                           "7ot hné") \
    X(S_DELETE,     "Delete",                           "Eliminar",                             "Fassa5") \
    X(S_HB_OPEN,    "Open",     "Ouvrir",   "Ofta7") \
    X(S_HB_BACK,    "Back",     "Atrás",    "Raja3") \
    X(S_HB_MARK,    "Mark",     "Marcar",   "3alem") \
    X(S_HB_MENU,    "Menu",     "Menú",     "Menu") \
    X(S_HB_LANG,    "Language", "Idioma",   "Lo8a") \
    X(S_HB_SETTINGS,"Settings", "Ajustes",  "Réglages") \
    X(S_SETTINGS,   "Settings",                         "Ajustes",                              "Les réglages") \
    X(S_WALL,       "Change wallpaper",                 "Cambiar fondo",                        "Bdel el fond") \
    X(S_MAKEZIP,    "Create ZIP here",                  "Crear ZIP aquí",                       "Zipa hné") \
    X(S_UNZIP,      "Extract archive here",             "Extraer archivo aquí",                 "Fok el archive hné") \
    X(S_NEWDIR,     "New folder",                       "Nueva carpeta",                        "Dossier jdid") \
    X(S_MARKALL,    "Mark all",                         "Marcar todo",                          "3alem el koll") \
    X(S_UNMARK,     "Clear marks",                      "Quitar marcas",                        "Na77i el 3alamet") \
    X(S_LANG,       "Language: English",                "Idioma: Español",                      "Lo8a: Tounsi") \
    X(S_SOUND_ON,   "Sound: On",                        "Sonido: Sí",                           "Sawt: Ya5dem") \
    X(S_SOUND_OFF,  "Sound: Off",                       "Sonido: No",                           "Sawt: Me7bous") \
    X(S_EXIT,       "Exit",                             "Salir",                                "Khrouj") \
    X(S_CLOSE,      "Close menu",                       "Cerrar menú",                          "Sakker el menu") \
    X(S_CONFIRM,    "Delete %d item(s)?  A = Yes   B = No", "¿Eliminar %d elemento(s)?  A = Sí   B = No", "Fassa5 %d 3onsor?  A = Ey   B = Le") \
    X(S_WORKING,    "Working...",                       "Trabajando...",                        "9a3ed yekhdem...") \
    X(S_CANCEL_HINT,"B = Cancel",                       "B = Cancelar",                         "B = Elghi") \
    X(S_DONE,       "Done",                             "Listo",                                "Tamam") \
    X(S_CANCELLED,  "Cancelled",                        "Cancelado",                            "Itlaghet") \
    X(S_FAILED,     "Failed",                           "Falló",                                "Fachel") \
    X(S_ERRORS,     "errors",                           "errores",                              "ghalatat") \
    X(S_FILES,      "files",                            "archivos",                             "fichiyet") \
    X(S_CLIP_COPY,  "Clipboard: %d to copy",            "Portapapeles: %d para copiar",         "Presse-papier: %d lel nse5") \
    X(S_CLIP_MOVE,  "Clipboard: %d to move",            "Portapapeles: %d para mover",          "Presse-papier: %d lel na9el") \
    X(S_MARKED,     "%d marked",                        "%d marcados",                          "%d m3alemin") \
    X(S_NOT_ZIP,    "Select a .zip or .7z file first",  "Selecciona primero un .zip o .7z",     "A5tar fichier .zip walla .7z loul") \
    X(S_NOTHING,    "Nothing selected",                 "Nada seleccionado",                    "Ma 5tarit chay") \
    X(S_NO_CLIP,    "Clipboard is empty",               "El portapapeles está vacío",           "Presse-papier far8a") \
    X(S_ROOT_NO,    "Open a drive first",               "Abre primero una unidad",              "Ofta7 disque loul")

enum {
#define X(id, en, es, tn) id,
    STRINGS(X)
#undef X
    S_COUNT
};

static const char *const g_text[S_COUNT][LANG_COUNT] = {
#define X(id, en, es, tn) { en, es, tn },
    STRINGS(X)
#undef X
};

static int g_lang = LANG_EN;
static bool g_sound_on = true;
static int g_icon_size = 1;                   /* 0 small, 1 normal, 2 large */
static int g_accent = 0;                      /* 0 blue, 1 green, 2 purple, 3 orange */
static int g_font = 0;                        /* 0 built-in, 1 sans, 2 mono, 3 serif, 4 the font file from the drive */
/* the FLO folder (the one with FILES oussi.xex inside). It is searched for when the app opens, because
 * the folder may be on any drive; the settings, fonts, FTP login and GY7 music are all kept in it. */
static char g_base[FO_PATH] = "hdd:/FLO";
static void base_join(char *out, size_t cap, const char *rel) { snprintf(out, cap, "%s/%s", g_base, rel); }
/* a path inside the FLO folder is kept relative to it, so it still works when the folder moves */
static void path_to_store(const char *full, char *out, size_t cap)
{
    const size_t bl = strlen(g_base);
    if (!strncmp(full, g_base, bl) && full[bl] == '/') snprintf(out, cap, "%s", full + bl + 1);
    else snprintf(out, cap, "%s", full);
}
/* a stored path: one with a drive in it is used as it is; a relative one is joined to the FLO folder */
static void path_from_store(const char *stored, char *out, size_t cap)
{
    if (!stored[0]) { out[0] = 0; return; }
    if (strchr(stored, ':')) snprintf(out, cap, "%s", stored);
    else base_join(out, cap, stored);
}
/* where a picker starts: the gif folder for pictures, the fonts folder for fonts (inside the FLO folder) */
static void pick_folder_for(int kind, char *out, size_t cap)
{
    char d[FO_PATH];
    base_join(d, sizeof d, kind == 1 ? "fonts" : "gif");
    if (fo_is_dir(d)) snprintf(out, cap, "%s", d);
    else snprintf(out, cap, "%s", "hdd:/");
}
static int base_is_app(const char *folder)
{
    char p[FO_PATH];
    snprintf(p, sizeof p, "%s/FILES oussi.xex", folder);
    return fo_exists(p);
}
/* looks for a folder named flo (any upper or lower case) that has FILES oussi.xex inside it, in
 * the folder given and the folders under it, a few levels down. Returns 1 when found. */
static int base_scan(const char *dir, int depth, int *budget)
{
    if (*budget <= 0) return 0;
    (*budget)--;
    FoEntry *e = NULL;
    int n = 0;
    if (fo_list(dir, &e, &n) != FO_OK) return 0;
    int found = 0;
    for (int i = 0; i < n && !found; i++) {
        if (!e[i].is_dir) continue;
        char child[FO_PATH];
        const size_t dl = strlen(dir);
        if (dl > 0 && dir[dl - 1] == '/') snprintf(child, sizeof child, "%s%s", dir, e[i].name);
        else snprintf(child, sizeof child, "%s/%s", dir, e[i].name);
        if (!strcasecmp(e[i].name, "flo") && base_is_app(child)) {
            snprintf(g_base, sizeof g_base, "%s", child);
            found = 1;
        } else if (depth > 0) {
            found = base_scan(child, depth - 1, budget);
        }
    }
    fo_list_free(e);
    return found;
}

static void base_find(void)
{
    static const char *const roots[] = { "hdd:/", "usb0:/", "usb1:/", "mu0:/", "mu1:/", "game:/" };
    if (base_is_app("hdd:/FLO")) { snprintf(g_base, sizeof g_base, "%s", "hdd:/FLO"); return; }
    for (size_t r = 0; r < sizeof roots / sizeof roots[0]; r++) {
        int budget = 400;                   /* the most folders looked into, so the search stays short */
        if (base_scan(roots[r], 3, &budget)) return;
    }
}

/* the font from the drive: hdd:/FILES oussi/fonts/font.otf (or font.ttf), next to the app. Built once at start. */
static UserFontAtlas g_uf;
static int g_uf_loaded = 0;
static char g_uf_name[64] = "Font file";
static void open_music(void);

static void kb_open_for(int target);
static void ftp_save_cfg(void);
/* ---- the FTP server: the console's files, from a computer on the same network. Off until it is turned on in
 * Settings, and it needs a login: hdd:/FILES oussi/ftp.txt has the user on the first line and the password on the second. */
static int g_ftp_port = 21;
static volatile int g_ftp_stop = 1;
static volatile int g_ftp_running = 0;
static FtpConfig g_ftp_cfg;
static char g_ftp_user[64] = "";
static char g_ftp_pass[64] = "";

static int ftp_fs_list(const char *path, void (*cb)(void *, const char *, int, uint64_t), void *ctx)
{
    FoEntry *e = NULL;
    int n = 0;
    if (fo_list(path, &e, &n) != FO_OK) return -1;
    for (int i = 0; i < n; i++) cb(ctx, e[i].name, e[i].is_dir, e[i].size);
    fo_list_free(e);
    return 0;
}
static int ftp_fs_mkdir(const char *path) { return fo_mkdirs(path) == FO_OK ? 0 : -1; }
static int ftp_fs_remove(const char *path)
{
    FileJob j;
    fo_job_init(&j);
    const int r = fo_delete_tree(&j, path);
    fo_job_destroy(&j);
    return r == FO_OK ? 0 : -1;
}
static int ftp_fs_isdir(const char *path) { return fo_is_dir(path) ? 1 : 0; }

static char g_ftp_ip[32] = "not connected";
/* the console's address on the network (asked of the route, nothing is sent) */
static void ftp_local_ip(void)
{
    snprintf(g_ftp_ip, sizeof g_ftp_ip, "%s", "not connected");
    const int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s < 0) return;
    struct sockaddr_in t;
    memset(&t, 0, sizeof t);
    t.sin_family = AF_INET;
    t.sin_port = htons(53);
    inet_pton(AF_INET, "8.8.8.8", &t.sin_addr);
    if (connect(s, (struct sockaddr *)&t, sizeof t) == 0) {
        struct sockaddr_in me;
        socklen_t l = sizeof me;
        if (getsockname(s, (struct sockaddr *)&me, &l) == 0) {
            const unsigned ip = ntohl(me.sin_addr.s_addr);
            if (ip) snprintf(g_ftp_ip, sizeof g_ftp_ip, "%u.%u.%u.%u", (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
        }
    }
    close(s);
}

static int ftp_ready(void) { return g_ftp_user[0] && g_ftp_pass[0]; }

static void ftp_load_cfg(void)
{
    char pcfg[FO_PATH];
    base_join(pcfg, sizeof pcfg, "ftp.cfg");
    FILE *f = fopen(pcfg, "rb");
    if (!f) return;
    char a[64] = "", b[64] = "", c[16] = "";
    if (!fgets(a, sizeof a, f)) a[0] = 0;
    if (!fgets(b, sizeof b, f)) b[0] = 0;
    if (!fgets(c, sizeof c, f)) c[0] = 0;
    fclose(f);
    a[strcspn(a, "\r\n")] = 0;
    b[strcspn(b, "\r\n")] = 0;
    c[strcspn(c, "\r\n")] = 0;
    snprintf(g_ftp_user, sizeof g_ftp_user, "%s", a);
    snprintf(g_ftp_pass, sizeof g_ftp_pass, "%s", b);
    const int port = c[0] ? atoi(c) : 21;
    g_ftp_port = (port >= 1 && port <= 65535) ? port : 21;
}

static void ftp_save_cfg(void)
{
    char pcfg[FO_PATH];
    base_join(pcfg, sizeof pcfg, "ftp.cfg");
    FILE *f = fopen(pcfg, "wb");
    if (!f) return;
    fprintf(f, "%s\n%s\n%d\n", g_ftp_user, g_ftp_pass, g_ftp_port);
    fclose(f);
}

static uint32_t ftp_entry(void *c)
{
    (void)c;
    ftpd_serve(g_ftp_port, &g_ftp_cfg, &g_ftp_stop);
    g_ftp_running = 0;
    return 0;
}

static void ftp_toggle(void)
{
    if (g_ftp_running) { g_ftp_stop = 1; return; }
    if (!ftp_ready()) return;
    g_ftp_cfg.root = "hdd:";
    g_ftp_cfg.user = g_ftp_user;
    g_ftp_cfg.pass = g_ftp_pass;
    g_ftp_cfg.fs.list = ftp_fs_list;
    g_ftp_cfg.fs.mkdir = ftp_fs_mkdir;
    g_ftp_cfg.fs.remove_file = ftp_fs_remove;
    g_ftp_cfg.fs.is_dir = ftp_fs_isdir;
    ftp_local_ip();
    g_ftp_cfg.advertise_ip = 0;
    {
        unsigned a, b, cc, d;
        if (sscanf(g_ftp_ip, "%u.%u.%u.%u", &a, &b, &cc, &d) == 4)
            g_ftp_cfg.advertise_ip = (a << 24) | (b << 16) | (cc << 8) | d;
    }
    g_ftp_stop = 0;
    g_ftp_running = 1;
    HANDLE th = 0;
    if (!NT_SUCCESS(xsdk_thread_create(&th, 512 * 1024, ftp_entry, NULL))) {
        g_ftp_running = 0;
        g_ftp_stop = 1;
    }
}

static char g_font_path[FO_PATH] = "";      /* the font file the user picked (hdd:/FILES oussi/font.cfg) */
static void font_save_path(const char *path)
{
    char pcfg[FO_PATH], rel[FO_PATH];
    base_join(pcfg, sizeof pcfg, "font.cfg");
    path_to_store(path, rel, sizeof rel);
    FILE *f = fopen(pcfg, "wb");
    if (!f) return;
    fprintf(f, "%s\n", rel);
    fclose(f);
}
static void font_load_path(void)
{
    char pcfg[FO_PATH], tmp[FO_PATH] = "";
    base_join(pcfg, sizeof pcfg, "font.cfg");
    FILE *f = fopen(pcfg, "rb");
    if (!f) return;
    if (!fgets(tmp, sizeof tmp, f)) tmp[0] = 0;
    fclose(f);
    tmp[strcspn(tmp, "\r\n")] = 0;
    path_from_store(tmp, g_font_path, sizeof g_font_path);
}
static void user_font_load(void)
{
    font_load_path();
    char paths[10][FO_PATH];
    int np = 0;
    if (g_font_path[0]) snprintf(paths[np++], FO_PATH, "%s", g_font_path);
    {
        char d[FO_PATH];
        base_join(d, sizeof d, "fonts");
        FoEntry *e = NULL;
        int n = 0;
        if (fo_list(d, &e, &n) == FO_OK) {
            for (int i = 0; i < n && np < 10; i++) {
                if (e[i].is_dir) continue;
                const size_t l = strlen(e[i].name);
                if (l > 4 && (!strcasecmp(e[i].name + l - 4, ".otf") || !strcasecmp(e[i].name + l - 4, ".ttf")))
                    snprintf(paths[np++], FO_PATH, "%s/%s", d, e[i].name);
            }
        }
        fo_list_free(e);
    }
    for (int i = 0; i < np; i++) {
        FILE *f = fopen(paths[i], "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *buf = n > 0 ? malloc((size_t)n) : NULL;
        if (buf && fread(buf, 1, (size_t)n, f) == (size_t)n && userfont_build(buf, (unsigned long)n, &g_uf) == 0) {
            if (ui_user_font_set(&g_uf)) {
                g_uf_loaded = 1;
                snprintf(g_uf_name, sizeof g_uf_name, "%s", fo_basename(paths[i]));
            }
            userfont_free(&g_uf);
        }
        free(buf);
        fclose(f);
        if (g_uf_loaded) return;
    }
}
static int g_bg = 0;                          /* the default background: 0..3 */
static const int ICON_PX[3] = { 20, 24, 32 };
static int g_set_cursor;
static int g_set_top;                       /* the first settings row on screen (the list scrolls) */
enum { SET_VISIBLE = 15 };                 /* rows that fit in the panel */
enum { SET_LANG, SET_SOUND, SET_SOUNDSET, SET_WALL, SET_WALL_CLEAR, SET_ICONS, SET_MENU_THEME, SET_FONT, SET_FONTFILE, SET_BG, SET_ACCENT, SET_FOLDER, SET_FOLDER_COLOR, SET_VIEW, SET_DOWNLOAD, SET_MUSIC, SET_FTP, SET_FTP_USER, SET_FTP_PASS, SET_FTP_PORT, SET_FTP_ADDR, SET_CLOSE, SET_COUNT };
static int g_folder_style = 0;                /* 0 default icon, 1 the FLO picture, 2 the picture the user made */
#ifndef UI_CLASSIC
static void menu_glass(float x, float y, float w, float h);
#endif
#define APP_VERSION "1.0.0"
#ifdef UPDATE_TLS
typedef struct { char buf[4096]; size_t len; } MemBuf;
static UpdateInfo g_upd;               /* the newer release the check found */
static MemBuf g_upd_text;              /* its update.txt, kept to write next to the download */
static int g_upd_pending;              /* 1 while a newer version waits for the user */
#else
static UpdateInfo g_upd;
static int g_upd_pending;
#endif
static void update_check_now(void);
#ifndef UI_CLASSIC
static void dl_open(void);
#endif
static void draw_frame(void);
static uint32_t g_scr_w = 1280, g_scr_h = 720;   /* the screen size, set when it opens */
/* the newest release's update.txt: GitHub gives the file of the latest release at this address */
#define UPDATE_MANIFEST "https://github.com/oussizahou-ux/FILES-oussi-updates/releases/latest/download/update.txt"
#define UPDATE_DIR "hdd:/FILES oussi/update"
#define UPDATE_XEX "hdd:/FILES oussi/update/FILES oussi.xex"
#define UPDATE_TXT "hdd:/FILES oussi/update/update.txt"
#define INSTALL_XEX "hdd:/FILES oussi/FILES oussi.xex"
static int g_menu_theme = 0;                  /* 0 blue, 1 dark, 2 purple, 3 green, 4 warm */
static int g_view_grid = 0;                   /* 0 list, 1 tiles (the folders as big tiles, like Windows) */
/* SIML.ZIP look: the list on the left, a details card on the right (set in Settings, View row) */
static int g_siml = 0;
enum { GRID_COLS = 4, GRID_ROWS = 3, TILE_W = 280, TILE_H = 150, GRID_X = 60, GRID_Y = 136 };
static int g_folder_color = 0;                /* 0 blue, 1 green, 2 purple, 3 orange, 4 white */
static const uint32_t FOLDER_COLORS[5] = { 0xFF64D2FF, 0xFF30D158, 0xFFBF5AF2, 0xFFFF9F0A, 0xFFFFFFFF };
#include "arabic_text.h"
static bool g_modern;                        /* the glass look is on: the shapes could be drawn */
static const char *ar_or_en(int id)
{
    return (ar_text[id] && g_modern) ? ar_text[id] : g_text[id][LANG_EN];   /* the plain look has no Arabic: English */
}
#define T(id) (g_lang == LANG_AR ? ar_or_en(id) : g_text[id][g_lang])

/* ------------------------------------------------------------ drawing */

static const uint32_t COL_BG = 0xFF090B10;          /* screen clear */
static const uint32_t COL_TEXT = 0xFFF2F4F8;
static const uint32_t COL_DIM = 0xFF8E96A3;
static const uint32_t COL_TITLE = 0xFFFFC857;       /* warm gold, like the poster */
static const uint32_t COL_DIR = 0xFF64D2FF;         /* iOS cyan */
static const uint32_t COL_MARK = 0xFF30D158;        /* iOS green */
static const uint32_t COL_ERR = 0xFFFF6961;         /* iOS red */
static const uint32_t COL_ACCENT = 0xFF0A84FF;      /* iOS blue: the selection */
static const uint32_t COL_GLASS = 0xEA1B2233;       /* panels: dark glass, a little see-through */
static const uint32_t COL_EDGE = 0xFF5B6B8C;        /* panel outline */

enum { SCREEN_W = 1280, SCREEN_H = 720, CELL_W = 10, CELL_H = 20, MARGIN_X = 20,
       LIST_Y = 100, CLASSIC_ROWS = 28, MAX_COLS = 124 };
static int g_list_rows = CLASSIC_ROWS;      /* 14 in the glass look */

static void text_at(int x, int y, int scale, uint32_t argb, const char *s);

/* Every piece of text goes through here: the chosen font in the glass look, the built-in font otherwise. */
static void text_at(int x, int y, int scale, uint32_t argb, const char *s)
{
#ifndef UI_CLASSIC
    if (g_modern && scale == 1 && g_lang == LANG_AR) {
        const int idx = ui_arabic_find(s);
        if (idx >= 0) {
            ui_arabic(idx, (float)x, (float)y, argb);
            return;
        }
    }
    if (g_modern && scale == 1 && g_font == 4 && ui_user_font_ready()) {
        ui_user_text((float)x, (float)y, argb, s);
        return;
    }
    if (g_modern && scale == 1 && g_font > 0 && g_font < 4) {
        ui_text(g_font - 1, (float)x, (float)y, argb, s);
        return;
    }
#endif
    xsdk_text_draw(x, y, scale, argb, s);
}


static void put(int x, int y, uint32_t argb, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    text_at(x, y, 1, argb, buf);
}

/* a row of full blocks starting at pixel x: the background of a selection or a panel */
static void bar_at(int x, int y, uint32_t argb, int cols)
{
    char buf[3 * MAX_COLS + 1];
    int n = cols > MAX_COLS ? MAX_COLS : cols;
    for (int i = 0; i < n; i++)
        memcpy(buf + 3 * i, "\xE2\x96\x88", 3);     /* U+2588 full block */
    buf[3 * n] = 0;
    text_at(x, y, 1, argb, buf);
}

static void bar(int y, uint32_t argb, int cols)
{
    bar_at(MARGIN_X - 5, y, argb, cols);
}

/* The panel's pixel box: cols x rows cells, centred on the screen. */
typedef struct { int x, y, cols, rows; } Panel;

static Panel panel_centered(int cols, int rows, int y)
{
    Panel p = { (SCREEN_W - cols * CELL_W) / 2, y, cols, rows };
    return p;
}

/* Dark glass with a thin outline: the same look for the menu, the confirmation and the progress box. */
static void panel_draw(const Panel *p)
{
    for (int r = 0; r < p->rows; r++)
        bar_at(p->x, p->y + r * CELL_H, COL_GLASS, p->cols);

    char line[3 * MAX_COLS + 1];
    int n = p->cols > MAX_COLS ? MAX_COLS : p->cols;
    int k = 0;
    memcpy(line + k, "\xE2\x94\x8C", 3); k += 3;                      /* top left corner */
    for (int i = 1; i < n - 1; i++) { memcpy(line + k, "\xE2\x94\x80", 3); k += 3; }
    memcpy(line + k, "\xE2\x94\x90", 3); k += 3;                      /* top right corner */
    line[k] = 0;
    text_at(p->x, p->y, 1, COL_EDGE, line);

    k = 0;
    memcpy(line + k, "\xE2\x94\x94", 3); k += 3;                      /* bottom left corner */
    for (int i = 1; i < n - 1; i++) { memcpy(line + k, "\xE2\x94\x80", 3); k += 3; }
    memcpy(line + k, "\xE2\x94\x98", 3); k += 3;                      /* bottom right corner */
    line[k] = 0;
    text_at(p->x, p->y + (p->rows - 1) * CELL_H, 1, COL_EDGE, line);

    for (int r = 1; r < p->rows - 1; r++) {                              /* the two sides */
        text_at(p->x, p->y + r * CELL_H, 1, COL_EDGE, "\xE2\x94\x82");
        text_at(p->x + (n - 1) * CELL_W, p->y + r * CELL_H, 1, COL_EDGE, "\xE2\x94\x82");
    }
}

static void human_size(char *out, size_t cap, uint64_t b)
{
    if (b < 1024)
        snprintf(out, cap, "%u B", (unsigned)b);
    else if (b < 1024ull * 1024)
        snprintf(out, cap, "%.1f KB", (double)b / 1024.0);
    else if (b < 1024ull * 1024 * 1024)
        snprintf(out, cap, "%.1f MB", (double)b / (1024.0 * 1024.0));
    else
        snprintf(out, cap, "%.2f GB", (double)b / (1024.0 * 1024.0 * 1024.0));
}

/* ------------------------------------------------------------ sounds */

typedef enum { SFX_MOVE, SFX_SELECT, SFX_BACK, SFX_MARK, SFX_DONE, SFX_ERROR, SFX_INTRO, SFX_COUNT } Sfx;

typedef struct { uint16_t hz; uint16_t ms; } Note;      /* hz 0 = silence; ms 0 ends the list */

static const Note k_move[]   = { { 1250, 16 }, { 0, 0 } };
static const Note k_select[] = { { 660, 35 }, { 880, 45 }, { 0, 0 } };
static const Note k_back[]   = { { 520, 40 }, { 390, 55 }, { 0, 0 } };
static const Note k_mark[]   = { { 990, 30 }, { 0, 0 } };
static const Note k_done[]   = { { 523, 70 }, { 659, 70 }, { 784, 110 }, { 0, 0 } };
static const Note k_error[]  = { { 220, 110 }, { 0, 25 }, { 165, 170 }, { 0, 0 } };
static const Note k_intro[]  = { { 392, 90 }, { 523, 90 }, { 659, 90 }, { 784, 220 }, { 0, 0 } };

static const Note *const g_sfx_seq[SFX_COUNT] = { k_move, k_select, k_back, k_mark, k_done, k_error, k_intro };

/* Sound sets, chosen in the settings: the tones of each effect. Written for this app. */
static const Note s_ios_move[] = { { 2100, 10 }, { 0, 0 } };
static const Note s_ios_select[] = { { 1568, 22 }, { 2093, 30 }, { 0, 0 } };
static const Note s_ios_back[] = { { 1319, 22 }, { 988, 30 }, { 0, 0 } };
static const Note s_ios_mark[] = { { 1760, 18 }, { 0, 0 } };
static const Note s_ios_done[] = { { 1568, 40 }, { 2093, 40 }, { 2637, 80 }, { 0, 0 } };
static const Note s_ios_error[] = { { 330, 60 }, { 0, 20 }, { 330, 60 }, { 0, 0 } };
static const Note s_ios_intro[] = { { 1319, 60 }, { 1568, 60 }, { 2093, 60 }, { 2637, 140 }, { 0, 0 } };
static const Note s_win_move[] = { { 880, 12 }, { 0, 0 } };
static const Note s_win_select[] = { { 523, 60 }, { 784, 90 }, { 0, 0 } };
static const Note s_win_back[] = { { 784, 60 }, { 523, 90 }, { 0, 0 } };
static const Note s_win_mark[] = { { 1046, 40 }, { 0, 0 } };
static const Note s_win_done[] = { { 659, 90 }, { 784, 90 }, { 1046, 180 }, { 0, 0 } };
static const Note s_win_error[] = { { 311, 120 }, { 0, 30 }, { 233, 240 }, { 0, 0 } };
static const Note s_win_intro[] = { { 523, 120 }, { 659, 120 }, { 784, 120 }, { 1046, 300 }, { 0, 0 } };
static const Note s_ps_move[] = { { 1500, 8 }, { 0, 0 } };
static const Note s_ps_select[] = { { 1200, 26 }, { 1800, 34 }, { 0, 0 } };
static const Note s_ps_back[] = { { 900, 26 }, { 600, 34 }, { 0, 0 } };
static const Note s_ps_mark[] = { { 1350, 22 }, { 0, 0 } };
static const Note s_ps_done[] = { { 1200, 46 }, { 1500, 46 }, { 1800, 46 }, { 2400, 120 }, { 0, 0 } };
static const Note s_ps_error[] = { { 260, 90 }, { 0, 25 }, { 200, 120 }, { 0, 0 } };
static const Note s_ps_intro[] = { { 1200, 70 }, { 1500, 70 }, { 1800, 70 }, { 2400, 180 }, { 0, 0 } };
enum { SOUNDSET_DEFAULT, SOUNDSET_IOS, SOUNDSET_WINDOWS, SOUNDSET_PS, SOUNDSET_COUNT };
static const Note *const g_sfx_sets[SOUNDSET_COUNT][SFX_COUNT] = {
    { k_move, k_select, k_back, k_mark, k_done, k_error, k_intro },
    { s_ios_move, s_ios_select, s_ios_back, s_ios_mark, s_ios_done, s_ios_error, s_ios_intro },
    { s_win_move, s_win_select, s_win_back, s_win_mark, s_win_done, s_win_error, s_win_intro },
    { s_ps_move, s_ps_select, s_ps_back, s_ps_mark, s_ps_done, s_ps_error, s_ps_intro },
};
static int g_sound_set = SOUNDSET_DEFAULT;

static volatile int g_sfx_request = -1;             /* written by the UI, read by the audio thread */
static volatile int g_audio_quit;
static pthread_t g_audio_thread;
static bool g_audio_running;

static void sfx(Sfx s)
{
    __atomic_store_n(&g_sfx_request, (int)s, __ATOMIC_RELEASE);
}

/* sine from a polynomial, so no maths library is needed; p is a phase in [0, 1) */
static float fast_sin(float p)
{
    float x = (p - 0.5f) * 6.2831853f;               /* -pi .. pi */
    float x2 = x * x;
    return x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f *
           (1.0f - x2 / 110.0f * (1.0f - x2 / 156.0f))))));
}

typedef struct {
    const Note *seq;
    int index;
    uint32_t left, total;
    float phase;
} Voice;

static void voice_start(Voice *v, int kind)
{
    v->seq = g_sfx_sets[g_sound_set][kind];
    v->index = 0;
    v->left = 0;
    v->total = 0;
    v->phase = 0.0f;
}

static float voice_next(Voice *v)
{
    while (v->seq && v->left == 0) {
        const Note *n = &v->seq[v->index];
        if (n->ms == 0) {
            v->seq = NULL;
            return 0.0f;
        }
        v->total = (uint32_t)n->ms * (XSDK_AUDIO_RATE_HZ / 1000u);
        v->left = v->total;
        v->index++;
        v->phase = 0.0f;
    }
    if (!v->seq)
        return 0.0f;
    const Note *n = &v->seq[v->index - 1];
    float out = 0.0f;
    if (n->hz) {
        uint32_t pos = v->total - v->left;
        float env = 1.0f;
        if (pos < 96)
            env = (float)pos / 96.0f;                /* 2 ms in */
        if (v->left < 288 && (float)v->left / 288.0f < env)
            env = (float)v->left / 288.0f;           /* 6 ms out */
        out = fast_sin(v->phase) * env * 0.22f;
        v->phase += (float)n->hz / (float)XSDK_AUDIO_RATE_HZ;
        if (v->phase >= 1.0f)
            v->phase -= 1.0f;
    }
    v->left--;
    return out;
}

static void *audio_main(void *arg)
{
    (void)arg;
    Voice voice = { 0 };
    while (!__atomic_load_n(&g_audio_quit, __ATOMIC_ACQUIRE)) {
        float *frame = NULL;
        NTSTATUS st = xsdk_audio_next_frame(100, &frame);
        if (st == STATUS_IO_TIMEOUT)
            continue;
        if (!NT_SUCCESS(st))
            break;
        int req = __atomic_exchange_n(&g_sfx_request, -1, __ATOMIC_ACQ_REL);
        if (req >= 0 && req < SFX_COUNT && g_sound_on)
            voice_start(&voice, req);
        for (int i = 0; i < XSDK_AUDIO_FRAME_FLOATS; i++)
            frame[i] = 0.0f;
        for (int i = 0; i < XSDK_AUDIO_FRAME_SAMPLES; i++) {
            float sample = voice_next(&voice);
            frame[XSDK_AUDIO_FRONT_LEFT * XSDK_AUDIO_FRAME_SAMPLES + i] = sample;
            frame[XSDK_AUDIO_FRONT_RIGHT * XSDK_AUDIO_FRAME_SAMPLES + i] = sample;
        }
        player_mix(frame + XSDK_AUDIO_FRONT_LEFT * XSDK_AUDIO_FRAME_SAMPLES,
                   frame + XSDK_AUDIO_FRONT_RIGHT * XSDK_AUDIO_FRAME_SAMPLES,
                   XSDK_AUDIO_FRAME_SAMPLES, 0.6f);
        stream_audio_mix(frame + XSDK_AUDIO_FRONT_LEFT * XSDK_AUDIO_FRAME_SAMPLES,
                         frame + XSDK_AUDIO_FRONT_RIGHT * XSDK_AUDIO_FRAME_SAMPLES,
                         XSDK_AUDIO_FRAME_SAMPLES, 1.0f);
        xsdk_audio_queue_frame();
    }
    return NULL;
}

static void audio_start(void)
{
    NTSTATUS st = xsdk_audio_open(0);
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("files: xsdk_audio_open failed: 0x%08X (no sound)", (unsigned)st);
        return;
    }
    if (pthread_create(&g_audio_thread, NULL, audio_main, NULL) != 0) {
        xsdk_log_write("files: audio thread failed (no sound)");
        xsdk_audio_close();
        return;
    }
    g_audio_running = true;
}

static void audio_stop(void)
{
    if (!g_audio_running)
        return;
    __atomic_store_n(&g_audio_quit, 1, __ATOMIC_RELEASE);
    xsdk_audio_close();
    pthread_join(g_audio_thread, NULL);
    g_audio_running = false;
}

/* ------------------------------------------------------------ settings (language, sound) */

#define CONFIG_PATH "game:/FILES_oussi.cfg"

static void config_load(void)
{
    FILE *f = fopen(CONFIG_PATH, "r");
    if (!f) {
        if (xsdk_system_language() == XSDK_LANGUAGE_SPANISH)
            g_lang = LANG_ES;
        return;
    }
    int lang = 0, sound = 1, icons = 1, accent = 0, font = 0, bg = 0, fstyle = 0, fcolor = 0, view = 0, sset = 0, mtheme = 0;
    const int got = fscanf(f, "lang=%d sound=%d icon=%d accent=%d font=%d bg=%d folder=%d fcolor=%d view=%d sset=%d mtheme=%d", &lang, &sound, &icons, &accent, &font, &bg, &fstyle, &fcolor, &view, &sset, &mtheme);
    if (got >= 9) {                                   /* 0 list, 1 tiles, 2 normal (SIML.ZIP) */
        g_view_grid = view == 1 ? 1 : 0;
        g_siml = view == 2 ? 1 : 0;
    }
    if (got >= 10 && sset >= 0 && sset < SOUNDSET_COUNT) g_sound_set = sset;
    if (got >= 11 && mtheme >= 0 && mtheme < 5) g_menu_theme = mtheme;
    if (got >= 8) {
        if (fstyle >= 0 && fstyle <= 2) g_folder_style = fstyle;
        if (fcolor >= 0 && fcolor < 5) g_folder_color = fcolor;
    }
    if (got >= 6) {
        if (font >= 0 && font <= 4) g_font = font;
        if (bg >= 0 && bg < 4) g_bg = bg;
    }
    if (got >= 2) {
        if (got >= 3 && icons >= 0 && icons < 3)
            g_icon_size = icons;
        if (got == 4 && accent >= 0 && accent < 4)
            g_accent = accent;
        if (lang >= 0 && lang < LANG_COUNT)
            g_lang = lang;
        g_sound_on = sound != 0;
    }
    fclose(f);
}

static void config_save(void)
{
    FILE *f = fopen(CONFIG_PATH, "w");
    if (!f)
        return;
    fprintf(f, "lang=%d sound=%d icon=%d accent=%d font=%d bg=%d folder=%d fcolor=%d view=%d sset=%d mtheme=%d\n", g_lang, g_sound_on ? 1 : 0, g_icon_size, g_accent, g_font, g_bg, g_folder_style, g_folder_color, g_siml ? 2 : (g_view_grid ? 1 : 0), g_sound_set, g_menu_theme);
    fclose(f);
}

static void lang_step(int dir)
{
    g_lang = (g_lang + dir + LANG_COUNT) % LANG_COUNT;
    if (!g_modern && g_lang == LANG_AR)
        g_lang = dir > 0 ? LANG_EN : LANG_TN;      /* the plain look skips Arabic */
    config_save();
}

/* ------------------------------------------------------------ browser state */

#define MAX_CLIP 256

typedef struct {
    char path[FO_PATH];             /* "" = list of drives */
    FoEntry *list;
    int count;
    uint8_t *marked;
    int cursor, top;
} Browser;

static Browser g_b;

static struct {
    char paths[MAX_CLIP][FO_PATH];
    int count;
    bool move;
} g_clip;

static const char *const g_drives[] = { "hdd:", "usb0:", "usb1:", "mu0:", "mu1:", "dvd:", "game:" };
#define DRIVE_COUNT ((int)(sizeof g_drives / sizeof g_drives[0]))

static char g_status[256];
static uint32_t g_status_color = COL_DIM;
static int g_status_frames;

static void set_status(uint32_t color, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_status, sizeof g_status, fmt, ap);
    va_end(ap);
    g_status_color = color;
    g_status_frames = 60 * 6;
}

static void browser_free(Browser *b)
{
    fo_list_free(b->list);
    free(b->marked);
    b->list = NULL;
    b->marked = NULL;
    b->count = 0;
}

static bool browser_load(Browser *b, const char *path)
{
    FoEntry *list = NULL;
    int n = 0;
    if (path[0]) {
        if (fo_list(path, &list, &n) != FO_OK) {
            set_status(COL_ERR, "%s", T(S_NOT_READY));
            sfx(SFX_ERROR);
            return false;
        }
    } else {
        list = (FoEntry *)calloc((size_t)DRIVE_COUNT, sizeof(FoEntry));
        if (!list)
            return false;
        for (int i = 0; i < DRIVE_COUNT; i++) {
            strcpy(list[i].name, g_drives[i]);
            list[i].is_dir = 1;
        }
        n = DRIVE_COUNT;
    }
    browser_free(b);
    b->list = list;
    b->count = n;
    b->marked = (uint8_t *)calloc((size_t)(n ? n : 1), 1);
    snprintf(b->path, sizeof b->path, "%s", path);
    b->cursor = 0;
    b->top = 0;
    return true;
}

static void parent_of(const char *path, char *out, size_t cap)
{
    snprintf(out, cap, "%s", path);
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '/' || out[n - 1] == '\\'))
        out[--n] = 0;
    while (n > 0 && out[n - 1] != '/' && out[n - 1] != '\\' && out[n - 1] != ':')
        out[--n] = 0;
    if (n > 0 && out[n - 1] == ':') {
        out[0] = 0;                   /* back from a drive root to the drive list */
        return;
    }
    while (n > 1 && (out[n - 1] == '/' || out[n - 1] == '\\') && out[n - 2] != ':')
        out[--n] = 0;
    if (n == 0)
        out[0] = 0;
    else if (out[n - 1] == ':')
        out[0] = 0;
}

static void enter_dir(Browser *b, const char *name)
{
    char next[FO_PATH];
    if (b->path[0] == 0)
        snprintf(next, sizeof next, "%s/", name);          /* "hdd:" -> "hdd:/" */
    else if (fo_join(next, sizeof next, b->path, name) != FO_OK)
        return;
    browser_load(b, next);
}

static void go_up(Browser *b)
{
    if (b->path[0] == 0)
        return;
    char up[FO_PATH];
    char old[FO_NAME];
    snprintf(old, sizeof old, "%s", fo_basename(b->path));
    size_t ol = strlen(old);
    while (ol && (old[ol - 1] == '/' || old[ol - 1] == '\\'))
        old[--ol] = 0;
    parent_of(b->path, up, sizeof up);
    if (browser_load(b, up)) {
        for (int i = 0; i < b->count; i++) {                /* put the cursor back on the folder we left */
            if (!strcasecmp(b->list[i].name, old)) {
                b->cursor = i;
                b->top = i > g_list_rows / 2 ? i - g_list_rows / 2 : 0;
                break;
            }
        }
    }
}

static int marked_count(const Browser *b)
{
    int n = 0;
    for (int i = 0; i < b->count; i++)
        n += b->marked[i] ? 1 : 0;
    return n;
}

/* Full paths of what the user means: the marked entries, or the one under the cursor. */
static int collect_selection(const Browser *b, char out[][FO_PATH], int max)
{
    int n = 0;
    if (b->path[0] == 0 || b->count == 0)
        return 0;
    int m = marked_count(b);
    for (int i = 0; i < b->count && n < max; i++) {
        if ((m && b->marked[i]) || (!m && i == b->cursor)) {
            if (fo_join(out[n], FO_PATH, b->path, b->list[i].name) == FO_OK)
                n++;
        }
    }
    return n;
}

/* ------------------------------------------------------------ background job */

typedef enum { JOB_COPY, JOB_MOVE, JOB_DELETE, JOB_UNZIP, JOB_ZIP } JobKind;

static struct {
    FileJob fj;
    JobKind kind;
    char (*items)[FO_PATH];
    int count;
    char dest[FO_PATH];
    char password[64];
    char made[FO_PATH];         /* the folder this job created (so a failed try can remove exactly it) */
    int result;
    volatile int finished;
    pthread_t thread;
    bool running;
} g_job;

static void *job_main(void *arg)
{
    (void)arg;
    FileJob *j = &g_job.fj;
    int rc = FO_OK;

    /* total work, for the progress bar */
    uint64_t total = 0;
    if (g_job.kind == JOB_COPY || g_job.kind == JOB_MOVE || g_job.kind == JOB_ZIP)
        for (int i = 0; i < g_job.count; i++)
            total += fo_tree_size(g_job.items[i]);
    if (total) {
        uint64_t kb = (total + 1023) >> 10;
        j->total_kb = kb > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)kb;
    }

    if (g_job.kind == JOB_ZIP) {                 /* one archive from all the items */
        rc = fo_create_zip(j, g_job.items, g_job.count, g_job.dest);
        g_job.result = rc;
        __atomic_store_n(&g_job.finished, 1, __ATOMIC_RELEASE);
        return NULL;
    }

    for (int i = 0; i < g_job.count && rc != FO_ERR_CANCEL; i++) {
        const char *src = g_job.items[i];
        char name[FO_NAME], dst[FO_PATH], uniq[FO_NAME];
        snprintf(name, sizeof name, "%s", fo_basename(src));
        size_t nl = strlen(name);
        while (nl && (name[nl - 1] == '/' || name[nl - 1] == '\\'))
            name[--nl] = 0;

        switch (g_job.kind) {
        case JOB_COPY:
        case JOB_MOVE:
            if (fo_unique_name(uniq, sizeof uniq, g_job.dest, name) != FO_OK ||
                fo_join(dst, sizeof dst, g_job.dest, uniq) != FO_OK) {
                __atomic_add_fetch(&j->errors, 1, __ATOMIC_RELAXED);
                continue;
            }
            rc = g_job.kind == JOB_COPY ? fo_copy_tree(j, src, dst) : fo_move(j, src, dst);
            if (rc == FO_ERR_INTO_SELF) {
                __atomic_add_fetch(&j->errors, 1, __ATOMIC_RELAXED);
                rc = FO_OK;
            }
            break;
        case JOB_DELETE:
            rc = fo_delete_tree(j, src);
            break;
        case JOB_ZIP:
            break;
        case JOB_UNZIP: {
            char base[FO_NAME];
            snprintf(base, sizeof base, "%s", name);
            char *dot = strrchr(base, '.');
            if (dot)
                *dot = 0;
            if (!base[0])
                snprintf(base, sizeof base, "extracted");
            if (fo_unique_name(uniq, sizeof uniq, g_job.dest, base) != FO_OK ||
                fo_join(dst, sizeof dst, g_job.dest, uniq) != FO_OK) {
                rc = FO_ERR_PATH;
                break;
            }
            snprintf(g_job.made, sizeof g_job.made, "%s", dst);
            const size_t sl = strlen(src);
            if (sl > 4 && !strcasecmp(src + sl - 4, ".iso"))
                rc = iso_extract(src, dst, fo_mkdirs) == 0 ? FO_OK : FO_ERR_PATH;
            else if ((sl > 7 && !strcasecmp(src + sl - 7, ".tar.gz")) || (sl > 4 && !strcasecmp(src + sl - 4, ".tgz"))) {
                /* gunzip to a temporary tar on the drive, then extract the tar */
                static const char tmp_tar[] = "hdd:/FLO/tmp_extract.tar";
                rc = gz_to_file(src, tmp_tar) == 0 && tar_extract(tmp_tar, dst, fo_mkdirs) == 0 ? FO_OK : FO_ERR_ZIP;
                remove(tmp_tar);
            } else if (sl > 4 && !strcasecmp(src + sl - 4, ".tar")) {
                rc = tar_extract(src, dst, fo_mkdirs) == 0 ? FO_OK : FO_ERR_ZIP;
            } else if (sl > 3 && !strcasecmp(src + sl - 3, ".gz")) {
                /* a single gzipped file: its name without the .gz goes into the destination */
                char out[FO_PATH];
                const char *base = strrchr(src, '/');
                base = base ? base + 1 : src;
                snprintf(out, sizeof out, "%s/%.*s", dst, (int)(strlen(base) - 3), base);
                rc = fo_mkdirs(dst) == FO_OK && gz_to_file(src, out) == 0 ? FO_OK : FO_ERR_ZIP;
            }
            else if (sl > 3 && !strcasecmp(src + sl - 3, ".7z"))
                rc = fo_extract_7z_pw(j, src, dst, g_job.password[0] ? g_job.password : NULL);
            else
                rc = fo_extract_zip_pw(j, src, dst, g_job.password[0] ? g_job.password : NULL);
            break;
        }
        }
        if (rc != FO_OK && rc != FO_ERR_CANCEL)
            __atomic_add_fetch(&j->errors, 1, __ATOMIC_RELAXED);
        if (rc != FO_ERR_CANCEL)
            rc = FO_OK;                  /* keep going with the next item */
    }
    g_job.result = rc;
    __atomic_store_n(&g_job.finished, 1, __ATOMIC_RELEASE);
    return NULL;
}

static char g_next_pw[64];
static char g_job_archive[FO_PATH];      /* the archive of the current unzip job, kept after its items are freed */

static bool job_start(JobKind kind, char (*items)[FO_PATH], int count, const char *dest)
{
    memset(&g_job, 0, sizeof g_job);
    snprintf(g_job.password, sizeof g_job.password, "%s", g_next_pw);
    g_next_pw[0] = 0;
    fo_job_init(&g_job.fj);
    g_job.kind = kind;
    g_job.items = (char (*)[FO_PATH])malloc((size_t)count * FO_PATH);
    if (!g_job.items)
        return false;
    memcpy(g_job.items, items, (size_t)count * FO_PATH);
    g_job.count = count;
    snprintf(g_job_archive, sizeof g_job_archive, "%s", count > 0 ? items[0] : "");
    snprintf(g_job.dest, sizeof g_job.dest, "%s", dest);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 512 * 1024);
    if (pthread_create(&g_job.thread, &attr, job_main, NULL) != 0) {
        pthread_attr_destroy(&attr);
        free(g_job.items);
        return false;
    }
    pthread_attr_destroy(&attr);
    g_job.running = true;
    return true;
}

static void job_finish(void)
{
    pthread_join(g_job.thread, NULL);
    g_job.running = false;
    free(g_job.items);
    g_job.items = NULL;
}

/* ------------------------------------------------------------ input */

typedef struct {
    uint16_t down, pressed;           /* held now / newly pressed this frame */
    int stick_y;
    int lt_pressed, rt_pressed;       /* the triggers, pressed this frame */
} Pad;

static Pad read_pad(void)
{
    static uint16_t prev;
    static int hold_up, hold_down, hold_left, hold_right;
    INPUT_STATE in = { 0 };
    if (XamInputGetState(0, 0, &in) != ERROR_SUCCESS)
        in = (INPUT_STATE){ 0 };
    uint16_t b = (uint16_t)in.gamepad.buttons;
    if (in.gamepad.thumb_ly > 16000)
        b |= PAD_UP;
    if (in.gamepad.thumb_ly < -16000)
        b |= PAD_DOWN;
    if (in.gamepad.thumb_lx > 16000)
        b |= PAD_RIGHT;
    if (in.gamepad.left_trigger > 128)
        b |= PAD_LT;
    if (in.gamepad.right_trigger > 128)
        b |= PAD_RT;
    if (in.gamepad.thumb_lx < -16000)
        b |= PAD_LEFT;

    static int lt_prev, rt_prev;
    Pad p = { b, (uint16_t)(b & ~prev), 0, 0, 0 };
    p.lt_pressed = in.gamepad.left_trigger > 128 && !lt_prev;
    p.rt_pressed = in.gamepad.right_trigger > 128 && !rt_prev;
    lt_prev = in.gamepad.left_trigger > 128;
    rt_prev = in.gamepad.right_trigger > 128;
    /* auto-repeat for up / down */
    hold_up = (b & PAD_UP) ? hold_up + 1 : 0;
    hold_down = (b & PAD_DOWN) ? hold_down + 1 : 0;
    if (hold_up > 20 && hold_up % 4 == 0)
        p.pressed |= PAD_UP;
    if (hold_down > 20 && hold_down % 4 == 0)
        p.pressed |= PAD_DOWN;
    /* the same for left / right, from the stick or the D-pad */
    hold_left = (b & PAD_LEFT) ? hold_left + 1 : 0;
    hold_right = (b & PAD_RIGHT) ? hold_right + 1 : 0;
    if (hold_left > 20 && hold_left % 4 == 0)
        p.pressed |= PAD_LEFT;
    if (hold_right > 20 && hold_right % 4 == 0)
        p.pressed |= PAD_RIGHT;
    prev = b;
    return p;
}

/* ------------------------------------------------------------ modes */

typedef enum { MODE_BROWSE, MODE_MENU, MODE_CONFIRM, MODE_BUSY, MODE_PASSWORD, MODE_PICK_WALL, MODE_SETTINGS, MODE_MUSIC, MODE_UPDATE, MODE_EDITOR, MODE_DOWNLOAD } Mode;
static int g_pick_for = 0;                  /* 0: a wallpaper (PNG, GIF); 1: a font file (OTF, TTF) */

typedef enum {
    M_COPY, M_MOVE, M_PASTE, M_NEWDIR, M_MARKALL, M_UNMARK, M_MAKEZIP, M_UNZIP, M_WALL, M_SOUND, M_LANG, M_DELETE, M_CLOSE, M_COUNT
} MenuItem;

static const int g_menu_text[M_COUNT] = {
    S_COPY, S_MOVE, S_PASTE, S_NEWDIR, S_MARKALL, S_UNMARK, S_MAKEZIP, S_UNZIP, S_WALL, S_SOUND_ON, S_LANG, S_DELETE, S_CLOSE
};

static Mode g_mode = MODE_BROWSE;
static int g_menu_cursor;
static bool g_quit;
static int g_pending_delete;
enum { INTRO_FRAMES = 1000000, INTRO_RING_FRAMES = 0 };  /* the picture stays until Start is pressed (no timer); no ring */
#ifndef UI_CLASSIC
static int g_intro_frames = INTRO_FRAMES + INTRO_RING_FRAMES;   /* the ring first, then the picture */
#else
static int g_intro_frames = INTRO_FRAMES;
#endif

static void clip_set(bool move)
{
    char sel[MAX_CLIP][FO_PATH];
    int n = collect_selection(&g_b, sel, MAX_CLIP);
    if (!n) {
        set_status(COL_ERR, "%s", g_b.path[0] ? T(S_NOTHING) : T(S_ROOT_NO));
        sfx(SFX_ERROR);
        return;
    }
    memcpy(g_clip.paths, sel, (size_t)n * FO_PATH);
    g_clip.count = n;
    g_clip.move = move;
    set_status(COL_TEXT, move ? T(S_CLIP_MOVE) : T(S_CLIP_COPY), n);
    sfx(SFX_SELECT);
}

static void start_job_or_error(JobKind kind, char (*items)[FO_PATH], int count, const char *dest)
{
    if (job_start(kind, items, count, dest)) {
        g_mode = MODE_BUSY;
        sfx(SFX_SELECT);
    } else {
        set_status(COL_ERR, "%s", T(S_FAILED));
        sfx(SFX_ERROR);
    }
}

static void pick_load(const char *path);

static void menu_run(MenuItem m)
{
    g_mode = MODE_BROWSE;
    switch (m) {
    case M_COPY:
        clip_set(false);
        break;
    case M_MOVE:
        clip_set(true);
        break;
    case M_PASTE:
        if (g_b.path[0] == 0) {
            set_status(COL_ERR, "%s", T(S_ROOT_NO));
            sfx(SFX_ERROR);
        } else if (!g_clip.count) {
            set_status(COL_ERR, "%s", T(S_NO_CLIP));
            sfx(SFX_ERROR);
        } else {
            start_job_or_error(g_clip.move ? JOB_MOVE : JOB_COPY, g_clip.paths, g_clip.count, g_b.path);
            if (g_clip.move && g_mode == MODE_BUSY)
                g_clip.count = 0;
        }
        break;
    case M_DELETE: {
        char sel[MAX_CLIP][FO_PATH];
        int n = collect_selection(&g_b, sel, MAX_CLIP);
        if (!n) {
            set_status(COL_ERR, "%s", g_b.path[0] ? T(S_NOTHING) : T(S_ROOT_NO));
            sfx(SFX_ERROR);
        } else {
            g_pending_delete = n;
            g_mode = MODE_CONFIRM;
        }
        break;
    }
    case M_UNZIP: {
        char sel[MAX_CLIP][FO_PATH];
        int n = collect_selection(&g_b, sel, MAX_CLIP);
        int zips = 0;
        for (int i = 0; i < n; i++) {
            size_t l = strlen(sel[i]);
            const int is_zip = l > 4 && !strcasecmp(sel[i] + l - 4, ".zip");
            const int is_7z = l > 3 && !strcasecmp(sel[i] + l - 3, ".7z");
            const int is_iso = l > 4 && !strcasecmp(sel[i] + l - 4, ".iso");
            const int is_tar = (l > 4 && !strcasecmp(sel[i] + l - 4, ".tar")) || (l > 7 && !strcasecmp(sel[i] + l - 7, ".tar.gz"))
                               || (l > 4 && !strcasecmp(sel[i] + l - 4, ".tgz"));
            const int is_gz = !is_tar && l > 3 && !strcasecmp(sel[i] + l - 3, ".gz");
            if ((is_zip || is_7z || is_iso || is_tar || is_gz) && !fo_is_dir(sel[i])) {
                if (zips != i)
                    memcpy(sel[zips], sel[i], FO_PATH);
                zips++;
            }
        }
        if (!zips) {
            set_status(COL_ERR, "%s", T(S_NOT_ZIP));
            sfx(SFX_ERROR);
        } else {
            start_job_or_error(JOB_UNZIP, sel, zips, g_b.path);
        }
        break;
    }
    case M_MAKEZIP: {
        char sel[MAX_CLIP][FO_PATH];
        int n = collect_selection(&g_b, sel, MAX_CLIP);
        if (g_b.path[0] == 0) {
            set_status(COL_ERR, "%s", T(S_ROOT_NO));
            sfx(SFX_ERROR);
        } else if (!n) {
            set_status(COL_ERR, "%s", T(S_NOTHING));
            sfx(SFX_ERROR);
        } else {
            /* named after the one item, or after the folder when several are chosen */
            char base[FO_NAME];
            const char *from = n == 1 ? sel[0] : g_b.path;
            snprintf(base, sizeof base, "%s", fo_basename(from));
            size_t bl = strlen(base);
            while (bl && (base[bl - 1] == '/' || base[bl - 1] == '\\'))
                base[--bl] = 0;
            if (!base[0])
                snprintf(base, sizeof base, "archive");
            char zip[FO_PATH];
            for (int k = 0; k < 1000; k++) {
                char cand[FO_NAME];
                if (k == 0) snprintf(cand, sizeof cand, "%s.zip", base);
                else snprintf(cand, sizeof cand, "%s (%d).zip", base, k);
                if (fo_join(zip, sizeof zip, g_b.path, cand) == FO_OK && !fo_exists(zip))
                    break;
            }
            start_job_or_error(JOB_ZIP, sel, n, zip);
        }
        break;
    }
    case M_WALL:
        { char start[FO_PATH]; pick_folder_for(0, start, sizeof start); pick_load(start); }
        g_pick_for = 0;
        g_mode = MODE_PICK_WALL;
        break;
    case M_NEWDIR: {
        if (g_b.path[0] == 0) {
            set_status(COL_ERR, "%s", T(S_ROOT_NO));
            sfx(SFX_ERROR);
            break;
        }
        char name[FO_NAME], full[FO_PATH];
        if (fo_unique_name(name, sizeof name, g_b.path, T(S_NEWDIR)) == FO_OK &&
            fo_join(full, sizeof full, g_b.path, name) == FO_OK && fo_mkdirs(full) == FO_OK) {
            char keep[FO_PATH];
            snprintf(keep, sizeof keep, "%s", g_b.path);
            browser_load(&g_b, keep);
            for (int i = 0; i < g_b.count; i++)
                if (!strcmp(g_b.list[i].name, name)) {
                    g_b.cursor = i;
                    g_b.top = i > g_list_rows / 2 ? i - g_list_rows / 2 : 0;
                }
            sfx(SFX_DONE);
        } else {
            set_status(COL_ERR, "%s", T(S_FAILED));
            sfx(SFX_ERROR);
        }
        break;
    }
    case M_MARKALL:
        for (int i = 0; i < g_b.count; i++)
            g_b.marked[i] = 1;
        break;
    case M_UNMARK:
        if (g_b.marked)
            memset(g_b.marked, 0, (size_t)g_b.count);
        break;
    case M_LANG:
        lang_step(1);
        break;
    case M_SOUND:
        g_sound_on = !g_sound_on;
        config_save();
        if (g_sound_on)
            sfx(SFX_SELECT);
        break;
    case M_CLOSE:
    case M_COUNT:
        break;
    }
}

static void clamp_cursor(Browser *b)
{
    if (g_view_grid) {
        if (b->cursor >= b->count) b->cursor = b->count - 1;
        if (b->cursor < 0) b->cursor = 0;
        const int row = b->cursor / GRID_COLS, top_row = b->top / GRID_COLS;
        if (row < top_row) b->top = row * GRID_COLS;
        if (row >= top_row + GRID_ROWS) b->top = (row - GRID_ROWS + 1) * GRID_COLS;
        if (b->top < 0) b->top = 0;
        return;
    }
    if (b->cursor >= b->count)
        b->cursor = b->count - 1;
    if (b->cursor < 0)
        b->cursor = 0;
    if (b->cursor < b->top)
        b->top = b->cursor;
    if (b->cursor >= b->top + g_list_rows)
        b->top = b->cursor - g_list_rows + 1;
}

/* ------------------------------------------------------------ password keyboard */

/* the menus' colours (Settings: Menu colour): the panel, and the lighter glow toward the right */
static const uint32_t MENU_BASE[5] = { 0xD8163C8C, 0xD8101820, 0xD82C1A5C, 0xD80F3D2A, 0xD85A2412 };
static const uint32_t MENU_GLOW[5] = { 0x6032A6F0, 0x40485C78, 0x609650F0, 0x6050D090, 0x60FF9448 };
/* blue, green, purple, orange: the accent colours (Settings) */
static const uint32_t ACCENTS[4] = { 0x0A84FF, 0x30D158, 0xBF5AF2, 0xFF9F0A };
/* the keyboard rows, in the iPad QWERTY order: digits, then the letters, then the last row with symbols */
static const char *const KB_ROWS[4] = { "1234567890", "qwertyuiop", "asdfghjkl", "zxcvbnm_-.@" };
#define KB_COLS 10
static int kb_row_len(int r) { return (int)strlen(KB_ROWS[r]); }
static int g_kb_row, g_kb_col;
static char g_pw[64];
static char g_pw_archive[FO_PATH];        /* the protected archive */
static char g_pw_dest[FO_PATH];           /* where it goes */
static char g_pw_hint[128];
static int g_kb_for = 0;                   /* 0: the archive password; 1 FTP user, 2 FTP password, 3 FTP port */               /* why we ask: "protected" or "wrong password" */

#ifndef UI_CLASSIC
static void glass_panel(float x, float y, float w, float h, float r);
#endif

/* ------------------------------------------------------------ wallpaper picker */

#define WALL_CFG "game:/FILES_oussi_wall.txt"
static Browser g_pick;
static char g_wall_path[FO_PATH];

static bool is_image(const char *name)
{
    const size_t l = strlen(name);
    return (l > 4 && (!strcasecmp(name + l - 4, ".png") || !strcasecmp(name + l - 4, ".gif")));
}

static bool is_font_file(const char *name)
{
    const size_t l = strlen(name);
    return (l > 4 && (!strcasecmp(name + l - 4, ".otf") || !strcasecmp(name + l - 4, ".ttf")));
}

/* Keeps the folders and the picture files (or the font files, when a font is being picked). */
static void pick_filter(Browser *b)
{
    int k = 0;
    for (int i = 0; i < b->count; i++) {
        const bool keep = g_pick_for == 1 ? is_font_file(b->list[i].name) : is_image(b->list[i].name);
        if (b->list[i].is_dir || keep) {
            b->list[k] = b->list[i];
            b->marked[k] = 0;
            k++;
        }
    }
    b->count = k;
    if (b->cursor >= k) b->cursor = k ? k - 1 : 0;
    b->top = 0;
}

static void pick_load(const char *path)
{
    if (!browser_load(&g_pick, path))
        return;
    pick_filter(&g_pick);
}

static void wallpaper_save_path(const char *path)
{
    char rel[FO_PATH];
    path_to_store(path, rel, sizeof rel);
    FILE *f = fopen(WALL_CFG, "w");
    if (!f) return;
    fprintf(f, "%s\n", rel);
    fclose(f);
}

/* Decodes the picture and makes it the background. False, with the reason in the status line. */
/* Loads the picture as the background: every frame of an animation, or the one of a still picture. */
static bool wallpaper_load_frames(const char *path, int *out_count)
{
    static WallFrame frames[40];
    const int n = wallpaper_decode_anim(path, frames, 40);
    if (n < 0) {
        set_status(COL_ERR, "%s", wallpaper_error_text(n));
        sfx(SFX_ERROR);
        return false;
    }
#ifndef UI_CLASSIC
    if (g_modern) {
        static const uint16_t *pp[40];
        static uint32_t dl[40];
        for (int i = 0; i < n; i++) {
            pp[i] = frames[i].px;
            dl[i] = frames[i].delay_ms;
        }
        if (!ui_background_frames(pp, dl, n, WALL_W, WALL_H)) {
            wallpaper_free_frames(frames, n);
            set_status(COL_ERR, "%s", T(S_FAILED));
            sfx(SFX_ERROR);
            return false;
        }
    }
#endif
    wallpaper_free_frames(frames, n);
    if (out_count) *out_count = n;
    return true;
}

static bool wallpaper_apply(const char *path)
{
    if (!wallpaper_load_frames(path, NULL))
        return false;
    snprintf(g_wall_path, sizeof g_wall_path, "%s", path);
    wallpaper_save_path(path);
    set_status(COL_MARK, "%s", T(S_DONE));
    sfx(SFX_DONE);
    return true;
}

static void font_apply_file(const char *full)
{
    FILE *f = fopen(full, "rb");
    if (!f) { set_status(COL_ERR, "%s", T(S_FAILED)); sfx(SFX_ERROR); return; }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = n > 0 ? malloc((size_t)n) : NULL;
    const int ok_read = buf && fread(buf, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    int ok = 0;
    if (ok_read && userfont_build(buf, (unsigned long)n, &g_uf) == 0) {
        if (ui_user_font_set(&g_uf)) {
            ok = 1;
            g_uf_loaded = 1;
            snprintf(g_uf_name, sizeof g_uf_name, "%s", fo_basename(full));
            snprintf(g_font_path, sizeof g_font_path, "%s", full);
            font_save_path(full);
            g_font = 4;
            config_save();
        }
        userfont_free(&g_uf);
    }
    free(buf);
    if (ok) { set_status(COL_MARK, "%s", T(S_DONE)); sfx(SFX_DONE); }
    else { set_status(COL_ERR, "%s", T(S_FAILED)); sfx(SFX_ERROR); }
}

static void pick_update(const Pad *p)
{
#ifndef UI_CLASSIC
    if (p->pressed & PAD_X && g_pick.count && !g_pick.list[g_pick.cursor].is_dir) {
        static uint8_t icon[64 * 64 * 4];
        char full[FO_PATH];
        if (fo_join(full, sizeof full, g_pick.path, g_pick.list[g_pick.cursor].name) == FO_OK &&
            wallpaper_decode_icon(full, icon) == 0 && ui_custom_icon_set(icon)) {
            g_folder_style = 2;
            config_save();
            set_status(COL_MARK, "%s", T(S_DONE));
            sfx(SFX_DONE);
        } else {
            set_status(COL_ERR, "%s", T(S_FAILED));
            sfx(SFX_ERROR);
        }
    }
#endif
    if (p->pressed & PAD_UP && g_pick.count) {
        g_pick.cursor = g_pick.cursor > 0 ? g_pick.cursor - 1 : g_pick.count - 1;
        sfx(SFX_MOVE);
    }
    if (p->pressed & PAD_DOWN && g_pick.count) {
        g_pick.cursor = g_pick.cursor + 1 < g_pick.count ? g_pick.cursor + 1 : 0;
        sfx(SFX_MOVE);
    }
    if (p->pressed & PAD_A && g_pick.count) {
        const FoEntry *e = &g_pick.list[g_pick.cursor];
        if (e->is_dir) {
            char next[FO_PATH];
            if (g_pick.path[0] == 0) snprintf(next, sizeof next, "%s/", e->name);
            else fo_join(next, sizeof next, g_pick.path, e->name);
            pick_load(next);
            sfx(SFX_SELECT);
        } else {
            char full[FO_PATH];
            if (fo_join(full, sizeof full, g_pick.path, e->name) == FO_OK) {
                if (g_pick_for == 1) {
                    font_apply_file(full);
                } else {
                    /* the picker stays open: pick more pictures, B or Y goes back */
                    wallpaper_apply(full);
                }
            }
        }
    }
    if (p->pressed & PAD_B) {
        if (g_pick.path[0]) {
            char up[FO_PATH];
            parent_of(g_pick.path, up, sizeof up);
            pick_load(up);
            sfx(SFX_BACK);
        } else {
            g_mode = g_pick_for == 1 ? MODE_SETTINGS : MODE_BROWSE;
        }
    }
    if (p->pressed & (PAD_Y | PAD_BACK)) {
        g_mode = g_pick_for == 1 ? MODE_SETTINGS : MODE_BROWSE;
        sfx(SFX_BACK);
    }
}

#ifndef UI_CLASSIC
static void selection_pill(float x, float y, float w, float h, float r);
#endif

static const char *accent_names(int i)
{
    static const char *const names[4] = { "Blue", "Green", "Purple", "Orange" };
    return names[i];
}

static const char *settings_label(int item, char *buf, size_t cap)
{
    static const char *const sizes_en[3] = { "Small", "Normal", "Large" };
    static const char *const sizes_es[3] = { "Pequeño", "Normal", "Grande" };
    static const char *const sizes_tn[3] = { "Sghir", "3adi", "Kbir" };
    const char *size = g_lang == LANG_ES ? sizes_es[g_icon_size] : g_lang == LANG_TN ? sizes_tn[g_icon_size] : sizes_en[g_icon_size];
    switch (item) {
    case SET_LANG: snprintf(buf, cap, "%s", T(S_LANG)); break;
    case SET_SOUND: snprintf(buf, cap, "%s", g_sound_on ? T(S_SOUND_ON) : T(S_SOUND_OFF)); break;
    case SET_WALL: snprintf(buf, cap, "%s", T(S_WALL)); break;
    case SET_WALL_CLEAR: snprintf(buf, cap, "%s", "Remove wallpaper"); break;
    case SET_ICONS:
        if (g_lang == LANG_AR) {
            static const char *const icons_ar[3] = { "الأيقونات: صغير", "الأيقونات: عادي", "الأيقونات: كبير" };
            snprintf(buf, cap, "%s", icons_ar[g_icon_size]);
            break;
        }
        snprintf(buf, cap, "%s: %s", g_lang == LANG_ES ? "Iconos" : g_lang == LANG_TN ? "Lwan" : "Icons", size); break;
    case SET_FONT: {
        static const char *const fonts[4] = { "Pixel", "Sans", "Mono", "Serif" };
        if (g_lang == LANG_AR) {
            static const char *const font_ar[4] = { "الخط: Pixel", "الخط: Sans", "الخط: Mono", "الخط: Serif" };
            snprintf(buf, cap, "%s", g_font == 4 ? g_uf_name : font_ar[g_font]);
            break;
        }
        snprintf(buf, cap, "%s: %s", g_lang == LANG_ES ? "Fuente" : g_lang == LANG_TN ? "Lkhat" : "Font", g_font == 4 ? g_uf_name : fonts[g_font]);
        break;
    }
    case SET_BG: {
        static const char *const bgs[4] = { "Dark", "Deep blue", "Warm", "Mint" };
        if (g_lang == LANG_AR) {
            static const char *const bg_ar[4] = { "الخلفية: داكن", "الخلفية: أزرق عميق", "الخلفية: دافئ", "الخلفية: نعناعي" };
            snprintf(buf, cap, "%s", bg_ar[g_bg]);
            break;
        }
        snprintf(buf, cap, "%s: %s", g_lang == LANG_ES ? "Fondo" : g_lang == LANG_TN ? "Fond" : "Background", bgs[g_bg]);
        break;
    }
    case SET_FOLDER: snprintf(buf, cap, "Folder style: %s", g_folder_style == 2 ? "Mine" : g_folder_style ? "FLO" : "Default"); break;
    case SET_MUSIC: snprintf(buf, cap, "%s", "Music list"); break;
    case SET_FONTFILE: snprintf(buf, cap, "Font file: %s", g_uf_loaded ? g_uf_name : "(none)"); break;
    case SET_FTP: snprintf(buf, cap, "FTP: %s", g_ftp_running ? "On" : "Off"); break;
    case SET_FTP_USER: snprintf(buf, cap, "FTP user: %s", g_ftp_user[0] ? g_ftp_user : "(not set)"); break;
    case SET_FTP_ADDR: snprintf(buf, cap, "Address: ftp://%s:%d", g_ftp_ip, g_ftp_port); break;
    case SET_FTP_PASS: snprintf(buf, cap, "FTP pass: %s", g_ftp_pass[0] ? g_ftp_pass : "(not set)"); break;
    case SET_FTP_PORT: snprintf(buf, cap, "FTP port: %d", g_ftp_port); break;
    case SET_VIEW: snprintf(buf, cap, "View: %s", g_siml ? "Normal" : g_view_grid ? "Tiles" : "List"); break;
    case SET_DOWNLOAD: snprintf(buf, cap, "%s", "NetBoux"); break;
    case SET_MENU_THEME: {
        static const char *const mt[5] = { "Blue", "Dark", "Purple", "Green", "Warm" };
        snprintf(buf, cap, "Menu colour: %s", mt[g_menu_theme]);
        break;
    }
    case SET_SOUNDSET: {
        static const char *const names[SOUNDSET_COUNT] = { "Default", "iOS style", "Windows style", "PS style" };
        snprintf(buf, cap, "Sounds: %s", names[g_sound_set]);
        break;
    }
    case SET_FOLDER_COLOR: {
        static const char *const fc[5] = { "Blue", "Green", "Purple", "Orange", "White" };
        snprintf(buf, cap, "Folder colour: %s", fc[g_folder_color]);
        break;
    }
    case SET_ACCENT:
        if (g_lang == LANG_AR) {
            static const char *const acc_ar[4] = { "لون التمييز: أزرق", "لون التمييز: أخضر", "لون التمييز: بنفسجي", "لون التمييز: برتقالي" };
            snprintf(buf, cap, "%s", acc_ar[g_accent]);
            break;
        }
        snprintf(buf, cap, "%s: %s", g_lang == LANG_ES ? "Color" : g_lang == LANG_TN ? "Coulour" : "Accent colour", accent_names(g_accent)); break;
    default: snprintf(buf, cap, "%s", T(S_CLOSE)); break;
    }
    return buf;
}

static void settings_update(const Pad *p)
{
    if (p->pressed & PAD_UP) { g_set_cursor = g_set_cursor > 0 ? g_set_cursor - 1 : SET_COUNT - 1; sfx(SFX_MOVE); }
    if (p->pressed & PAD_DOWN) { g_set_cursor = g_set_cursor + 1 < SET_COUNT ? g_set_cursor + 1 : 0; sfx(SFX_MOVE); }
    if (p->pressed & (PAD_LEFT | PAD_RIGHT | PAD_A)) {
        const int dir = (p->pressed & PAD_LEFT) ? -1 : 1;
        switch (g_set_cursor) {
        case SET_LANG: lang_step(dir); break;
        case SET_SOUND: g_sound_on = !g_sound_on; config_save(); break;
        case SET_WALL:
            if (p->pressed & PAD_A) {
                { char start[FO_PATH]; pick_folder_for(0, start, sizeof start); pick_load(start); }
                g_pick_for = 0;
                g_mode = MODE_PICK_WALL;
                return;
            }
            break;
        case SET_ICONS: g_icon_size = (g_icon_size + dir + 3) % 3; config_save(); break;
        case SET_ACCENT: g_accent = (g_accent + dir + 4) % 4; config_save(); break;
        case SET_FOLDER: g_folder_style = (g_folder_style + dir + 3) % 3; config_save(); break;
        case SET_FONTFILE:                      /* pick a font file, like a wallpaper */
            g_pick_for = 1;
            { char start[FO_PATH]; pick_folder_for(1, start, sizeof start); pick_load(start); }
            g_mode = MODE_PICK_WALL;
            sfx(SFX_SELECT);
            break;
        case SET_MUSIC:                         /* a shortcut: straight to the music list */
            open_music();
            sfx(SFX_SELECT);
            break;
        case SET_FTP:                           /* turns the FTP server on or off */
            ftp_toggle();
            sfx(SFX_SELECT);
            break;
        case SET_FTP_USER:
            kb_open_for(1);
            break;
        case SET_FTP_PASS:
            kb_open_for(2);
            break;
        case SET_FTP_PORT:
            kb_open_for(3);
            break;
        case SET_VIEW:                          /* list -> tiles -> SIML.ZIP -> list */
            if (g_siml) { g_siml = 0; g_view_grid = 0; }
            else if (g_view_grid) { g_view_grid = 0; g_siml = 1; }
            else g_view_grid = 1;
            config_save();
            break;
        case SET_DOWNLOAD:
#ifndef UI_CLASSIC
            if (p->pressed & PAD_A) { dl_open(); sfx(SFX_SELECT); }
#endif
            break;
        case SET_MENU_THEME: g_menu_theme = (g_menu_theme + dir + 5) % 5; config_save(); break;
        case SET_WALL_CLEAR:
            if (p->pressed & PAD_A) {
#ifndef UI_CLASSIC
                ui_background_clear();
#endif
                g_wall_path[0] = 0;
                wallpaper_save_path("");
                set_status(COL_MARK, "%s", T(S_DONE));
                sfx(SFX_DONE);
            }
            break;
        case SET_SOUNDSET: g_sound_set = (g_sound_set + dir + SOUNDSET_COUNT) % SOUNDSET_COUNT; config_save(); sfx(SFX_SELECT); break;
        case SET_FOLDER_COLOR: g_folder_color = (g_folder_color + dir + 5) % 5; config_save(); break;
        case SET_FONT: { const int nf = g_uf_loaded ? 5 : 4; g_font = (g_font + dir + nf) % nf; config_save(); break; }
        case SET_BG:
            g_bg = (g_bg + dir + 4) % 4;
#ifndef UI_CLASSIC
            ui_wallpaper_palette(g_bg);
#endif
            config_save();
            break;
        default:
            if (p->pressed & PAD_A) { g_mode = MODE_BROWSE; return; }
            break;
        }
        sfx(SFX_SELECT);
    }
    if (p->pressed & PAD_B) { g_mode = MODE_BROWSE; sfx(SFX_BACK); }
}

#ifdef UPDATE_TLS
typedef struct { FILE *f; unsigned long total; unsigned long size; unsigned long next_draw; } FileSink;

static int mem_sink(void *ctx, const uint8_t *d, size_t n)
{
    MemBuf *m = (MemBuf *)ctx;
    if (m->len + n >= sizeof m->buf) return 1;     /* the manifest is small; anything bigger is refused */
    memcpy(m->buf + m->len, d, n);
    m->len += n;
    m->buf[m->len] = 0;
    return 0;
}

/* Draws the screen as it is, with the download's bar on top, and shows it. Called during the download. */
static void update_progress_frame(unsigned long done, unsigned long total)
{
    uint32_t address;
    if (!NT_SUCCESS(xsdk_present_begin(&address, 5000)))
        return;
    xsdk_gpu_set_target(g_scr_w, g_scr_h);
#ifndef UI_CLASSIC
    if (g_modern)
        ui_begin_frame(g_scr_w, g_scr_h);
#endif
    draw_frame();
#ifndef UI_CLASSIC
    if (g_modern) {
        const float frac = total ? (float)done / (float)total : 0.0f;
        menu_glass(340.0f, 250.0f, 600.0f, 170.0f);
        ui_fill(380.0f, 320.0f, 520.0f, 14.0f, 7.0f, 0x33FFFFFF);
        ui_fill(380.0f, 320.0f, 520.0f * frac, 14.0f, 7.0f, 0xFF30D158);
        ui_flush();
    }
#endif
    put(380, 280, COL_TITLE, "Downloading %s", g_upd.version);
    put(380, 350, COL_TEXT, "%lu of %lu KB (%d%%)", done / 1024, total / 1024,
        total ? (int)(done * 100 / total) : 0);
    xsdk_gpu_resolve(address, g_scr_w, g_scr_h, COL_BG);
    xsdk_present_end();
}

static int file_sink(void *ctx, const uint8_t *d, size_t n)
{
    FileSink *s = (FileSink *)ctx;
    if (fwrite(d, 1, n, s->f) != n) return 1;
    s->total += (unsigned long)n;
    if (s->total >= s->next_draw || s->total == s->size) {
        update_progress_frame(s->total, s->size);
        s->next_draw = s->total + 128 * 1024;
    }
    return 0;
}

/* Asks GitHub for the newest release. A newer one is kept and the question is shown. Silent when there is none
 * or when the server cannot be reached. Returns 1 if a newer version was found. */
static int update_look(bool show_latest)
{
    MemBuf m;
    memset(&m, 0, sizeof m);
    if (update_https_get(UPDATE_MANIFEST, mem_sink, &m) != 200) {
        if (show_latest) set_status(COL_ERR, "%s", "Could not reach the update server");
        return 0;
    }
    if (update_parse(m.buf, &g_upd) != 0) {
        if (show_latest) set_status(COL_ERR, "%s", "The update file is damaged");
        return 0;
    }
    if (!update_newer(g_upd.version, APP_VERSION)) {
        if (show_latest) { set_status(COL_MARK, "You have the latest version (%s)", APP_VERSION); sfx(SFX_DONE); }
        return 0;
    }
    g_upd_text = m;
    g_upd_pending = 1;
    return 1;
}

/* Downloads the pending version, checks its SHA-256, and keeps it in the update folder for the next start. */
static void update_download(void)
{
    fo_mkdirs(UPDATE_DIR);
    FILE *f = fopen(UPDATE_XEX, "wb");
    if (!f) { set_status(COL_ERR, "%s", "Cannot write the update"); sfx(SFX_ERROR); return; }
    FileSink fs = { f, 0, g_upd.size, 0 };
    const int rc = update_https_get(g_upd.url, file_sink, &fs);
    fclose(f);
    if (rc != 200 || (g_upd.size && fs.total != g_upd.size)) {
        remove(UPDATE_XEX);
        set_status(COL_ERR, "Download failed (%d)", rc);
        sfx(SFX_ERROR);
        return;
    }
    if (!update_verify(UPDATE_XEX, g_upd.sha256)) {
        remove(UPDATE_XEX);
        set_status(COL_ERR, "%s", "The update failed the check, it was not kept");
        sfx(SFX_ERROR);
        return;
    }
    FILE *t = fopen(UPDATE_TXT, "w");
    if (t) { fputs(g_upd_text.buf, t); fclose(t); }
    g_upd_pending = 0;
    set_status(COL_MARK, "Update %s ready: restart the app to install it", g_upd.version);
    sfx(SFX_DONE);
}

/* The settings row: the check, or the download of the version that is waiting. */
static void update_check_now(void)
{
    if (g_upd_pending) {
        g_mode = MODE_UPDATE;
        return;
    }
    set_status(COL_DIM, "%s", "Checking for an update...");
    if (update_look(true))
        g_mode = MODE_UPDATE;
}

/* The question: A downloads, B leaves it for later. */
static void update_dialog_update(const Pad *p)
{
    if (p->pressed & PAD_A) {
        g_mode = MODE_BROWSE;
        update_download();
    }
    if (p->pressed & PAD_B) {
        g_mode = MODE_BROWSE;
        set_status(COL_DIM, "Update %s later: the Settings keep it", g_upd.version);
        sfx(SFX_BACK);
    }
}

static void draw_update_dialog(void)
{
#ifndef UI_CLASSIC
    if (g_modern)
        menu_glass(340.0f, 250.0f, 600.0f, 170.0f);
#endif
    put(380, 280, COL_TITLE, "A new version %s is ready", g_upd.version);
    put(380, 320, COL_TEXT, "A: download it now        B: later");
}

/* At the start: looks for a newer version, and keeps a downloaded one that is still whole. */
static void install_pending_update(void)
{
    FILE *t = fopen(UPDATE_TXT, "r");
    FILE *x = fopen(UPDATE_XEX, "rb");
    if (!t || !x) {
        if (t) fclose(t);
        if (x) fclose(x);
        return;
    }
    fclose(x);
    static char text[4096];
    const size_t n = fread(text, 1, sizeof text - 1, t);
    fclose(t);
    text[n] = 0;
    UpdateInfo info;
    if (update_parse(text, &info) == 0 && update_verify(UPDATE_XEX, info.sha256)) {
        remove(INSTALL_XEX);
        rename(UPDATE_XEX, INSTALL_XEX);
        remove(UPDATE_TXT);
    }
}

static void update_check_startup(void)
{
    if (update_look(false)) {
        g_mode = MODE_UPDATE;
    }
}
#else
static void update_check_now(void)
{
    set_status(COL_DIM, "%s", "Updates are not in this build");
    sfx(SFX_ERROR);
}
static void update_dialog_update(const Pad *p) { (void)p; g_mode = MODE_BROWSE; }
static void draw_update_dialog(void) {}
static void install_pending_update(void) {}
static void update_check_startup(void) {}
#endif

static void draw_settings(void)
{
    const int x = 300, y = 170;
#ifndef UI_CLASSIC
    if (g_modern) {
        menu_glass((float)x - 20.0f, (float)y - 60.0f, 680.0f, 520.0f);
        ui_flush();
    } else
#endif
    {
        const Panel p = { x - 20, y - 60, 64, 22 };
        panel_draw(&p);
    }
    put(x, y - 36, COL_TITLE, "%s", T(S_SETTINGS));
    /* keep the cursor on screen: the window moves with it */
    if (g_set_cursor < g_set_top) g_set_top = g_set_cursor;
    if (g_set_cursor >= g_set_top + SET_VISIBLE) g_set_top = g_set_cursor - SET_VISIBLE + 1;
    if (g_set_top > SET_COUNT - SET_VISIBLE) g_set_top = SET_COUNT - SET_VISIBLE;
    if (g_set_top < 0) g_set_top = 0;
    const int last = g_set_top + SET_VISIBLE < SET_COUNT ? g_set_top + SET_VISIBLE : SET_COUNT;
    for (int i = g_set_top; i < last; i++) {
        char label[160];
        const int row = i - g_set_top;
        const uint32_t c = i == g_set_cursor ? COL_TITLE : COL_TEXT;
#ifndef UI_CLASSIC
        if (g_modern && i == g_set_cursor) {
            selection_pill((float)x - 14.0f, (float)(y + row * 30) - 6.0f, 652.0f, 34.0f, 16.0f);
            ui_flush();
        }
#endif
        if (i == g_set_cursor) put(x - 6, y + row * 30, COL_TITLE, ">");
        put(x + 24, y + row * 30, c, "%s", settings_label(i, label, sizeof label));
    }
    /* small marks: there are rows above or below the window */
    if (g_set_top > 0) put(x + 600, y - 36, COL_DIM, "%s", "^");
    if (last < SET_COUNT) put(x + 600, y + SET_VISIBLE * 30 - 10, COL_DIM, "%s", "v");
#ifndef UI_CLASSIC
    if (g_modern) {
        /* the flag of the language in use, at the end of the Language row */
        static const int flag_of_lang[LANG_COUNT] = { 2, 4, 0, 1 };   /* English: UK, Spanish: Spain, Tounsi: Tunisia, Arabic: Algeria */
        ui_flag(flag_of_lang[g_lang], (float)x + 600.0f, (float)y - 6.0f, 40.0f, 27.0f);
        ui_flush();
    }
#endif
    put(x, y + SET_COUNT * 30 + 4, COL_DIM, "%s", g_lang == LANG_AR ? "يسار / يمين للتغيير   B رجوع" : "A / Left / Right change   B back");
}

static void draw_pick(void)
{
    const int x = 60, y = 150;
#ifndef UI_CLASSIC
    if (g_modern) {
        menu_glass(40.0f, 96.0f, 1200.0f, 540.0f);
        ui_flush();
    } else
#endif
    {
        const Panel bg = { 40, 96, 120, 28 };   /* a solid panel over the list, so nothing shows through */
        panel_draw(&bg);
    }
    put(x, y - 40, COL_TITLE, "%s", T(S_WALL));
    put(x, y - 18, COL_DIM, "%s", g_pick.path[0] ? g_pick.path : T(S_DRIVES));
    if (g_pick.count == 0)
        put(x, y, COL_DIM, "%s", T(S_EMPTY));
    /* the list scrolls: the window moves with the cursor, and small marks show rows above or below */
    enum { PICK_VISIBLE = 15 };
    if (g_pick.cursor < g_pick.top) g_pick.top = g_pick.cursor;
    if (g_pick.cursor >= g_pick.top + PICK_VISIBLE) g_pick.top = g_pick.cursor - PICK_VISIBLE + 1;
    if (g_pick.top > g_pick.count - PICK_VISIBLE) g_pick.top = g_pick.count - PICK_VISIBLE;
    if (g_pick.top < 0) g_pick.top = 0;
    const int pick_last = g_pick.top + PICK_VISIBLE < g_pick.count ? g_pick.top + PICK_VISIBLE : g_pick.count;
    for (int i = g_pick.top; i < pick_last; i++) {
        const FoEntry *e = &g_pick.list[i];
        const int row = i - g_pick.top;
        const uint32_t c = i == g_pick.cursor ? COL_TITLE : (e->is_dir ? COL_DIR : COL_TEXT);
        put(x, y + row * CELL_H, c, "%s %s%s", i == g_pick.cursor ? ">" : " ", e->name, e->is_dir ? "/" : "");
    }
    if (g_pick.top > 0) put(x + 520, y - 40, COL_DIM, "%s", "^");
    if (pick_last < g_pick.count) put(x + 520, y + PICK_VISIBLE * CELL_H - 10, COL_DIM, "%s", "v");
}

static void kb_open_for(int target)
{
    g_kb_for = target;
    g_pw[0] = 0;
    if (target == 1) snprintf(g_pw, sizeof g_pw, "%s", g_ftp_user);
    if (target == 3) snprintf(g_pw, sizeof g_pw, "%d", g_ftp_port);
    snprintf(g_pw_hint, sizeof g_pw_hint, "%s", target == 1 ? "FTP user name" : target == 2 ? "FTP password" : "FTP port (1 to 65535)");
    g_kb_row = 0;
    g_kb_col = 0;
    g_mode = MODE_PASSWORD;
    sfx(SFX_SELECT);
}

static void kb_open(const char *archive, const char *dest, int wrong)
{
    g_kb_for = 0;
    snprintf(g_pw_archive, sizeof g_pw_archive, "%s", archive);
    snprintf(g_pw_dest, sizeof g_pw_dest, "%s", dest);
    snprintf(g_pw_hint, sizeof g_pw_hint, "%s", wrong ? "Wrong password, try again" : "This archive is protected");
    g_pw[0] = 0;
    g_kb_row = 0;
    g_kb_col = 0;
    g_mode = MODE_PASSWORD;
    sfx(SFX_SELECT);
}

static void kb_type(char ch)
{
    size_t n = strlen(g_pw);
    if (n + 1 < sizeof g_pw) {
        g_pw[n] = ch;
        g_pw[n + 1] = 0;
    }
}

static void kb_submit(void)
{
    if (g_kb_for != 0) {
        if (g_kb_for == 1) snprintf(g_ftp_user, sizeof g_ftp_user, "%s", g_pw);
        if (g_kb_for == 2) snprintf(g_ftp_pass, sizeof g_ftp_pass, "%s", g_pw);
        if (g_kb_for == 3) {
            const int v = atoi(g_pw);
            if (v >= 1 && v <= 65535) g_ftp_port = v;
            else set_status(COL_ERR, "%s", "The port must be 1 to 65535");
        }
        ftp_save_cfg();
        g_kb_for = 0;
        g_mode = MODE_SETTINGS;
        set_status(COL_MARK, "%s", "Saved");
        return;
    }
    char items[1][FO_PATH];
    snprintf(items[0], FO_PATH, "%s", g_pw_archive);
    snprintf(g_next_pw, sizeof g_next_pw, "%s", g_pw);
    start_job_or_error(JOB_UNZIP, items, 1, g_pw_dest);
}

/* one round key (the iPad look): translucent, or the accent colour when selected */
static void kb_round_key(int cx, int cy, char ch, int selected)
{
    const float d = 36.0f;
    const uint32_t glow = MENU_GLOW[g_menu_theme] & 0x00FFFFFF;
    const uint32_t fill = selected ? (0xFF000000 | glow) : (0x40000000 | glow);
    ui_fill((float)cx - d / 2.0f, (float)cy - d / 2.0f, d, d, d / 2.0f, fill);
    ui_flush();
    char s[2] = { ch, 0 };
    uint32_t tw, th;
    xsdk_text_measure(s, 2, &tw, &th);
    text_at(cx - (int)tw / 2, cy - (int)th / 2, 2, selected ? 0xFFFFFFFF : 0xFFE6ECF2, s);
}

static void draw_password_panel(void)
{
    const int cols = 60;
    const Panel p = panel_centered(cols, 16, 150);
#ifndef UI_CLASSIC
    if (g_modern) {
        glass_panel((float)p.x, (float)p.y, (float)(cols * CELL_W), (float)(16 * CELL_H), 26);
        ui_flush();
    } else
#endif
        panel_draw(&p);
    int x = p.x + 3 * CELL_W;
    put(x, p.y + 2 * CELL_H, COL_TITLE, "%s", "Password");
    put(x, p.y + 3 * CELL_H, COL_DIM, "%s", g_pw_hint);
    char masked[70];
    size_t n = strlen(g_pw);
    for (size_t i = 0; i < n && i < 60; i++)
        masked[i] = '*';
    masked[n < 60 ? n : 60] = 0;
    put(x, p.y + 5 * CELL_H, COL_TEXT, "[ %-56s]", masked);
    if (g_modern) {
        /* the keys are round, centred under the masked text */
        for (int r = 0; r < 4; r++) {
            const int len = kb_row_len(r);
            const int rowx = x + ((10 - len) * 42) / 2;
            for (int c = 0; c < len; c++) {
                const int cx = rowx + c * 42 + 21, cy = p.y + 6 * CELL_H + r * 42 + 18;
                kb_round_key(cx, cy, KB_ROWS[r][c], r == g_kb_row && c == g_kb_col);
            }
        }
    } else {
        for (int r = 0; r < 4; r++) {
            for (int c = 0; c < kb_row_len(r); c++) {
                int kx = x + c * 4 * CELL_W, ky = p.y + (7 + r * 2) * CELL_H;
                const int sel = r == g_kb_row && c == g_kb_col;
                if (sel)
                    bar_at(kx, ky, COL_ACCENT, 3);
                put(kx, ky, sel ? COL_TEXT : COL_DIM, " %c ", KB_ROWS[r][c]);
            }
        }
    }
    put(x, p.y + 15 * CELL_H, COL_DIM, "A type  B delete  Y OK  Back cancel");
}

static void update_password(const Pad *p)
{
    if (p->pressed & PAD_UP)
        g_kb_row = g_kb_row > 0 ? g_kb_row - 1 : 3;
    if (p->pressed & PAD_DOWN)
        g_kb_row = g_kb_row < 3 ? g_kb_row + 1 : 0;
    if (g_kb_col >= kb_row_len(g_kb_row))
        g_kb_col = kb_row_len(g_kb_row) - 1;
    if (p->pressed & PAD_LEFT)
        g_kb_col = g_kb_col > 0 ? g_kb_col - 1 : kb_row_len(g_kb_row) - 1;
    if (p->pressed & PAD_RIGHT)
        g_kb_col = g_kb_col < kb_row_len(g_kb_row) - 1 ? g_kb_col + 1 : 0;
    if (p->pressed & PAD_A) {
        char ch = KB_ROWS[g_kb_row][g_kb_col];
        if (ch) kb_type(ch);
        sfx(SFX_MARK);
    }
    if (p->pressed & PAD_B) {
        size_t n = strlen(g_pw);
        if (n) g_pw[n - 1] = 0;
        sfx(SFX_BACK);
    }
    if (p->pressed & PAD_BACK && g_kb_for != 0) {
        g_kb_for = 0;
        g_mode = MODE_SETTINGS;
        sfx(SFX_BACK);
        return;
    }
    if (p->pressed & PAD_Y) {
        kb_submit();
        return;
    }
    if (p->pressed & PAD_BACK) {
        g_mode = MODE_BROWSE;
        set_status(COL_DIM, "%s", "Cancelled");
        sfx(SFX_BACK);
    }
}

static bool is_xex(const char *name)
{
    const size_t l = strlen(name);
    return l > 4 && !strcasecmp(name + l - 4, ".xex");
}

static bool is_wav(const char *name)
{
    const size_t l = strlen(name);
    return l > 4 && !strcasecmp(name + l - 4, ".wav");
}

/* The WAV files of the current folder, in the list's order, from the one under the cursor. */
static void start_music_from_folder(const Browser *b)
{
    static char paths[PLAYER_MAX_TRACKS][PLAYER_PATH];
    int n = 0, start = 0;
    for (int i = 0; i < b->count && n < PLAYER_MAX_TRACKS; i++) {
        if (b->list[i].is_dir || !is_wav(b->list[i].name))
            continue;
        if (i == b->cursor)
            start = n;
        if (fo_join(paths[n], PLAYER_PATH, b->path, b->list[i].name) == FO_OK)
            n++;
    }
    player_set_list((const char (*)[PLAYER_PATH])paths, n, start);
    if (player_play()) {
        set_status(COL_MARK, "%s", "Playing");
        sfx(SFX_SELECT);
    } else {
        set_status(COL_ERR, "%s", player_error());
        sfx(SFX_ERROR);
    }
}

enum { CARD_FRAMES = 300 };                 /* the player card stays 5 seconds after the last press */
static int g_card_frames;

/* The music screen (Start): the songs of GY7, the one playing, and the cursor in the list. */
static char g_music_dir[MUSIC_PATH];
static char g_mus_names[64][64];
static char g_mus_paths[64][PLAYER_PATH];
static int g_mus_count, g_mus_cursor;
static int g_music_return_mode = 0;          /* where the music screen goes back to (0 = browser) */

static void next_or_loop(void)
{
    if (player_index() + 1 < player_count()) player_next();
    else player_restart_list();
}

/* Makes a folder in GY7/GT for each song (named like the song), and puts its picture in it.
 * The picture is GY7/GT/<song>.png; a folder that already has the cover is left as it is. */
/* Makes a folder in GY7/GT for each song, named like the song. The user puts the cover.png in it;
 * a folder that is already there is left as it is. */
static int make_song_folders(void)
{
    if (!g_music_dir[0])
        return 0;
    char gt[FO_PATH];
    fo_join(gt, sizeof gt, g_music_dir, "GT");
    fo_mkdirs(gt);
    FoEntry *list = NULL;
    int count = 0, made = 0;
    if (fo_list(g_music_dir, &list, &count) != FO_OK)
        return 0;
    for (int i = 0; i < count; i++) {
        if (list[i].is_dir || !is_wav(list[i].name))
            continue;
        char title[64], folder[FO_PATH];
        snprintf(title, sizeof title, "%.*s", (int)(strlen(list[i].name) - 4), list[i].name);
        fo_join(folder, sizeof folder, gt, title);
        if (!fo_is_dir(folder)) {
            fo_mkdirs(folder);
            made++;
        }
    }
    fo_list_free(list);
    return made;
}

#ifndef UI_CLASSIC
/* The songs of GY7 for the list, in the order they play. */
static void build_playlist(void)
{
    g_mus_count = 0;
    FoEntry *list = NULL;
    int count = 0;
    if (!g_music_dir[0] || fo_list(g_music_dir, &list, &count) != FO_OK)
        return;
    for (int i = 0; i < count && g_mus_count < 64; i++) {
        if (list[i].is_dir || !is_wav(list[i].name))
            continue;
        snprintf(g_mus_names[g_mus_count], sizeof g_mus_names[0], "%.*s", (int)(strlen(list[i].name) - 4), list[i].name);
        fo_join(g_mus_paths[g_mus_count], PLAYER_PATH, g_music_dir, list[i].name);
        g_mus_count++;
    }
    fo_list_free(list);
}

static void open_music(void)
{
    g_music_return_mode = 0;
    if (!g_music_dir[0]) {
        set_status(COL_DIM, "%s", "No songs: put the GY7 folder next to FILES oussi.xex");
        return;
    }
    build_playlist();
    g_mus_cursor = player_index() >= 0 && player_index() < g_mus_count ? player_index() : 0;
    g_mode = MODE_MUSIC;
}
#endif


static bool is_txt(const char *name)
{
    const size_t l = strlen(name);
    return l > 4 && !strcasecmp(name + l - 4, ".txt");
}

#ifndef UI_CLASSIC
/* ------------------------------------------------------------ text editor
 * Opens a .txt file. The keyboard is on the screen: A types, B deletes, LB new line, RB space,
 * X copies the whole text, Y pastes it at the end, Start saves, Back closes. */
static char g_ed_text[4096];
static int g_ed_len;
static char g_ed_path[FO_PATH];
static char g_ed_clip[4096];
static int g_ed_clip_len;
static int g_ed_kr, g_ed_kc;
static const char *const ED_KEYS[5] = { "1234567890", "abcdefghij", "klmnopqrst", "uvwxyz_-.@", ":/?=&%+#~" };

static void open_editor(const char *path)
{
    snprintf(g_ed_path, sizeof g_ed_path, "%s", path);
    g_ed_len = 0;
    g_ed_text[0] = 0;
    FILE *f = fopen(path, "rb");
    if (f) {
        g_ed_len = (int)fread(g_ed_text, 1, sizeof g_ed_text - 1, f);
        if (g_ed_len < 0) g_ed_len = 0;
        g_ed_text[g_ed_len] = 0;
        fclose(f);
    }
    g_ed_kr = 0;
    g_ed_kc = 0;
    g_mode = MODE_EDITOR;
    set_status(COL_DIM, "%s", "Editor: A types, Start saves, Back closes");
}

static void ed_add(char c)
{
    if (g_ed_len + 1 < (int)sizeof g_ed_text) {
        g_ed_text[g_ed_len++] = c;
        g_ed_text[g_ed_len] = 0;
    }
}

static void editor_update(const Pad *p)
{
    const int rowlen = (int)strlen(ED_KEYS[g_ed_kr]);
    if (p->pressed & PAD_UP) { g_ed_kr = g_ed_kr > 0 ? g_ed_kr - 1 : 4; if (g_ed_kc >= (int)strlen(ED_KEYS[g_ed_kr])) g_ed_kc = (int)strlen(ED_KEYS[g_ed_kr]) - 1; sfx(SFX_MOVE); }
    if (p->pressed & PAD_DOWN) { g_ed_kr = g_ed_kr < 4 ? g_ed_kr + 1 : 0; if (g_ed_kc >= (int)strlen(ED_KEYS[g_ed_kr])) g_ed_kc = (int)strlen(ED_KEYS[g_ed_kr]) - 1; sfx(SFX_MOVE); }
    if (p->pressed & PAD_LEFT) { g_ed_kc = g_ed_kc > 0 ? g_ed_kc - 1 : rowlen - 1; sfx(SFX_MOVE); }
    if (p->pressed & PAD_RIGHT) { g_ed_kc = g_ed_kc + 1 < rowlen ? g_ed_kc + 1 : 0; sfx(SFX_MOVE); }
    if (p->pressed & PAD_A) ed_add(ED_KEYS[g_ed_kr][g_ed_kc]);
    if (p->pressed & PAD_RB) ed_add(' ');
    if (p->pressed & PAD_LB) ed_add('\n');
    if (p->pressed & PAD_B && g_ed_len > 0) { g_ed_text[--g_ed_len] = 0; }
    if (p->pressed & PAD_X) {
        memcpy(g_ed_clip, g_ed_text, (size_t)g_ed_len + 1);
        g_ed_clip_len = g_ed_len;
        set_status(COL_MARK, "Copied %d characters", g_ed_len);
        sfx(SFX_MARK);
    }
    if (p->pressed & PAD_Y) {
        for (int i = 0; i < g_ed_clip_len; i++) ed_add(g_ed_clip[i]);
        set_status(COL_MARK, "Pasted %d characters", g_ed_clip_len);
        sfx(SFX_DONE);
    }
    if (p->pressed & PAD_START) {
        FILE *f = fopen(g_ed_path, "wb");
        if (f) {
            fwrite(g_ed_text, 1, (size_t)g_ed_len, f);
            fclose(f);
            set_status(COL_MARK, "%s", T(S_DONE));
            sfx(SFX_DONE);
        } else {
            set_status(COL_ERR, "%s", "Could not save the file");
            sfx(SFX_ERROR);
        }
    }
    if (p->pressed & PAD_BACK) {
        g_mode = MODE_BROWSE;
        sfx(SFX_BACK);
    }
}

static void draw_editor(void)
{
    ui_fill(0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 0xFF0A0F18);
    ui_flush();
    put(60, 40, COL_TITLE, "%s", g_ed_path);
    /* the last lines of the text, so the end is always visible */
    int lines = 0;
    for (int i = 0; i < g_ed_len; i++) if (g_ed_text[i] == '\n') lines++;
    int skip = lines > 11 ? lines - 11 : 0;
    int row = 0, col = 0;
    for (int i = 0; i < g_ed_len; i++) {
        const char c = g_ed_text[i];
        if (c == '\n') { row++; col = 0; continue; }
        if (row >= skip && row - skip < 11 && col < 110) {
            char one[2] = { c, 0 };
            put(60 + col * 11, 90 + (row - skip) * 26, COL_TEXT, "%s", one);
        }
        col++;
    }
    put(60 + (col < 110 ? col : 110) * 11, 90 + (row - skip < 11 ? row - skip : 10) * 26, COL_MARK, "_");
    for (int r = 0; r < 5; r++) {
        const int len = (int)strlen(ED_KEYS[r]);
        for (int c = 0; c < len; c++) {
            const int x = 120 + c * 44, y = 470 + r * 40;
            if (r == g_ed_kr && c == g_ed_kc) {
                selection_pill((float)x - 8.0f, (float)y - 6.0f, 36.0f, 32.0f, 10.0f);
                ui_flush();
            }
            char one[2] = { ED_KEYS[r][c], 0 };
            put(x, y, COL_TEXT, "%s", one);
        }
    }
    put(60, 670, COL_DIM, "A type  B delete  LB newline  RB space  X copy  Y paste  Start save  Back close");
}
#endif

#ifndef UI_CLASSIC
/* ------------------------------------------------------------ download screen
 * Type a link on the keyboard. A types at the cursor, B deletes before it, LB/RB move the cursor, Y pastes the
 * shared clipboard, LT copies the link to it (the text editor uses the same clipboard). X adds the link to the
 * download queue. The queue runs in the background; each finished file gives a sound. RT opens the song list.
 * Start opens the history on the right: UP/DOWN choose, A loads, X deletes the chosen link, Start/B go back.
 * Files go to hdd:/FLO/DOWNLOAD. Back closes the screen; the downloads keep running. */
#define DL_DIR "hdd:/FLO/DOWNLOAD"
#define DL_HIST "hdd:/FLO/DOWNLOAD/history.txt"
#define DL_HIST_MAX 20
#define DL_QMAX 16
static char g_dl_url[512];
static int g_dl_len, g_dl_pos;
static int g_dl_kr, g_dl_kc;
static char g_dl_status[200];
static uint32_t g_dl_col = 0xFFE8EDF5;
static char g_hist[DL_HIST_MAX][512];
static int g_hist_n, g_hist_loaded, g_hist_focus, g_hist_cur;
static const char *const DL_KEYS[5] = { "1234567890", "abcdefghij", "klmnopqrst", "uvwxyz_-.@", ":/?=&%+#~" };
#define DL_SNIP_N 7
static const char *const DL_SNIPS[DL_SNIP_N] = { "https://files.catbox.moe", "https://", "http://", ".com", "www.", "COPY", "PASTE" };

/* shared with the worker thread: the UI only writes the tail, the worker only moves the head */
static char g_q[DL_QMAX][512];
static volatile int g_q_head, g_q_tail;
static volatile int g_worker_started;
static volatile unsigned long g_dl_bytes;
static volatile int g_dl_active;
static volatile int g_dl_results;
static volatile int g_dl_last_ok;
static char g_dl_cur_name[128];
static char g_dl_last_msg[200];
static int g_dl_seen;

static int dl_row_len(int r)
{
    return r == 0 ? DL_SNIP_N : (int)strlen(DL_KEYS[r - 1]);
}

static void dl_history_save(void)
{
    fo_mkdirs(DL_DIR);
    FILE *f = fopen(DL_HIST, "w");
    if (!f) return;
    for (int i = 0; i < g_hist_n; i++) fprintf(f, "%s\n", g_hist[i]);
    fclose(f);
}

static void dl_history_load(void)
{
    g_hist_n = 0;
    FILE *f = fopen(DL_HIST, "r");
    if (!f) return;
    char line[512];
    while (g_hist_n < DL_HIST_MAX && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        if (line[0]) snprintf(g_hist[g_hist_n++], 512, "%s", line);
    }
    fclose(f);
}

/* the link goes to the top of the history, once */
static void dl_history_add(const char *url)
{
    int at = -1;
    for (int i = 0; i < g_hist_n; i++) if (!strcmp(g_hist[i], url)) at = i;
    if (at < 0) {
        if (g_hist_n < DL_HIST_MAX) g_hist_n++;
        at = g_hist_n - 1;
    }
    for (int i = at; i > 0; i--) memcpy(g_hist[i], g_hist[i - 1], 512);
    snprintf(g_hist[0], 512, "%s", url);
    dl_history_save();
}

static void dl_history_delete(int i)
{
    if (i < 0 || i >= g_hist_n) return;
    for (int k = i; k + 1 < g_hist_n; k++) memcpy(g_hist[k], g_hist[k + 1], 512);
    g_hist_n--;
    dl_history_save();
}

static void dl_open(void)
{
    if (!g_hist_loaded) { dl_history_load(); g_hist_loaded = 1; }
    g_hist_focus = 0;
    g_mode = MODE_DOWNLOAD;
}

static void dl_name_from(const char *url, char out[128])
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

/* the text cursor: insert and delete at g_dl_pos */
static void dl_insert(const char *s)
{
    for (; *s && g_dl_len + 1 < (int)sizeof g_dl_url; s++) {
        memmove(g_dl_url + g_dl_pos + 1, g_dl_url + g_dl_pos, (size_t)(g_dl_len - g_dl_pos + 1));
        g_dl_url[g_dl_pos++] = *s;
        g_dl_len++;
    }
}

static void dl_backspace(void)
{
    if (g_dl_pos <= 0) return;
    memmove(g_dl_url + g_dl_pos - 1, g_dl_url + g_dl_pos, (size_t)(g_dl_len - g_dl_pos + 1));
    g_dl_pos--;
    g_dl_len--;
}

/* the worker: takes the next link from the queue and downloads it, one at a time */
static int dl_sink_worker(void *ctx, const uint8_t *d, size_t n)
{
    FILE *f = ctx;
    if (fwrite(d, 1, n, f) != n) return 1;
    g_dl_bytes += (unsigned long)n;
    return 0;
}

static void dl_work_one(const char *url)
{
    char name[128], path[700];
    dl_name_from(url, name);
    snprintf(g_dl_cur_name, sizeof g_dl_cur_name, "%s", name);
    g_dl_bytes = 0;
    g_dl_active = 1;
    fo_mkdirs("hdd:/FLO");
    fo_mkdirs(DL_DIR);
    snprintf(path, sizeof path, "%s/%s", DL_DIR, name);
    FILE *f = fopen(path, "wb");
    int rc = -2;
    if (f) {
        if (strncmp(url, "http://", 7) == 0) {
            rc = net_http_get(url, dl_sink_worker, f);
        } else {
#ifdef UPDATE_TLS
            rc = update_https_get(url, dl_sink_worker, f);
#else
            rc = -9;
#endif
        }
        fclose(f);
    }
    if (rc == 200) {
        snprintf(g_dl_last_msg, sizeof g_dl_last_msg, "Done: %s (%lu KB)", name, g_dl_bytes / 1024);
        g_dl_last_ok = 1;
    } else {
        remove(path);
        if (rc == -9) snprintf(g_dl_last_msg, sizeof g_dl_last_msg, "%s", "https needs the TLS build");
        else snprintf(g_dl_last_msg, sizeof g_dl_last_msg, "Failed: %s (%d)", name, rc);
        g_dl_last_ok = 0;
    }
    g_dl_active = 0;
    g_dl_results++;
}

static uint32_t dl_worker(void *ctx)
{
    (void)ctx;
    for (;;) {
        if (g_q_head == g_q_tail) {
            xsdk_thread_sleep(100);
            continue;
        }
        char url[512];
        memcpy(url, g_q[g_q_head % DL_QMAX], sizeof url);
        dl_work_one(url);
        g_q_head = g_q_head + 1;
    }
    return 0;
}

/* a link ending in .m3u8 plays on the screen (the rest of the app waits): B stops it */
static int is_m3u8_link(void)
{
    const size_t l = strlen(g_dl_url);
    return l > 5 && !strcasecmp(g_dl_url + l - 5, ".m3u8");
}

#ifdef H264_ENABLED

/* ------------------------------------------------------------ video player screen
 * The picture is the whole background. A bar at the bottom shows the time, the quality and the speed for a few
 * seconds after a button is pressed. LB and RB move back and forward 10 seconds, Y changes the quality, B stops.
 * A button restarts the playback from the new place (the stream is fetched again from that segment). */
enum { VA_NONE = 0, VA_BACK, VA_FWD, VA_QUALITY, VA_STOP, VA_SET };
static int g_vid_action;
static int g_vid_variant = -1;             /* -1 = automatic (the first quality) */
static int g_vid_qualities;
static int g_vid_start_seg;
static double g_vid_base_secs;             /* where this run starts, in the whole video */
static double g_vid_now_secs;              /* the last picture, in the whole video */
static double g_vid_total_secs;
static double g_vid_overlay_until;         /* wall-clock seconds until the bar is shown */
static struct timespec g_vid_base;         /* wall clock at the first picture of this run */
static int g_vid_started;
static int g_vid_buffering;               /* 1 while the decoder waits for the next segment */
/* the quality list (opened with Y): item 0 is Auto, item k is quality k-1 */
static int g_qopen, g_qsel, g_qcount, g_qpending;
static long g_qbps[16];
static int g_qw[16], g_qh[16];

static double vid_wall(void)
{
    struct timespec n;
    clock_gettime(CLOCK_REALTIME, &n);
    return (double)n.tv_sec + (double)n.tv_nsec / 1e9;
}

static void vid_time_text(double secs, char out[16])
{
    const int t = secs < 0 ? 0 : (int)secs;
    snprintf(out, 16, "%02d:%02d", t / 60, t % 60);
}

/* the LIVE badge (a red pill at the top left) while a live stream plays */
static void video_badge(void)
{
    if (!video_is_live()) return;
    ui_fill(40.0f, 36.0f, 124.0f, 46.0f, 23.0f, 0xFFE11D48);
    ui_flush();
    put(66, 48, 0xFFFFFFFF, "LIVE");
    ui_flush();
}

/* the bar at the bottom: time, quality, speed, and the buttons */
static void video_bar(void)
{
    if (vid_wall() >= g_vid_overlay_until) return;
    char now[16], total[16];
    vid_time_text(g_vid_now_secs, now);
    vid_time_text(g_vid_total_secs, total);
    ui_fill(0.0f, 600.0f, 1280.0f, 120.0f, 0.0f, 0xB0060B14);
    ui_flush();
    if (g_vid_buffering) put(40, 612, COL_MARK, "%s", "Buffering...");
    else if (video_is_live()) put(40, 612, COL_TEXT, "%s", "Live");
    else put(40, 612, COL_TEXT, "%s / %s", now, total);
    if (g_vid_variant < 0)
        put(300, 612, COL_MARK, "Quality: auto   Speed: %ld KB/s", video_speed_bps / 1024);
    else
        put(300, 612, COL_MARK, "Quality: %d of %d   Speed: %ld KB/s", g_vid_variant + 1, g_vid_qualities, video_speed_bps / 1024);
    put(40, 652, COL_DIM, "LB -10s    RB +10s    Y quality    B stop");
    ui_flush();
}

/* the quality list: a panel with the qualities, the selected one highlighted, and OK / CANCEL */
static void draw_quality_dialog(void)
{
    ui_fill(340.0f, 110.0f, 600.0f, 500.0f, 24.0f, 0xF0101820);
    ui_flush();
    put(380, 132, COL_TITLE, "%s", "VIDEO");
    ui_fill(380.0f, 166.0f, 120.0f, 4.0f, 2.0f, 0xFFE11D48);
    ui_flush();
    for (int i = 0; i <= g_qcount; i++) {
        const int y = 196 + i * 58;
        if (i == g_qsel) {
            selection_pill(360.0f, (float)y - 10.0f, 560.0f, 50.0f, 14.0f);
            ui_flush();
        }
        if (i == 0) {
            put(380, y, COL_TEXT, "%s", "Auto");
            put(380, y + 24, COL_DIM, "%s", "Adaptive quality based on network");
        } else {
            const int k = i - 1;
            if (g_qw[k] > 0) put(380, y, COL_TEXT, "%dx%d", g_qw[k], g_qh[k]);
            else put(380, y, COL_TEXT, "Quality %d", k + 1);
            put(380, y + 24, COL_DIM, "%.2f Mbps", (double)g_qbps[k] / 1000000.0);
        }
        if (i == g_vid_variant + 1) put(830, y, COL_MARK, "%s", "current");
    }
    ui_fill(640.0f, 540.0f, 110.0f, 40.0f, 20.0f, 0x40FFFFFF);
    ui_fill(770.0f, 540.0f, 110.0f, 40.0f, 20.0f, 0xFFE11D48);
    ui_flush();
    put(668, 550, COL_TEXT, "%s", "CANCEL");
    put(806, 550, 0xFFFFFFFF, "%s", "OK");
    ui_flush();
}

/* shows a decoded picture as the whole background, then the bar, and the quality list when it is open */
static void video_show(void)
{
    uint32_t address;
    if (!NT_SUCCESS(xsdk_present_begin(&address, 5000)))
        return;
    xsdk_gpu_set_target(g_scr_w, g_scr_h);
    ui_begin_frame(g_scr_w, g_scr_h);
    ui_background();
    ui_flush();
    video_badge();
    video_bar();
    if (g_qopen) draw_quality_dialog();
    xsdk_gpu_resolve(address, g_scr_w, g_scr_h, COL_BG);
    xsdk_present_end();
}

/* each picture shows at its own time (from the stream's timestamps): early pictures wait, late ones are skipped */
static int video_on_picture(void *ctx, const uint16_t *rgb, int w, int h, double seconds)
{
    (void)ctx;
    g_vid_buffering = 0;
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    if (!g_vid_started) { g_vid_base = now; g_vid_started = 1; }
    const double at = (double)(now.tv_sec - g_vid_base.tv_sec) + (double)(now.tv_nsec - g_vid_base.tv_nsec) / 1e9;
    g_vid_now_secs = g_vid_base_secs + seconds;
    if (at < seconds) {
        xsdk_thread_sleep((uint32_t)((seconds - at) * 1000.0));
        ui_background_set(rgb, (uint32_t)w, (uint32_t)h);
        video_show();
    } else if (at - seconds < 0.25) {            /* not more than a quarter second late: show it */
        ui_background_set(rgb, (uint32_t)w, (uint32_t)h);
        video_show();
    }                                            /* later than that: skip the drawing, keep up with the time */
    const Pad p = read_pad();
    if (g_qopen) {                               /* the quality list takes the buttons */
        if (p.pressed & PAD_UP) g_qsel = g_qsel > 0 ? g_qsel - 1 : g_qcount;
        if (p.pressed & PAD_DOWN) g_qsel = g_qsel < g_qcount ? g_qsel + 1 : 0;
        if (p.pressed & PAD_A) {
            g_qpending = g_qsel - 1;             /* -1 = Auto */
            g_qopen = 0;
            g_vid_action = VA_SET;
            return 1;
        }
        if (p.pressed & PAD_B) g_qopen = 0;
        return 0;
    }
    if (p.pressed & (PAD_B | PAD_LB | PAD_RB | PAD_Y)) g_vid_overlay_until = vid_wall() + 4.0;
    if (p.pressed & PAD_B) { g_vid_action = VA_STOP; return 1; }
    if (!video_is_live()) {                     /* a live stream has no back or forward */
        if (p.pressed & PAD_LB) { g_vid_action = VA_BACK; return 1; }
        if (p.pressed & PAD_RB) { g_vid_action = VA_FWD; return 1; }
    }
    if (p.pressed & PAD_Y) { g_qopen = 1; g_qsel = g_vid_variant + 1; return 0; }
    return 0;
}

static void video_run(const char *url)
{
    /* about a minute of the stream is kept ahead on the hard drive (created if missing) */
    if (fo_mkdirs("hdd:/FLO/BUFFER") == FO_OK) video_set_buffer_dir("hdd:/FLO/BUFFER");
    else video_set_buffer_dir(NULL);
    g_vid_qualities = video_variant_count(url, -1);
    if (g_vid_qualities < 0) {
        snprintf(g_dl_status, sizeof g_dl_status, "%s", "Could not read the video list");
        g_dl_col = COL_ERR;
        sfx(SFX_ERROR);
        return;
    }
    g_vid_variant = -1;
    g_vid_start_seg = 0;
    g_qopen = 0;
    g_qcount = g_vid_qualities > 16 ? 16 : g_vid_qualities;
    for (int k = 0; k < g_qcount; k++) {
        long bps = 0;
        int w = 0, h = 0;
        if (!video_variant_info(url, k, &bps, &w, &h)) { bps = 0; w = 0; h = 0; }
        g_qbps[k] = bps;
        g_qw[k] = w;
        g_qh[k] = h;
    }
    g_vid_total_secs = video_time_of(url, g_vid_variant, 1000000);
    g_vid_overlay_until = vid_wall() + 4.0;
    int rc = 0;
    for (;;) {
        g_vid_action = VA_NONE;
        g_vid_started = 0;
        g_vid_base_secs = video_time_of(url, g_vid_variant, g_vid_start_seg);
        rc = video_play_range(url, g_vid_variant, g_vid_start_seg, 0, video_on_picture, NULL);
        if (g_vid_action == VA_BACK || g_vid_action == VA_FWD) {
            double t = g_vid_now_secs + (g_vid_action == VA_BACK ? -10.0 : 10.0);
            if (t < 0.0) t = 0.0;
            if (t >= g_vid_total_secs) t = g_vid_total_secs - 0.5;
            g_vid_start_seg = video_segment_at(url, g_vid_variant, t);
            continue;
        }
        if (g_vid_action == VA_SET) {
            g_vid_variant = g_qpending;
            g_vid_start_seg = video_segment_at(url, g_vid_variant, g_vid_now_secs);
            continue;
        }
        if (video_decode_too_slow() && g_vid_variant >= 0) {
            /* the decoder cannot keep up with this quality: go to the next lighter one, from the same place */
            const long cur = g_qbps[g_vid_variant];
            int best = -1;
            long best_bps = 0;
            for (int k = 0; k < g_qcount; k++) {
                if (g_qbps[k] > 0 && g_qbps[k] < cur && g_qbps[k] > best_bps) { best = k; best_bps = g_qbps[k]; }
            }
            if (best >= 0) {
                g_vid_variant = best;
                g_vid_start_seg = video_segment_at(url, g_vid_variant, g_vid_now_secs);
                g_vid_overlay_until = vid_wall() + 4.0;
                continue;
            }
        }
        break;
    }
    ui_background_clear();
    stream_audio_reset();                       /* no sound left after the picture stops */
    if (g_vid_action == VA_STOP || rc >= 0) {
        snprintf(g_dl_status, sizeof g_dl_status, "%s", "Video stopped");
        g_dl_col = COL_MARK;
        sfx(SFX_DONE);
    } else {
        snprintf(g_dl_status, sizeof g_dl_status, "Could not play the video (%d)", rc);
        g_dl_col = COL_ERR;
        sfx(SFX_ERROR);
    }
}
#endif

static void dl_enqueue(void)
{
    if (is_m3u8_link()) {
#ifdef H264_ENABLED
        video_run(g_dl_url);
#else
        snprintf(g_dl_status, sizeof g_dl_status, "%s", "Video needs the H.264 build of the app");
        g_dl_col = COL_ERR;
        sfx(SFX_ERROR);
#endif
        return;
    }
    if (strncmp(g_dl_url, "http://", 7) != 0 && strncmp(g_dl_url, "https://", 8) != 0) {
        snprintf(g_dl_status, sizeof g_dl_status, "%s", "The link must start with http:// or https://");
        g_dl_col = COL_ERR;
        sfx(SFX_ERROR);
        return;
    }
    if (g_q_tail - g_q_head >= DL_QMAX) {
        snprintf(g_dl_status, sizeof g_dl_status, "%s", "The queue is full, wait for a download to finish");
        g_dl_col = COL_ERR;
        sfx(SFX_ERROR);
        return;
    }
    snprintf(g_q[g_q_tail % DL_QMAX], 512, "%s", g_dl_url);
    g_q_tail = g_q_tail + 1;
    dl_history_add(g_dl_url);
    if (!g_worker_started) {
        HANDLE th = 0;
        if (NT_SUCCESS(xsdk_thread_create(&th, 512 * 1024, dl_worker, NULL)))
            g_worker_started = 1;
    }
    snprintf(g_dl_status, sizeof g_dl_status, "Added to the queue (%d waiting)", g_q_tail - g_q_head);
    g_dl_col = COL_MARK;
    sfx(SFX_MARK);
}

/* called every frame: the sound and the message when a download finishes, whatever screen is open */
static void dl_poll(void)
{
    if (g_dl_results != g_dl_seen) {
        g_dl_seen = g_dl_results;
        sfx(g_dl_last_ok ? SFX_DONE : SFX_ERROR);
    }
}

static void draw_download_screen(void)
{
    ui_fill(0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 0xFF070B14);
    menu_glass(60.0f, 60.0f, 1160.0f, 600.0f);
    put(100, 90, COL_TITLE, "NetBoux");
    /* the link, with the cursor at its place */
    char before[512], after[512];
    snprintf(before, sizeof before, "%.*s", g_dl_pos, g_dl_url);
    snprintf(after, sizeof after, "%s", g_dl_url + g_dl_pos);
    if (g_dl_len == 0) put(100, 150, COL_DIM, "%s", "type a link, or pick one from the history");
    else put(100, 150, COL_TEXT, "%s|%s", before, after);
    put(100, 190, g_dl_col, "%s", g_dl_status);
    if (g_dl_active)
        put(100, 220, COL_TEXT, "Downloading %s: %lu KB  (waiting %d)", g_dl_cur_name, g_dl_bytes / 1024, g_q_tail - g_q_head);
    else if (g_dl_last_msg[0])
        put(100, 220, g_dl_last_ok ? COL_MARK : COL_ERR, "%s", g_dl_last_msg);
    /* the quick pieces, one row */
    int x = 100;
    for (int c = 0; c < DL_SNIP_N; c++) {
        const int w = (int)strlen(DL_SNIPS[c]) * 9 + 20;
        if (g_dl_kr == 0 && c == g_dl_kc && !g_hist_focus) {
            selection_pill((float)x - 8.0f, 252.0f, (float)w, 32.0f, 10.0f);
            ui_flush();
        }
        put(x, 258, COL_MARK, "%s", DL_SNIPS[c]);
        x += w + 10;
    }
    /* the characters */
    for (int r = 0; r < 5; r++) {
        const int len2 = (int)strlen(DL_KEYS[r]);
        for (int c = 0; c < len2; c++) {
            const int cx = 100 + c * 44, y = 320 + r * 44;
            if (g_dl_kr == r + 1 && c == g_dl_kc && !g_hist_focus) {
                selection_pill((float)cx - 8.0f, (float)y - 6.0f, 36.0f, 32.0f, 10.0f);
                ui_flush();
            }
            char one[2] = { DL_KEYS[r][c], 0 };
            put(cx, y, COL_TEXT, "%s", one);
        }
    }
    /* the history, in the empty half on the right */
    ui_fill(700.0f, 130.0f, 440.0f, 470.0f, 18.0f, 0x33101828);
    put(724, 146, COL_TITLE, "History");
    if (g_hist_n == 0)
        put(724, 190, COL_DIM, "no links yet");
    for (int i = 0; i < g_hist_n && i < 12; i++) {
        const int y = 190 + i * 30;
        /* each entry sits on a faint glass strip, like the rows of the file list */
        ui_fill(716.0f, (float)y - 6.0f, 404.0f, 28.0f, 12.0f, 0x12FFFFFF);
        ui_flush();
        if (g_hist_focus && i == g_hist_cur) {
            selection_pill(716.0f, (float)y - 6.0f, 404.0f, 28.0f, 12.0f);
            ui_flush();
        }
        char shortened[52];
        const int l = (int)strlen(g_hist[i]);
        snprintf(shortened, sizeof shortened, "%s", l > 50 ? g_hist[i] + (l - 50) : g_hist[i]);
        put(724, y, g_hist_focus && i == g_hist_cur ? COL_TITLE : COL_TEXT, "%s", shortened);
    }
    put(100, 650, COL_DIM, "A type  B delete  LB/RB cursor  Y paste  LT copy  RT songs  X queue  Start history  Back close");
    ui_flush();
}

static void download_update(const Pad *p)
{
    if (p->pressed & PAD_START) {
        if (g_hist_n == 0 && !g_hist_focus) {
            snprintf(g_dl_status, sizeof g_dl_status, "%s", "No history yet");
            g_dl_col = COL_DIM;
        } else {
            g_hist_focus = !g_hist_focus;
            g_hist_cur = 0;
        }
        sfx(SFX_MOVE);
    }
    if (g_hist_focus) {
        if (p->pressed & PAD_UP && g_hist_n) g_hist_cur = g_hist_cur > 0 ? g_hist_cur - 1 : g_hist_n - 1;
        if (p->pressed & PAD_DOWN && g_hist_n) g_hist_cur = g_hist_cur + 1 < g_hist_n ? g_hist_cur + 1 : 0;
        if (p->pressed & PAD_A && g_hist_n) {
            snprintf(g_dl_url, sizeof g_dl_url, "%s", g_hist[g_hist_cur]);
            g_dl_len = (int)strlen(g_dl_url);
            g_dl_pos = g_dl_len;
            g_hist_focus = 0;
            snprintf(g_dl_status, sizeof g_dl_status, "%s", "Loaded from the history");
            g_dl_col = COL_TEXT;
            sfx(SFX_SELECT);
        }
        if (p->pressed & PAD_X && g_hist_n) {
            dl_history_delete(g_hist_cur);
            if (g_hist_cur >= g_hist_n && g_hist_cur > 0) g_hist_cur--;
            snprintf(g_dl_status, sizeof g_dl_status, "%s", "Deleted from the history");
            g_dl_col = COL_DIM;
            sfx(SFX_BACK);
        }
        if (p->pressed & PAD_X && g_hist_n) {
            for (int i = g_hist_cur; i + 1 < g_hist_n; i++) memcpy(g_hist[i], g_hist[i + 1], 512);
            g_hist_n--;
            if (g_hist_cur >= g_hist_n && g_hist_cur > 0) g_hist_cur--;
            dl_history_save();
            snprintf(g_dl_status, sizeof g_dl_status, "%s", "Deleted from the history");
            g_dl_col = COL_TEXT;
            sfx(SFX_DONE);
        }
        if (p->pressed & PAD_BACK) { g_mode = MODE_BROWSE; sfx(SFX_BACK); }
        return;
    }
    const int rows = 6;
    if (p->pressed & PAD_UP) { g_dl_kr = g_dl_kr > 0 ? g_dl_kr - 1 : rows - 1; if (g_dl_kc >= dl_row_len(g_dl_kr)) g_dl_kc = dl_row_len(g_dl_kr) - 1; sfx(SFX_MOVE); }
    if (p->pressed & PAD_DOWN) { g_dl_kr = g_dl_kr < rows - 1 ? g_dl_kr + 1 : 0; if (g_dl_kc >= dl_row_len(g_dl_kr)) g_dl_kc = dl_row_len(g_dl_kr) - 1; sfx(SFX_MOVE); }
    if (p->pressed & PAD_LEFT) { g_dl_kc = g_dl_kc > 0 ? g_dl_kc - 1 : dl_row_len(g_dl_kr) - 1; sfx(SFX_MOVE); }
    if (p->pressed & PAD_RIGHT) { g_dl_kc = g_dl_kc + 1 < dl_row_len(g_dl_kr) ? g_dl_kc + 1 : 0; sfx(SFX_MOVE); }
    if (p->pressed & PAD_A) {
        if (g_dl_kr == 0 && g_dl_kc == 5) {                 /* COPY: the link goes to the clipboard */
            snprintf(g_ed_clip, sizeof g_ed_clip, "%s", g_dl_url);
            snprintf(g_dl_status, sizeof g_dl_status, "%s", "copied");
        } else if (g_dl_kr == 0 && g_dl_kc == 6) {          /* PASTE: the clipboard goes in at the cursor */
            dl_insert(g_ed_clip);
        } else if (g_dl_kr == 0) dl_insert(DL_SNIPS[g_dl_kc]);
        else { char one[2] = { DL_KEYS[g_dl_kr - 1][g_dl_kc], 0 }; dl_insert(one); }
    }
    if (p->pressed & PAD_B) dl_backspace();
    if (p->pressed & PAD_LB && g_dl_pos > 0) { g_dl_pos--; sfx(SFX_MOVE); }
    if (p->pressed & PAD_RB && g_dl_pos < g_dl_len) { g_dl_pos++; sfx(SFX_MOVE); }
    if (p->pressed & PAD_LT) {
        memcpy(g_ed_clip, g_dl_url, (size_t)g_dl_len + 1);
        g_ed_clip_len = g_dl_len;
        snprintf(g_dl_status, sizeof g_dl_status, "Copied %d characters", g_dl_len);
        g_dl_col = COL_MARK;
        sfx(SFX_MARK);
    }
    if (p->pressed & PAD_Y) {
        dl_insert(g_ed_clip);
        snprintf(g_dl_status, sizeof g_dl_status, "%s", "Pasted");
        g_dl_col = COL_TEXT;
        sfx(SFX_DONE);
    }
    if (p->pressed & PAD_RT) {
        /* the song list, and it comes back here */
        g_music_return_mode = 1;
        build_playlist();
        g_mus_cursor = player_index() >= 0 && player_index() < g_mus_count ? player_index() : 0;
        g_mode = MODE_MUSIC;
        sfx(SFX_SELECT);
        return;
    }
    if (p->pressed & PAD_X) dl_enqueue();
    if (p->rt_pressed) {
        open_music();
        if (g_mode == MODE_MUSIC) g_music_return_mode = 1;   /* back to this screen from the songs */
        sfx(SFX_SELECT);
    }
    if (p->pressed & PAD_BACK) { g_mode = MODE_BROWSE; sfx(SFX_BACK); }
}

#endif

static void update(const Pad *p0)
{
#ifndef UI_CLASSIC
    if (g_mode == MODE_EDITOR) {
        editor_update(p0);
        return;
    }
    if (g_mode == MODE_DOWNLOAD) {
        download_update(p0);
        return;
    }
#endif
    Pad q = *p0;
    const Pad *p = &q;
    if (g_card_frames > 0 && p0->pressed)
        g_card_frames = CARD_FRAMES;                       /* any press keeps the card up */
    /* the music screen: RT + LT + Start together (Start alone does not open it, in the glass look) */
    const int music_combo = (p0->down & (PAD_LT | PAD_RT)) == (PAD_LT | PAD_RT) && (p0->pressed & PAD_START);
    if (g_modern ? music_combo : (p0->pressed & PAD_START)) {
#ifndef UI_CLASSIC
        if (g_modern) {
            if (g_mode == MODE_MUSIC) g_mode = MODE_BROWSE;
            else open_music();
        } else
#endif
        {
            if (g_card_frames > 0) g_card_frames = 0;
            else g_card_frames = CARD_FRAMES;
        }
    }
    if (g_card_frames > 0 && !g_modern) {                  /* the card takes these buttons (classic look) */
        if (p0->pressed & PAD_LEFT) player_prev();
        if (p0->pressed & PAD_RIGHT) next_or_loop();
        if (p0->pressed & PAD_A) player_toggle_pause();
        if (p0->pressed & PAD_B) g_card_frames = 0;
        q.pressed &= (uint16_t)~(PAD_LEFT | PAD_RIGHT | PAD_A | PAD_B);
    }
    if (player_active()) {
        if (p->rt_pressed) next_or_loop();
        if (p->lt_pressed) player_prev();
        if (player_track_ended()) next_or_loop();          /* the song is over: the next one, back to the first after the last */
    }
    if (g_intro_frames > 0) {                      /* the opening screen: only Start goes on, into the app */
        if (p->pressed & PAD_START)
            g_intro_frames = 0;
        return;
    }
    if (p->pressed & PAD_LB) {
        lang_step(-1);
        sfx(SFX_SELECT);
    }
    if (p->pressed & PAD_RB) {
        lang_step(1);
        sfx(SFX_SELECT);
    }

    switch (g_mode) {
    case MODE_BROWSE:
        /* the tiles move by the grid; the list moves by one row. Every other button works in both. */
        if (g_view_grid && g_b.count) {
            if (p->pressed & PAD_UP && g_b.cursor >= GRID_COLS) g_b.cursor -= GRID_COLS;
            if (p->pressed & PAD_DOWN && g_b.cursor + GRID_COLS < g_b.count) g_b.cursor += GRID_COLS;
            if (p->pressed & PAD_LEFT && g_b.cursor > 0) g_b.cursor--;
            if (p->pressed & PAD_RIGHT && g_b.cursor + 1 < g_b.count) g_b.cursor++;
            if (p->pressed & (PAD_UP | PAD_DOWN | PAD_LEFT | PAD_RIGHT)) sfx(SFX_MOVE);
        } else {
            if (p->pressed & PAD_UP && g_b.count) {
                g_b.cursor = g_b.cursor > 0 ? g_b.cursor - 1 : g_b.count - 1;
                sfx(SFX_MOVE);
            }
            if (p->pressed & PAD_DOWN && g_b.count) {
                g_b.cursor = g_b.cursor + 1 < g_b.count ? g_b.cursor + 1 : 0;
                sfx(SFX_MOVE);
            }
        }
        clamp_cursor(&g_b);
        if (p->pressed & PAD_A && g_b.count) {
            const FoEntry *e = &g_b.list[g_b.cursor];
            if (e->is_dir) {
                enter_dir(&g_b, e->name);
                sfx(SFX_SELECT);
            } else if (is_wav(e->name) && g_b.path[0]) {
                start_music_from_folder(&g_b);
            } else if (is_txt(e->name) && g_b.path[0]) {
#ifndef UI_CLASSIC
                char full[FO_PATH];
                if (fo_join(full, sizeof full, g_b.path, e->name) == FO_OK) open_editor(full);
#endif
            } else if (is_xex(e->name) && g_b.path[0]) {
                char full[FO_PATH];
                if (fo_join(full, sizeof full, g_b.path, e->name) == FO_OK) {
#ifdef PLAYER_XSDK
                    /* the app ends here and the .xex starts; it comes back through the dashboard */
                    xsdk_launch(full, NULL, 0);
                    set_status(COL_ERR, "%s", T(S_FAILED));
#else
                    set_status(COL_DIM, "%s", "Starting a program works on the console");
#endif
                    sfx(SFX_ERROR);
                }
            }
        }
        if (p->pressed & PAD_B) {
            go_up(&g_b);
            sfx(SFX_BACK);
        }
        if ((p->pressed & PAD_X) && g_b.path[0] && g_b.count) {
            g_b.marked[g_b.cursor] ^= 1;
            sfx(SFX_MARK);
            if (g_b.cursor + 1 < g_b.count)
                g_b.cursor++;
        }
        if (p->pressed & PAD_Y) {
            g_mode = MODE_MENU;
            g_menu_cursor = 0;
            sfx(SFX_SELECT);
        }
        if (p->pressed & PAD_BACK) {
            g_mode = MODE_SETTINGS;
            g_set_cursor = 0;
            ftp_local_ip();
            sfx(SFX_SELECT);
        }
        break;

    case MODE_MENU:
        if (p->pressed & PAD_UP) {
            g_menu_cursor = g_menu_cursor > 0 ? g_menu_cursor - 1 : M_COUNT - 1;
            sfx(SFX_MOVE);
        }
        if (p->pressed & PAD_DOWN) {
            g_menu_cursor = g_menu_cursor + 1 < M_COUNT ? g_menu_cursor + 1 : 0;
            sfx(SFX_MOVE);
        }
        if (p->pressed & PAD_A)
            menu_run((MenuItem)g_menu_cursor);
        if (p->pressed & (PAD_B | PAD_Y)) {
            g_mode = MODE_BROWSE;
            sfx(SFX_BACK);
        }
        break;

    case MODE_CONFIRM:
        if (p->pressed & PAD_A) {
            char sel[MAX_CLIP][FO_PATH];
            int n = collect_selection(&g_b, sel, MAX_CLIP);
            if (n)
                start_job_or_error(JOB_DELETE, sel, n, g_b.path);
            else
                g_mode = MODE_BROWSE;
        } else if (p->pressed & PAD_B) {
            g_mode = MODE_BROWSE;
            sfx(SFX_BACK);
        }
        break;

    case MODE_PASSWORD:
        update_password(p);
        break;

    case MODE_PICK_WALL:
        pick_update(p);
        break;

    case MODE_SETTINGS:
        settings_update(p);
        break;

    case MODE_UPDATE:
        update_dialog_update(p);
        break;

    case MODE_EDITOR:
        break;                              /* handled at the top of update() */

    case MODE_DOWNLOAD:
        break;                              /* handled at the top of update() */

    case MODE_MUSIC:
        if (p->pressed & PAD_UP && g_mus_count) { g_mus_cursor = g_mus_cursor > 0 ? g_mus_cursor - 1 : g_mus_count - 1; sfx(SFX_MOVE); }
        if (p->pressed & PAD_DOWN && g_mus_count) { g_mus_cursor = g_mus_cursor + 1 < g_mus_count ? g_mus_cursor + 1 : 0; sfx(SFX_MOVE); }
        if (p->pressed & PAD_A && g_mus_count) {
            /* the song that is playing: A pauses or goes on; another song: A plays it */
            if (player_active() && player_index() == g_mus_cursor) {
                player_toggle_pause();
            } else {
                player_set_list((const char (*)[PLAYER_PATH])g_mus_paths, g_mus_count, g_mus_cursor);
                player_play();
            }
            sfx(SFX_SELECT);
        }
        if (p->pressed & (PAD_LEFT | PAD_LB)) player_prev();
        if (p->pressed & (PAD_RIGHT | PAD_RB)) next_or_loop();
        if (p->pressed & PAD_X) {
            const int made = make_song_folders();
            set_status(COL_MARK, "Song folders in GT: %d new", made);
            sfx(SFX_DONE);
        }
        if (p->pressed & (PAD_B | PAD_Y)) { g_mode = g_music_return_mode ? MODE_DOWNLOAD : MODE_BROWSE; sfx(SFX_BACK); }
        break;

    case MODE_BUSY:
        if (p->pressed & PAD_B)
            __atomic_store_n(&g_job.fj.cancel, 1, __ATOMIC_RELAXED);
        if (__atomic_load_n(&g_job.finished, __ATOMIC_ACQUIRE)) {
            job_finish();
            const uint32_t errs = g_job.fj.errors, files = g_job.fj.files_done;
            const int rc = g_job.result;
            if (g_job.kind == JOB_UNZIP && g_job.fj.needs_password && g_job.count == 1 &&
                (!g_job.password[0] || g_job.fj.needs_password == 2)) {
                char arch[FO_PATH], dest[FO_PATH];
                snprintf(arch, sizeof arch, "%s", g_job_archive);
                snprintf(dest, sizeof dest, "%s", g_job.dest);
                const int wrong = g_job.fj.needs_password == 2;
                fo_delete_tree(NULL, g_job.made);    /* only the folder this try made: the retry makes it again */
                fo_job_destroy(&g_job.fj);
                kb_open(arch, dest, wrong);
                break;
            }
            char keep[FO_PATH];
            snprintf(keep, sizeof keep, "%s", g_b.path);
            browser_load(&g_b, keep);
            if (rc == FO_ERR_CANCEL) {
                set_status(COL_ERR, "%s", T(S_CANCELLED));
                sfx(SFX_ERROR);
            } else if (errs) {
                set_status(COL_ERR, "%s: %u %s, %u %s  (%s)", T(S_DONE), (unsigned)files, T(S_FILES),
                           (unsigned)errs, T(S_ERRORS), g_job.fj.detail);
                sfx(SFX_ERROR);
            } else {
                set_status(COL_MARK, "%s: %u %s", T(S_DONE), (unsigned)files, T(S_FILES));
                sfx(SFX_DONE);
            }
            xsdk_log_write("job finished: rc=%d files=%u errors=%u detail=%s", rc, (unsigned)files,
                           (unsigned)errs, g_job.fj.detail);
            fo_job_destroy(&g_job.fj);
            g_mode = MODE_BROWSE;
        }
        break;
    }
}

/* ------------------------------------------------------------ rendering */

static void draw_list(void)
{
    const Browser *b = &g_b;
    if (b->count == 0) {
        put(MARGIN_X, LIST_Y, COL_DIM, "%s", T(S_EMPTY));
        return;
    }
    for (int row = 0; row < g_list_rows; row++) {
        int i = b->top + row;
        if (i >= b->count)
            break;
        const FoEntry *e = &b->list[i];
        int y = LIST_Y + row * CELL_H;
        if (i == b->cursor)
            bar(y, COL_ACCENT, 120);
        uint32_t color = b->marked[i] ? COL_MARK : (e->is_dir ? COL_DIR : COL_TEXT);
        char size[32] = "";
        if (b->path[0] && !e->is_dir)
            human_size(size, sizeof size, e->size);
        char name[96];
        snprintf(name, sizeof name, "%.90s", e->name);
        put(MARGIN_X, y, color, "%s %s%s", b->marked[i] ? "[x]" : "[ ]", name, e->is_dir ? "/" : "");
        if (size[0])
            put(SCREEN_W - 200, y, color, "%12s", size);
    }
    if (b->count > g_list_rows)
        put(SCREEN_W - 200, 80, COL_DIM, "%d / %d", b->cursor + 1, b->count);
}

static void draw_menu(void)
{
    const Panel p = panel_centered(50, M_COUNT + 5, 130);
    panel_draw(&p);
    const int tx = p.x + 3 * CELL_W;
    put(tx, p.y + CELL_H * 2, COL_TITLE, "%s", T(S_MENU));
    for (int i = 0; i < M_COUNT; i++) {
        int yy = p.y + (i + 4) * CELL_H;
        if (i == g_menu_cursor)
            bar_at(p.x + CELL_W, yy, COL_ACCENT, p.cols - 2);
        const char *label = i == M_SOUND ? (g_sound_on ? T(S_SOUND_ON) : T(S_SOUND_OFF)) : T(g_menu_text[i]);
        put(tx, yy, COL_TEXT, "%s", label);
    }
}

static void draw_confirm(void)
{
    char msg[200];
    snprintf(msg, sizeof msg, T(S_CONFIRM), g_pending_delete);
    uint32_t w, h;
    xsdk_text_measure(msg, 1, &w, &h);
    int cols = (int)(w / CELL_W) + 8;
    if (cols < 40)
        cols = 40;
    const Panel p = panel_centered(cols, 5, 280);
    panel_draw(&p);
    text_at(p.x + (p.cols * CELL_W - (int)w) / 2, p.y + 2 * CELL_H, 1, COL_TEXT, msg);
}

static void draw_busy(void)
{
    const Panel p = panel_centered(72, 8, 250);
    panel_draw(&p);
    char cur[FO_NAME];
    fo_job_current(&g_job.fj, cur, sizeof cur);
    uint32_t done = __atomic_load_n(&g_job.fj.done_kb, __ATOMIC_RELAXED), total = g_job.fj.total_kb;
    const int x = p.x + 3 * CELL_W;
    put(x, p.y + 2 * CELL_H, COL_TITLE, "%s", T(S_WORKING));
    put(x, p.y + 3 * CELL_H, COL_TEXT, "%.60s", cur);
    char barbuf[3 * 60 + 1];
    int filled = total ? (int)((uint64_t)done * 60 / total) : 0;
    if (filled > 60)
        filled = 60;
    int q = 0;
    for (int i = 0; i < 60; i++) {
        const char *ch = i < filled ? "\xE2\x96\x88" : "\xE2\x96\x91";   /* full / light block */
        memcpy(barbuf + q, ch, 3);
        q += 3;
    }
    barbuf[q] = 0;
    text_at(x, p.y + 5 * CELL_H, 1, COL_ACCENT, barbuf);
    put(x, p.y + 6 * CELL_H, COL_DIM, "%u %s   %s", (unsigned)g_job.fj.files_done, T(S_FILES), T(S_CANCEL_HINT));
}

#ifndef UI_CLASSIC
/* ------------------------------------------------------------ the glass look */

enum { MROW_H = 34, MLIST_Y = 140, MLIST_X = 60, MLIST_W = 1160, MPILL_R = 15 };

static uint32_t accent_argb(uint32_t alpha) { return (alpha << 24) | ACCENTS[g_accent]; }
#define C_PILL (accent_argb(0x4D))
#define C_PILL_EDGE (accent_argb(0xFF))
#define C_PILL_GLOW (accent_argb(0x70))
static const uint32_t C_GLASS = 0xD81B2233, C_GLASS_TINT = 0x14FFFFFF, C_GLASS_EDGE = 0x66FFFFFF, C_SHADOW = 0x78000000;

static const int g_menu_icon[M_COUNT] = { ICON_COPY, ICON_MOVE, ICON_PASTE, ICON_NEWFOLDER, ICON_ALL, ICON_CLEAR,
    ICON_ZIP, ICON_ZIP, ICON_FILE, ICON_SOUND, ICON_GLOBE, ICON_TRASH, ICON_CLOSE };
static const uint32_t g_menu_icon_color[M_COUNT] = { 0xFF5AAAFF, 0xFF5AAAFF, 0xFFFFD60A, 0xFF64D2FF, 0xFF30D158, 0xFFFF9F0A,
    0xFF30D158, 0xFF30D158, 0xFFBF5AF2, 0xFFBF5AF2, 0xFF5AAAFF, 0xFFFF6961, 0xFF8E96A3 };

static void selection_pill(float x, float y, float w, float h, float r)
{
    ui_soft(x, y, w, h, r, 26.0f, C_PILL_GLOW);
    ui_fill(x, y, w, h, r, C_PILL);
    ui_ring(x, y, w, h, r, 2.0f, C_PILL_EDGE);
}

static void glass_panel(float x, float y, float w, float h, float r)
{
    ui_soft(x - 6.0f, y + 4.0f, w + 12.0f, h + 12.0f, r + 6.0f, 36.0f, C_SHADOW);
    ui_fill(x, y, w, h, r, C_GLASS);
    ui_fill(x, y, w, h, r, C_GLASS_TINT);
    ui_ring(x, y, w, h, r, 1.5f, C_GLASS_EDGE);
}

static void put_centered(float cx, int y, uint32_t argb, const char *text)
{
    uint32_t w, h;
    xsdk_text_measure(text, 1, &w, &h);
    text_at((int)(cx - (float)w / 2.0f), y, 1, argb, text);
}

/* the ring's points, worked out in advance: 48 steps of 7.5 degrees (no math library needed) */
static const float RING_COS[48] = { 1.000000f, 0.991445f, 0.965926f, 0.923880f, 0.866025f, 0.793353f, 0.707107f, 0.608761f, 0.500000f, 0.382683f, 0.258819f, 0.130526f, 0.000000f, -0.130526f, -0.258819f, -0.382683f, -0.500000f, -0.608761f, -0.707107f, -0.793353f, -0.866025f, -0.923880f, -0.965926f, -0.991445f, -1.000000f, -0.991445f, -0.965926f, -0.923880f, -0.866025f, -0.793353f, -0.707107f, -0.608761f, -0.500000f, -0.382683f, -0.258819f, -0.130526f, -0.000000f, 0.130526f, 0.258819f, 0.382683f, 0.500000f, 0.608761f, 0.707107f, 0.793353f, 0.866025f, 0.923880f, 0.965926f, 0.991445f };
static const float RING_SIN[48] = { 0.000000f, 0.130526f, 0.258819f, 0.382683f, 0.500000f, 0.608761f, 0.707107f, 0.793353f, 0.866025f, 0.923880f, 0.965926f, 0.991445f, 1.000000f, 0.991445f, 0.965926f, 0.923880f, 0.866025f, 0.793353f, 0.707107f, 0.608761f, 0.500000f, 0.382683f, 0.258819f, 0.130526f, 0.000000f, -0.130526f, -0.258819f, -0.382683f, -0.500000f, -0.608761f, -0.707107f, -0.793353f, -0.866025f, -0.923880f, -0.965926f, -0.991445f, -1.000000f, -0.991445f, -0.965926f, -0.923880f, -0.866025f, -0.793353f, -0.707107f, -0.608761f, -0.500000f, -0.382683f, -0.258819f, -0.130526f };

/* the opening ring: a glowing arc that turns, the word Hi in the middle, and a Skip button */
static void draw_intro_modern(void)
{
    const int elapsed = (INTRO_FRAMES + INTRO_RING_FRAMES) - g_intro_frames;
    float alpha = (float)elapsed / 30.0f;          /* the picture fades in over half a second */
    if (alpha > 1.0f)
        alpha = 1.0f;
    ui_fill(0, 0, 1280, 720, 0, 0xFF000000);
    ui_poster(alpha);
    ui_flush();
    /* the small hint at the bottom: Start is the only way on */
    uint32_t tw, th;
    xsdk_text_measure("Skip: press Start", 1, &tw, &th);
    text_at((1280 - (int)tw) / 2, 668, 1, 0xFFB8C4D8, "Skip: press Start");
    ui_flush();
}

static void draw_now_playing(int x, int y);

/* The menus' colours: the panel, the lighter glow toward the right. Chosen in the settings. */

/* The menu's glass: a coloured panel, lighter toward the right, a soft shadow, a bright top edge,
 * and the small round button above its left corner with three dots. Every menu uses it. */
static void menu_glass(float x, float y, float w, float h)
{
    ui_soft(x - 4.0f, y + 10.0f, w + 8.0f, h + 8.0f, 34.0f, 34.0f, 0x66000000);
    ui_fill(x, y, w, h, 32.0f, MENU_BASE[g_menu_theme]);
    ui_soft(x + w * 0.45f, y - h * 0.35f, w * 1.1f, h * 1.7f, w * 0.5f, w * 0.55f, MENU_GLOW[g_menu_theme]);
    ui_fill(x + 28.0f, y + 1.0f, w - 56.0f, 2.0f, 1.0f, 0x44FFFFFF);
    ui_ring(x, y, w, h, 32.0f, 1.5f, 0x66FFFFFF);
    /* the round button above the left corner */
    const float bx = x + 8.0f, by = y - 46.0f, bd = 34.0f;
    ui_soft(bx - 4.0f, by - 2.0f, bd + 8.0f, bd + 8.0f, bd * 0.5f + 4.0f, 10.0f, 0x44000000);
    ui_fill(bx, by, bd, bd, bd * 0.5f, MENU_BASE[g_menu_theme]);
    ui_ring(bx, by, bd, bd, bd * 0.5f, 1.2f, 0x80FFFFFF);
    for (int d = 0; d < 3; d++)
        ui_fill(bx + bd * 0.5f - 2.0f, by + 8.0f + d * 8.0f, 4.0f, 4.0f, 2.0f, 0xEEFFFFFF);
    ui_flush();
}

static int cover_index_of(const PlayerInfo *inf)
{
    char name[512];
    if (inf->artist[0]) snprintf(name, sizeof name, "%s - %s", inf->title, inf->artist);
    else snprintf(name, sizeof name, "%s", inf->title);
    for (int i = 0; i < ui_cover_count(); i++)
        if (!strcmp(name, ui_cover_name(i)))
            return i;
    return -1;
}

/* The player card: cover, name, artist, progress and the three buttons (the pictures from the sprite sheet). */
/* The music screen: the cover big on the left, the controls under it, the songs on the right. */
static void draw_music_modern(void)
{
    /* the music screen: cards that turn (the chosen one in the middle), a glass bar with the song, and the
     * controls. The covers are the app's own. Up/Down choose a song, A plays, LB/RB go back and forward. */
    ui_fill(0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 0xFF070B14);
    ui_soft(340.0f, -60.0f, 600.0f, 420.0f, 300.0f, 220.0f, 0x40203C78);
    ui_flush();
    const PlayerInfo inf = player_info();
    const uint32_t pos = player_position_seconds();
    const int playing = player_index();
    const int playing_cover = player_active() ? cover_index_of(&inf) : -1;
    const uint32_t accent = 0xFF000000 | ACCENTS[g_accent];
    uint32_t tw0, th0;
    xsdk_text_measure("Music", 2, &tw0, &th0);
    text_at((1280 - (int)tw0) / 2, 28, 2, COL_TITLE, "Music");
    const int count = g_mus_count;
    if (count > 0) {
        /* five cards: the chosen one big in the middle, the others smaller and fainter to each side */
        for (int off = 2; off >= -2; off--) {
            const int j = ((g_mus_cursor + off) % count + count) % count;
            const int ad = off < 0 ? -off : off;
            const float size = off == 0 ? 250.0f : (ad == 1 ? 200.0f : 160.0f);
            const float cx = 640.0f + (float)off * 190.0f;
            const float x = cx - size / 2.0f, y = 350.0f - size / 2.0f;
            const uint32_t a = off == 0 ? 0xFFu : (ad == 1 ? 0xB0u : 0x60u);
            ui_fill(x - 8.0f, y - 8.0f, size + 16.0f, size + 16.0f, 30.0f, (a << 24) | 0x101828);
            ui_ring(x - 8.0f, y - 8.0f, size + 16.0f, size + 16.0f, 30.0f, 1.5f, (a << 24) | 0xFFFFFF);
            ui_flush();
            const int idx = (j == playing && playing_cover >= 0) ? playing_cover : (j % ui_cover_count());
            ui_cover(idx, x, y, size, 24.0f, (float)a / 255.0f);
            ui_flush();
        }
        const char *name = g_mus_names[g_mus_cursor];
        uint32_t tw, th;
        xsdk_text_measure(name, 1, &tw, &th);
        text_at((1280 - (int)tw) / 2, 490, 1, COL_TEXT, name);
        uint32_t aw, ah;
        xsdk_text_measure("FILES oussi", 1, &aw, &ah);
        text_at((1280 - (int)aw) / 2, 516, 1, COL_DIM, "FILES oussi");
    }
    /* the glass bar: the cover, the song, the wave, the time, and the progress line on top */
    const float px = 150.0f, py = 64.0f, pw = 980.0f, ph = 88.0f;   /* the bar: top centre, as in the design */
    ui_fill(px, py, pw, ph, 44.0f, 0x66202A3C);
    ui_ring(px, py, pw, ph, 44.0f, 1.5f, 0x26FFFFFF);
    ui_flush();
    float frac = (player_active() && inf.seconds) ? (float)pos / (float)inf.seconds : 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    ui_fill(px + 40.0f, py + 78.0f, pw - 80.0f, 4.0f, 2.0f, 0x33FFFFFF);
    ui_fill(px + 40.0f, py + 78.0f, (pw - 80.0f) * frac, 4.0f, 2.0f, accent);
    ui_flush();
    const int thumb = (player_active() && playing_cover >= 0) ? playing_cover : (g_mus_cursor % ui_cover_count());
    ui_cover(thumb, px + 16.0f, py + 16.0f, 56.0f, 12.0f, 1.0f);
    ui_flush();
    const char *now = player_active() ? inf.title : (count ? g_mus_names[g_mus_cursor] : "-");
    text_at((int)px + 96, (int)py + 14, 1, COL_TEXT, now);
    put((int)px + 96, (int)py + 42, COL_DIM, "%s", "FILES oussi");
    /* the wave: five bars that move while a song plays */
    for (int k = 0; k < 6; k++) {
        const float h = (player_active() && !player_paused()) ? (float)(10 + ((pos * 7u + (unsigned)k * 13u) % 18u)) : 10.0f;
        ui_fill(px + 620.0f + (float)k * 10.0f, py + 44.0f - h / 2.0f, 4.0f, h, 2.0f, accent);
    }
    ui_flush();
    put((int)px + 790, (int)py + 36, COL_DIM, "%u:%02u / %u:%02u", (unsigned)(pos / 60), (unsigned)(pos % 60),
        (unsigned)(inf.seconds / 60), (unsigned)(inf.seconds % 60));
    /* the controls: previous, play / pause (the big one), next */
    ui_button(8, 470.0f, 620.0f, 44.0f, 1.0f);
    ui_button(1, 608.0f, 600.0f, 64.0f, 1.0f);
    ui_button(9, 696.0f, 620.0f, 44.0f, 1.0f);
    ui_flush();
    uint32_t hw, hh;
    xsdk_text_measure("Up/Down choose   A play   LB/RB back and forward   B back", 1, &hw, &hh);
    text_at((1280 - (int)hw) / 2, 690, 1, COL_DIM, "Up/Down choose   A play   LB/RB back and forward   B back");
    ui_flush();
}

static void draw_card_modern(void)
{
    return;   /* the old white card is retired: the bar at the top is the only now-playing view */
    if (g_card_frames <= 0 || !player_active())
        return;
    const PlayerInfo inf = player_info();
    const uint32_t pos = player_position_seconds();
    /* the light card of the new look: the round cover sticks out of its left edge */
    const float x = 800.0f, y = 14.0f, w = 440.0f, h = 118.0f;
    const float cx = x + 58.0f;                       /* the card's left edge, the cover overlaps it */
    const float cw = w - 58.0f;
    ui_soft(cx + 4.0f, y + 10.0f, cw - 8.0f, h - 6.0f, 26.0f, 26.0f, 0x44000000);   /* shadow */
    ui_fill(cx, y, cw, h, 26.0f, 0xF7FFFFFF);
    const int idx = cover_index_of(&inf);
    const float cs = 112.0f, cvx = x - 2.0f, cvy = y + (h - cs) / 2.0f;
    ui_soft(cvx + 4.0f, cvy + 8.0f, cs - 8.0f, cs - 8.0f, cs * 0.5f, 10.0f, 0x44000000);
    if (idx >= 0)
        ui_cover(idx, cvx, cvy, cs, cs * 0.5f, 1.0f);
    else
        ui_fill(cvx, cvy, cs, cs, cs * 0.5f, 0xFF26324A);
    const float bx = cx + 116.0f, bar_w = cw - 136.0f;
    float frac = inf.seconds ? (float)pos / (float)inf.seconds : 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    ui_fill(bx, y + 66.0f, bar_w, 5.0f, 2.5f, 0xFFD6D6DC);                /* the track */
    ui_fill(bx, y + 66.0f, bar_w * frac, 5.0f, 2.5f, 0xFF1F4FD6);          /* the played part */
    ui_icon(ICON_SOUND, bx + bar_w - 26.0f, y + 12.0f, 22.0f, 0xFF9A9AA2);  /* the volume icon */
    /* the controls: previous and play on the left, next inside a ring on the right */
    const float cy = y + 74.0f;
    ui_button_tint(8, bx, cy, 26.0f, 0xFF202024);                          /* previous: LB, dark */
    ui_button(1, bx + 36.0f, cy - 4.0f, 30.0f, 1.0f);                       /* play / pause: A */
    ui_fill(bx + bar_w - 36.0f, cy - 6.0f, 38.0f, 38.0f, 19.0f, 0xFFF0F0F4);
    ui_ring(bx + bar_w - 36.0f, cy - 6.0f, 38.0f, 38.0f, 19.0f, 2.0f, 0xFFCFCFD6);
    ui_button_tint(9, bx + bar_w - 30.0f, cy - 0.0f, 26.0f, 0xFF202024);    /* next: RB, dark */
    ui_flush();
    text_at((int)bx, (int)y + 14, 1, 0xFF1B1B1F, inf.title);
    put((int)bx, (int)y + 36, 0xFF7A7A82, "%s", inf.artist);
    put((int)bx + 80, (int)y + 94, 0xFF9A9AA2, "%u:%02u / %u:%02u",
        (unsigned)(pos / 60), (unsigned)(pos % 60), (unsigned)(inf.seconds / 60), (unsigned)(inf.seconds % 60));
}

/* The bottom help: each button as its picture from the sprite sheet, then its name. */
static void draw_help_bar_modern(int y)
{
    /* button, second button (-1 for none), the label */
    static const struct { int b1, b2, string; } items[6] = {
        { 1, -1, S_HB_OPEN }, { 0, -1, S_HB_BACK }, { 2, -1, S_HB_MARK }, { 3, -1, S_HB_MENU },
        { 8, 9, S_HB_LANG }, { 11, -1, S_HB_SETTINGS },   /* -2: the Select (Back) key, drawn as a small label */
    };
    const float total_x = 640.0f;
    float widths[6];
    float sum = 0.0f;
    float pad = 26.0f;                  /* the room around each label; it shrinks when the labels are long */
    for (int pass = 0; pass < 2; pass++) {
    sum = 0.0f;
    for (int i = 0; i < 6; i++) {
        /* measured in the font that is drawn: an Arabic picture, the chosen font, or the built-in one */
        const char *label = T(items[i].string);
        int tw = 0;
        const int ar = g_lang == LANG_AR ? ui_arabic_find(label) : -1;
        if (ar >= 0) tw = ui_arabic_width(ar);
        else if (g_font == 4 && ui_user_font_ready()) tw = ui_user_text_width(label);
        else if (g_font > 0 && g_font < 4) tw = ui_text_width(g_font - 1, label);
        else { uint32_t bw, bh; xsdk_text_measure(label, 1, &bw, &bh); tw = (int)bw; }
        const float icon_w = items[i].b1 == -2 ? 56.0f : (items[i].b2 >= 0 ? 60.0f : 30.0f);
        widths[i] = icon_w + 8.0f + (float)tw + pad;
        sum += widths[i];
    }
    if (sum <= 1140.0f) break;
    pad = 10.0f;
    }
    const float bw = sum + 40.0f > 1200.0f ? 1200.0f : sum + 40.0f;
    ui_fill(total_x - bw / 2.0f, 650.0f, bw, 46.0f, 23.0f, 0x40141A26);
    ui_ring(total_x - bw / 2.0f, 650.0f, bw, 46.0f, 23.0f, 1.5f, 0x22FFFFFF);
    ui_flush();
    float x = total_x - sum / 2.0f;
    for (int i = 0; i < 6; i++) {
        if (items[i].b1 == -2) {
            ui_fill(x, (float)y - 14.0f, 52.0f, 28.0f, 14.0f, 0x40FFFFFF);
            ui_ring(x, (float)y - 14.0f, 52.0f, 28.0f, 14.0f, 1.0f, 0x33FFFFFF);
            ui_flush();
            text_at((int)x + 8, y - 9, 1, 0xFFE6ECF5, "Select");
        } else {
            ui_button(items[i].b1, x, (float)y - 14.0f, 28.0f, 1.0f);
        }
        if (items[i].b2 >= 0)
            ui_button(items[i].b2, x + 30.0f, (float)y - 14.0f, 28.0f, 1.0f);
        x += widths[i];
    }
    ui_flush();
    x = total_x - sum / 2.0f;
    for (int i = 0; i < 6; i++) {
        text_at((int)x + (items[i].b1 == -2 ? 62 : (items[i].b2 >= 0 ? 68 : 38)), y - 10, 1, 0xFFDDE3EC, T(items[i].string));
        x += widths[i];
    }
}

/* The tiles view: the items as big tiles in a grid, folders with their picture. */
static void draw_tiles_modern(const Browser *b)
{
    for (int r = 0; r < GRID_ROWS; r++)
        for (int c = 0; c < GRID_COLS; c++) {
            const int i = b->top + r * GRID_COLS + c;
            if (i >= b->count)
                return;
            const FoEntry *e = &b->list[i];
            const float x = (float)(GRID_X + c * (TILE_W + 16)), y = (float)(GRID_Y + r * (TILE_H + 14));
            ui_fill(x, y, (float)TILE_W, (float)TILE_H, 18.0f, 0x40141A26);
            if (b->marked[i])
                ui_fill(x, y, (float)TILE_W, (float)TILE_H, 18.0f, 0x4030D158);
            if (i == b->cursor)
                selection_pill(x, y, (float)TILE_W, (float)TILE_H, 18.0f);
            if (e->is_dir) {
                const float s = 96.0f, ix = x + (TILE_W - s) / 2.0f, iy = y + 14.0f;
                if (g_folder_style == 2 && ui_has_custom_icon())
                    ui_custom_icon(ix, iy, s, 0xFFFFFFFF);
                else if (g_folder_style == 1)
                    ui_button_tint(10, ix, iy, s, FOLDER_COLORS[g_folder_color]);
                else
                    ui_icon(ICON_FOLDER, ix, iy, s, FOLDER_COLORS[g_folder_color]);
            } else {
                ui_icon(ICON_FILE, x + (TILE_W - 64.0f) / 2.0f, y + 16.0f, 64.0f, 0xFFDCE1EA);
            }
        }
    ui_flush();
}

static void draw_tiles_text(const Browser *b)
{
    for (int r = 0; r < GRID_ROWS; r++)
        for (int c = 0; c < GRID_COLS; c++) {
            const int i = b->top + r * GRID_COLS + c;
            if (i >= b->count)
                return;
            const FoEntry *e = &b->list[i];
            const int x = GRID_X + c * (TILE_W + 16), y = GRID_Y + r * (TILE_H + 14);
            char name[64];
            snprintf(name, sizeof name, "%.30s%s", e->name, e->is_dir ? "/" : "");
            uint32_t tw, th;
            xsdk_text_measure(name, 1, &tw, &th);
            put(x + (TILE_W - (int)tw) / 2, y + TILE_H - 30, e->is_dir ? COL_DIR : COL_TEXT, "%s", name);
        }
}

/* the details card of the SIML.ZIP look: icon, kind, size, name, and where an extraction goes */
static void draw_siml_card(const Browser *b)
{
    if (!g_siml || b->count == 0 || b->cursor < 0 || b->cursor >= b->count) return;
    const FoEntry *e = &b->list[b->cursor];
    const int x = 780, y = 140, w = 460, h = 500;
    char size[32];
    human_size(size, sizeof size, e->size);
    ui_fill((float)x, (float)y, (float)w, (float)h, 24.0f, 0x40141A26);
    ui_ring((float)x, (float)y, (float)w, (float)h, 24.0f, 1.5f, 0x22FFFFFF);
    ui_flush();
    /* the picture sits on a dark square inside the card, so it shows on any background; it follows the Folder style */
    ui_fill((float)(x + 20), (float)(y + 20), 72.0f, 72.0f, 18.0f, 0x66101828);
    ui_ring((float)(x + 20), (float)(y + 20), 72.0f, 72.0f, 18.0f, 1.2f, 0x26FFFFFF);
    ui_flush();
    if (e->is_dir && g_folder_style == 2 && ui_has_custom_icon())
        ui_custom_icon((float)(x + 28), (float)(y + 28), 56.0f, 0xFFFFFFFF);
    else if (e->is_dir && g_folder_style == 1)
        ui_button_tint(10, (float)(x + 28), (float)(y + 28), 56.0f, FOLDER_COLORS[g_folder_color]);
    else
        ui_icon(e->is_dir ? ICON_FOLDER : ICON_FILE, (float)(x + 28), (float)(y + 28), 56.0f,
            e->is_dir ? FOLDER_COLORS[g_folder_color] : 0xFFDCE1EA);
    ui_flush();
    put(x + 110, y + 40, 0xFF30D158, "%s", e->is_dir ? "Folder" : "File");
    put(x + 110, y + 70, COL_DIM, "%s", e->is_dir ? "" : size);
    put(x + 24, y + 140, COL_TEXT, "%.34s", e->name);
    ui_fill((float)(x + 18), (float)(y + 360), (float)(w - 36), (float)100, 16.0f, 0x40141A26);
    ui_flush();
    put(x + 36, y + 380, COL_DIM, "%s", "Extracts to a new folder:");
    put(x + 36, y + 410, COL_TEXT, "%.30s", e->name);
}

/* a picture icon (for the wallpaper item): a frame, a sun and a hill, drawn from shapes */
static void draw_picture_icon(float x, float y, float size, uint32_t argb)
{
    ui_ring(x, y, size, size, size * 0.18f, size * 0.07f, argb);
    ui_fill(x + size * 0.22f, y + size * 0.20f, size * 0.18f, size * 0.18f, size * 0.09f, argb);
    ui_fill(x + size * 0.14f, y + size * 0.52f, size * 0.72f, size * 0.26f, size * 0.07f, argb);
    ui_flush();
}

static void draw_frame_modern(void)
{
    ui_fill(0, 0, 1280, 720, 0, 0xFF000000);   /* clear: nothing from the last frame stays */
    ui_flush();
    if (g_mode == MODE_EDITOR) {
        draw_editor();
        return;
    }
    if (g_mode == MODE_DOWNLOAD) {
        draw_download_screen();
        return;
    }
    if (g_mode == MODE_MUSIC) {
        draw_music_modern();
        draw_help_bar_modern(673);
        return;
    }
    if (g_intro_frames > 0) {
        draw_intro_modern();
        g_intro_frames--;
        return;
    }
    const Browser *b = &g_b;
    const int w_list = g_siml ? 700 : MLIST_W;

    /* ---- shapes under the first text: wallpaper, divider, the list's pills and icons, the help bar */
    if (ui_has_background())
        ui_background();
    else
        ui_wallpaper();
    ui_fill(MLIST_X, 124, w_list, 1, 0, 0x26FFFFFF);
    if (g_view_grid)
        draw_tiles_modern(b);
    for (int row = 0; row < (g_view_grid ? 0 : g_list_rows); row++) {
        int i = b->top + row;
        if (i >= b->count)
            break;
        const FoEntry *e = &b->list[i];
        float y = (float)(MLIST_Y + row * MROW_H);
        const float ph = (float)(MROW_H - 4);
        /* each row sits on a faint glass strip, so the rows are easy to tell apart */
        ui_fill((float)MLIST_X, (float)(MLIST_Y + row * MROW_H), (float)(w_list - 4), (float)(MROW_H - 4), 12.0f, 0x12FFFFFF);
        ui_flush();
        if (b->marked[i])
            ui_fill(MLIST_X - 8, y, w_list + 16, ph, MPILL_R, 0x4030D158);
        if (i == b->cursor)
            selection_pill(MLIST_X - 8, y, w_list + 16, ph, MPILL_R);
        int icon = b->marked[i] ? ICON_ALL : (e->is_dir ? ICON_FOLDER : ICON_FILE);
        uint32_t color = b->marked[i] ? 0xFF30D158 : (e->is_dir ? FOLDER_COLORS[g_folder_color] : 0xFFDCE1EA);
        const float isz = (float)ICON_PX[g_icon_size];
        if (e->is_dir && !b->marked[i] && g_folder_style == 2 && ui_has_custom_icon())
            ui_custom_icon(MLIST_X + 6, y + (ph - isz) / 2.0f, isz, 0xFFFFFFFF);
        else if (e->is_dir && !b->marked[i] && g_folder_style == 1)
            ui_button_tint(10, MLIST_X + 6, y + (ph - isz) / 2.0f, isz, FOLDER_COLORS[g_folder_color]);
        else
            ui_icon(icon, MLIST_X + 6, y + (ph - isz) / 2.0f, isz, color);
    }
    ui_flush();

    /* ---- the text over them */
    text_at(MLIST_X, 34, 2, COL_TEXT, T(S_TITLE));
    if (g_card_frames <= 0)
        put(MLIST_X + w_list - 240, 48, COL_DIM, "%s", T(S_DEV));
    put(MLIST_X + 2, 92, COL_DIM, "%s", b->path[0] ? b->path : T(S_DRIVES));
    int m = marked_count(b);
    if (m)
        put(MLIST_X + w_list - 360, 92, COL_MARK, T(S_MARKED), m);
    if (b->count > g_list_rows)
        put(MLIST_X + w_list - 120, 92, COL_DIM, "%d / %d", b->cursor + 1, b->count);
    if (b->count == 0)
        put(MLIST_X + 40, MLIST_Y + 6, COL_DIM, "%s", T(S_EMPTY));
    draw_siml_card(b);
    if (g_view_grid)
        draw_tiles_text(b);
    for (int row = 0; row < (g_view_grid ? 0 : g_list_rows); row++) {
        int i = b->top + row;
        if (i >= b->count)
            break;
        const FoEntry *e = &b->list[i];
        int y = MLIST_Y + row * MROW_H + 5;
        uint32_t color = b->marked[i] ? COL_MARK : (e->is_dir ? COL_DIR : COL_TEXT);
        char name[96];
        snprintf(name, sizeof name, "%.84s%s", e->name, e->is_dir ? "/" : "");
        put(MLIST_X + 44, y, color, "%s", name);
        if (b->path[0] && !e->is_dir) {
            char size[32];
            human_size(size, sizeof size, e->size);
            put(MLIST_X + w_list - 130, y, color, "%12s", size);
        }
    }
    if (g_status_frames > 0) {
        put(MLIST_X + 2, 622, g_status_color, "%.110s", g_status);
        g_status_frames--;
    } else if (g_clip.count) {
        put(MLIST_X + 2, 622, COL_DIM, g_clip.move ? T(S_CLIP_MOVE) : T(S_CLIP_COPY), g_clip.count);
    }
    draw_help_bar_modern(673);          /* the middle of the bar */
    draw_now_playing(MLIST_X + 2, 118);
    draw_card_modern();

    /* ---- a dialog over everything */
    if (g_mode == MODE_MENU) {
        const float x = 400, y = 96, w = 480, h = 528;
        menu_glass(x, y, w, h);
        for (int i = 0; i < M_COUNT; i++) {
            float yy = y + 78 + (float)(i * MROW_H);
            if (i == g_menu_cursor)
                selection_pill(x + 18, yy - 2, w - 36, 32, 16);
            const float ix = g_lang == LANG_AR ? x + w - 56.0f : x + 36.0f;
            if (i == M_WALL)
                draw_picture_icon(ix, yy + 1, (float)ICON_PX[g_icon_size], g_menu_icon_color[i]);
            else
                ui_icon(g_menu_icon[i], ix, yy + 1, (float)ICON_PX[g_icon_size], g_menu_icon_color[i]);
            /* the groups are split by a thin line, like the menus of the new systems */
            if (i == M_NEWDIR || i == M_UNMARK || i == M_UNZIP || i == M_LANG)
                ui_fill(x + 24, yy + MROW_H - 6, w - 48, 1, 0, 0x33FFFFFF);
        }
        ui_flush();
        put_centered(x + w / 2, (int)y + 28, COL_TITLE, T(S_MENU));
        for (int i = 0; i < M_COUNT; i++) {
            const char *label = i == M_SOUND ? (g_sound_on ? T(S_SOUND_ON) : T(S_SOUND_OFF)) : T(g_menu_text[i]);
            if (g_lang == LANG_AR) {
                /* Arabic reads from the right: the text ends near the icon, which sits on the right edge */
                const int ai = ui_arabic_find(label);
                const int tw = ai >= 0 ? ui_arabic_width(ai) : 0;
                put((int)(x + w) - 72 - tw, (int)(y + 78) + i * MROW_H + 4, COL_TEXT, "%s", label);
            } else {
                put((int)x + 80, (int)(y + 78) + i * MROW_H + 4, COL_TEXT, "%s", label);
            }
        }
    } else if (g_mode == MODE_PASSWORD) {
        draw_password_panel();
    } else if (g_mode == MODE_PICK_WALL) {
        draw_pick();
    } else if (g_mode == MODE_UPDATE) {
        draw_update_dialog();
    } else if (g_mode == MODE_SETTINGS) {
        draw_settings();
    } else if (g_mode == MODE_CONFIRM) {
        /* the confirm card: a dark rounded panel, the question in the middle, and Apply / Cancel below */
        char msg[200];
        snprintf(msg, sizeof msg, T(S_CONFIRM), g_pending_delete);
        char *q = strchr(msg, '?');
        if (q) q[1] = 0;                      /* the question only: the buttons say what A and B do */
        uint32_t tw, th;
        xsdk_text_measure(msg, 1, &tw, &th);
        const float w = 520.0f, h = 260.0f, x = (1280.0f - w) / 2.0f, y = (720.0f - h) / 2.0f;
        ui_fill(x, y, w, h, 36.0f, 0xF0141A26);
        ui_ring(x, y, w, h, 36.0f, 1.5f, 0x1CFFFFFF);
        ui_flush();
        text_at((int)(x + (w - (float)tw) / 2.0f), (int)y + 60, 1, COL_TEXT, msg);
        /* Apply: the light pill (A); Cancel: the dark outlined pill (B) */
        ui_fill(x + 40.0f, y + 170.0f, 190.0f, 56.0f, 28.0f, 0xFFD6DAE2);
        ui_fill(x + 290.0f, y + 170.0f, 190.0f, 56.0f, 28.0f, 0x20FFFFFF);
        ui_flush();
        put((int)x + 262, (int)y + 186, 0xFF141A26, "%s", "Ey");
        put((int)x + 410, (int)y + 186, COL_DIM, "%s", "La");
    } else if (g_mode == MODE_BUSY) {
        /* the progress card: a folder icon, the title, the current file, and a light progress bar */
        const float x = 380, y = 260, w = 520, h = 210;
        ui_fill(x, y, w, h, 34.0f, 0xE6141A26);
        ui_ring(x, y, w, h, 34.0f, 1.5f, 0x1CFFFFFF);
        ui_flush();
        ui_icon(ICON_FOLDER, x + 30, y + 40, 72, 0xFF5E5CE6);
        ui_flush();
        uint32_t done = __atomic_load_n(&g_job.fj.done_kb, __ATOMIC_RELAXED), total = g_job.fj.total_kb;
        float fraction = total ? (float)done / (float)total : 0.0f;
        if (fraction > 1.0f)
            fraction = 1.0f;
        char cur[FO_NAME];
        fo_job_current(&g_job.fj, cur, sizeof cur);
        put((int)x + 140, (int)y + 40, COL_TEXT, "%s", T(S_WORKING));
        put((int)x + 140, (int)y + 74, COL_DIM, "%.34s", cur);
        put((int)x + 140, (int)y + 100, COL_DIM, "%u %s", (unsigned)g_job.fj.files_done, T(S_FILES));
        const float track_x = x + 30, track_y = y + 150, track_w = w - 60.0f;
        ui_fill(track_x, track_y, track_w, 12, 6, 0x33FFFFFF);
        if (fraction > 0.0f) {
            float fw = track_w * fraction;
            if (fw < 12.0f)
                fw = 12.0f;
            ui_fill(track_x, track_y, fw, 12, 6, 0xFFE6E9F0);
        }
        ui_flush();
        put((int)x + 30, (int)y + 176, COL_DIM, "%s", T(S_CANCEL_HINT));
    }
    ui_flush();
}
#endif

static void draw_intro(void)
{
    uint32_t w, h;
    xsdk_text_measure(T(S_TITLE), 4, &w, &h);
    text_at((SCREEN_W - (int)w) / 2, 250, 4, COL_TITLE, T(S_TITLE));
    xsdk_text_measure("oussixit", 2, &w, &h);
    text_at((SCREEN_W - (int)w) / 2, 360, 2, COL_TEXT, "oussixit");
    xsdk_text_measure(T(S_DEV), 1, &w, &h);
    text_at((SCREEN_W - (int)w) / 2, 420, 1, COL_DIM, T(S_DEV));
}

/* the now-playing bar of the glass look: top centre, the cover, the song, the wave, the time, the progress on top */
static void draw_now_bar_modern(void)
{
    const PlayerInfo inf = player_info();
    const uint32_t pos = player_position_seconds();
    const float px = 290.0f, py = 16.0f, pw = 700.0f, ph = 56.0f;
    const uint32_t accent = 0xFF000000 | ACCENTS[g_accent];
    ui_fill(px, py, pw, ph, 28.0f, 0x66202A3C);
    ui_ring(px, py, pw, ph, 28.0f, 1.2f, 0x26FFFFFF);
    ui_flush();
    float frac = inf.seconds ? (float)pos / (float)inf.seconds : 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    ui_fill(px + 24.0f, py + 3.0f, pw - 48.0f, 3.0f, 1.5f, 0x33FFFFFF);
    ui_fill(px + 24.0f, py + 3.0f, (pw - 48.0f) * frac, 3.0f, 1.5f, accent);
    ui_flush();
    const int c = cover_index_of(&inf);
    ui_cover(c >= 0 ? c : 0, px + 10.0f, py + 8.0f, 40.0f, 8.0f, 1.0f);
    ui_flush();
    text_at((int)px + 60, (int)py + 10, 1, COL_TEXT, inf.title);
    put((int)px + 60, (int)py + 32, COL_DIM, "%s", inf.artist);
    for (int k = 0; k < 4; k++) {
        const float h = player_paused() ? 8.0f : (float)(8 + ((pos * 5u + (unsigned)k * 11u) % 14u));
        ui_fill(px + 380.0f + (float)k * 8.0f, py + 28.0f - h / 2.0f, 3.0f, h, 1.5f, accent);
    }
    ui_flush();
    put((int)px + 520, (int)py + 20, COL_DIM, "%u:%02u / %u:%02u",
        (unsigned)(pos / 60), (unsigned)(pos % 60), (unsigned)(inf.seconds / 60), (unsigned)(inf.seconds % 60));
    ui_flush();
}

static void draw_now_playing(int x, int y)
{
    if (g_modern) {
        /* the bar stays while a song list is loaded (the music keeps playing, the bar keeps showing it) */
        if (player_count() > 0)
            draw_now_bar_modern();
        return;
    }
    if (!player_active() || (g_modern && g_card_frames > 0) || g_mode == MODE_PICK_WALL || g_mode == MODE_SETTINGS)
        return;
    const PlayerInfo inf = player_info();
    const uint32_t pos = player_position_seconds();
    put(x, y, COL_MARK, "%s %s  -  %s   %u:%02u / %u:%02u",
        player_paused() ? "||" : ">", inf.title, inf.artist,
        (unsigned)(pos / 60), (unsigned)(pos % 60), (unsigned)(inf.seconds / 60), (unsigned)(inf.seconds % 60));
}

static void draw_frame(void)
{
#ifndef UI_CLASSIC
    if (g_modern) {
        draw_frame_modern();
        return;
    }
#endif
    if (g_intro_frames > 0) {
        draw_intro();
        g_intro_frames--;
        return;
    }
    text_at(MARGIN_X, 6, 2, COL_TITLE, T(S_TITLE));
    put(SCREEN_W - MARGIN_X - 240, 14, COL_DIM, "%s", T(S_DEV));
    put(MARGIN_X, 56, COL_DIM, "%s", g_b.path[0] ? g_b.path : T(S_DRIVES));
    draw_now_playing(MARGIN_X, 78);
    int m = marked_count(&g_b);
    if (m)
        put(SCREEN_W - 200, 56, COL_MARK, T(S_MARKED), m);
    draw_list();
    if (g_mode == MODE_PICK_WALL)
        draw_pick();
    else if (g_mode == MODE_SETTINGS)
        draw_settings();
    else if (g_mode == MODE_UPDATE)
        draw_update_dialog();
    else if (g_mode == MODE_PASSWORD)
        draw_password_panel();
    else if (g_mode == MODE_MENU)
        draw_menu();
    else if (g_mode == MODE_CONFIRM)
        draw_confirm();
    else if (g_mode == MODE_BUSY)
        draw_busy();

    if (g_status_frames > 0) {
        put(MARGIN_X, SCREEN_H - 62, g_status_color, "%.120s", g_status);
        g_status_frames--;
    } else if (g_clip.count) {
        put(MARGIN_X, SCREEN_H - 62, COL_DIM, g_clip.move ? T(S_CLIP_MOVE) : T(S_CLIP_COPY), g_clip.count);
    }
    put(MARGIN_X, SCREEN_H - 36, COL_DIM, "%s", T(S_HELP));
}

/* ------------------------------------------------------------ main */

enum { BUFFERS = 2, SWAP_INTERVAL = 1, BEGIN_TIMEOUT_MS = 5000 };

#ifdef H264_ENABLED
/* the download-ahead thread: runs one function on a new console thread, and sleeps (for the wait loops) */
struct PfJob { void (*fn)(void *); void *ctx; };
static uint32_t pf_entry(void *c)
{
    struct PfJob *j = c;
    j->fn(j->ctx);
    free(j);
    return 0;
}
static void pf_start(void (*fn)(void *), void *ctx)
{
    struct PfJob *j = malloc(sizeof *j);
    if (!j) return;
    j->fn = fn;
    j->ctx = ctx;
    HANDLE th = 0;
    if (!NT_SUCCESS(xsdk_thread_create(&th, 512 * 1024, pf_entry, j))) free(j);
}
static void pf_sleep(int ms) { xsdk_thread_sleep((uint32_t)ms); }
/* polled while the decoder waits for a segment: keeps the buttons working (B stops) and redraws the bar */
static int pf_cancelled(void)
{
    static double last_draw = 0.0;
    const Pad p = read_pad();
    if (p.pressed & PAD_B) { g_vid_action = VA_STOP; return 1; }
    g_vid_buffering = 1;
    const double now = vid_wall();
    if (now - last_draw >= 0.5) {
        last_draw = now;
        g_vid_overlay_until = now + 1.5;
        video_show();
    }
    return 0;
}

static const PrefetchHost g_pf_host = { pf_start, pf_sleep, pf_cancelled };
#endif

int main(void)
{
    xsdk_log_write("files: start (FILES oussi, by oussixit)");
    config_load();
#ifdef H264_ENABLED
    video_set_prefetch_host(&g_pf_host);
#endif
    NTSTATUS st = xsdk_gpu_open();
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("files: xsdk_gpu_open failed: 0x%08X", (unsigned)st);
        return 1;
    }
    uint32_t width = 0, height = 0;
    st = xsdk_present_open(XSDK_DISPLAY_720P, BUFFERS, SWAP_INTERVAL, &width, &height);
    g_scr_w = width;
    g_scr_h = height;
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("files: xsdk_present_open failed: 0x%08X", (unsigned)st);
        return 1;
    }
    st = xsdk_text_open();
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("files: xsdk_text_open failed: 0x%08X", (unsigned)st);
        xsdk_present_close();
        xsdk_gpu_close();
        return 1;
    }
    xsdk_log_write("files: display %ux%u", (unsigned)width, (unsigned)height);
#ifndef UI_CLASSIC
    g_modern = ui_open();
    if (g_modern) {
        g_list_rows = 14;
        base_find();
        music_set_extra(g_base);
        user_font_load();
        ftp_load_cfg();
        ftp_local_ip();
        ftp_toggle();                       /* the FTP server is always on, when the app opens (once user and password are set) */
    }
    xsdk_log_write("files: glass look %s", g_modern ? "on" : "off (text only)");
#endif

    audio_start();
    player_init();
    {
        char saved[FO_PATH] = "";
        FILE *cf = fopen(WALL_CFG, "r");
        if (cf) {
            if (fgets(saved, sizeof saved, cf)) {
                size_t l = strlen(saved);
                while (l && (saved[l - 1] == 10 || saved[l - 1] == 13)) saved[--l] = 0;
            }
            fclose(cf);
        }
#ifndef UI_CLASSIC
        ui_wallpaper_palette(g_bg);
        if (saved[0] && g_modern) {
            char full[FO_PATH];
            path_from_store(saved, full, sizeof full);
            wallpaper_load_frames(full, NULL);
        }
#endif
    }
    install_pending_update();
    update_check_startup();
    {
        char mdir[MUSIC_PATH];
        if (music_find(mdir, sizeof mdir) && music_load(mdir) > 0 && player_play()) {
            snprintf(g_music_dir, sizeof g_music_dir, "%s", mdir);
            make_song_folders();
            xsdk_log_write("files: music from %s (%d songs)", mdir, player_count());
            if (!g_modern) g_card_frames = CARD_FRAMES;
        }
    }
    sfx(SFX_INTRO);
    browser_load(&g_b, "");

    while (!g_quit) {
        if (g_card_frames > 0)
            g_card_frames--;
#ifndef UI_CLASSIC
        ui_background_tick(16);
        dl_poll();
#endif
        const Pad pad = read_pad();
        update(&pad);

        uint32_t address;
        st = xsdk_present_begin(&address, BEGIN_TIMEOUT_MS);
        if (!NT_SUCCESS(st)) {
            xsdk_log_write("files: xsdk_present_begin failed: 0x%08X", (unsigned)st);
            break;
        }
        xsdk_gpu_set_target(width, height);
#ifndef UI_CLASSIC
        if (g_modern)
            ui_begin_frame(width, height);
#endif
        draw_frame();
#ifndef UI_CLASSIC
        if (g_modern)
            ui_flush();
#endif
        xsdk_gpu_resolve(address, width, height, COL_BG);
        xsdk_present_end();
    }

    if (g_mode == MODE_BUSY) {                 /* leaving while a job runs: stop it first */
        __atomic_store_n(&g_job.fj.cancel, 1, __ATOMIC_RELAXED);
        job_finish();
    }
    browser_free(&g_b);
    player_shutdown();
    audio_stop();
#ifndef UI_CLASSIC
    if (g_modern)
        ui_close();
#endif
    xsdk_text_close();
    xsdk_present_close();
    st = xsdk_gpu_close();
    if (!NT_SUCCESS(st))
        xsdk_log_write("files: xsdk_gpu_close failed: 0x%08X", (unsigned)st);
    xsdk_log_write("files: done");
    return 0;
}
