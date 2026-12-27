#include "ftpd.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <signal.h>
#include <unistd.h>

#define LINE_MAX_FTP 512
#define XFER_BUF 8192

typedef struct {
    int ctl;
    int pasv_listen;
    int logged_in;
    int user_seen;
    char user[64];
    char cwd[512];
    const FtpConfig *cfg;
} Session;

static void send_all(int fd, const char *s, size_t n)
{
    while (n > 0) {
        const ssize_t w = send(fd, s, n, 0);
        if (w <= 0) return;
        s += w;
        n -= (size_t)w;
    }
}

static void reply(Session *s, int code, const char *text)
{
    char line[LINE_MAX_FTP];
    const int n = snprintf(line, sizeof line, "%d %s\r\n", code, text);
    send_all(s->ctl, line, (size_t)n);
}

static int read_line(int fd, char *out, size_t cap)
{
    size_t n = 0;
    while (n + 1 < cap) {
        char c;
        const ssize_t r = recv(fd, &c, 1, 0);
        if (r <= 0) return -1;
        if (c == '\n') break;
        if (c != '\r') out[n++] = c;
    }
    out[n] = 0;
    return 0;
}

static int clean_cwd(const char *base, const char *arg, char *out, size_t cap);

/* the real path of a name the client sent: cleaned first, so it can never leave the root; -1 when bad */
static int real_path(const Session *s, const char *name, char *out, size_t cap)
{
    char clean[512];
    if (clean_cwd(s->cwd, name ? name : "", clean, sizeof clean) != 0) return -1;
    snprintf(out, cap, "%s%s", s->cfg->root, clean);
    return 0;
}

static int clean_cwd(const char *base, const char *arg, char *out, size_t cap)
{
    char tmp[512];
    if (arg[0] == '/') snprintf(tmp, sizeof tmp, "%s", arg);
    else snprintf(tmp, sizeof tmp, "%s/%s", base, arg);
    char parts[32][128];
    int np = 0;
    char *save = NULL;
    char copy[512];
    snprintf(copy, sizeof copy, "%s", tmp);
    for (char *p = strtok_r(copy, "/", &save); p; p = strtok_r(NULL, "/", &save)) {
        if (!strcmp(p, ".") || !*p) continue;
        if (!strcmp(p, "..")) { if (np > 0) np--; continue; }
        if (np >= 32 || strlen(p) >= 128) return -1;
        snprintf(parts[np++], 128, "%s", p);
    }
    if (np == 0) { snprintf(out, cap, "/"); return 0; }
    size_t pos = 0;
    out[0] = 0;
    for (int i = 0; i < np; i++) {
        const int w = snprintf(out + pos, cap - pos, "/%s", parts[i]);
        if (w < 0 || (size_t)w >= cap - pos) return -1;
        pos += (size_t)w;
    }
    return 0;
}

static int data_accept(Session *s)
{
    if (s->pasv_listen < 0) return -1;
    fd_set rf;
    FD_ZERO(&rf);
    FD_SET(s->pasv_listen, &rf);
    struct timeval tv = { 20, 0 };
    if (select(s->pasv_listen + 1, &rf, NULL, NULL, &tv) <= 0) return -1;
    const int d = accept(s->pasv_listen, NULL, NULL);
    close(s->pasv_listen);
    s->pasv_listen = -1;
    return d;
}

typedef struct { int data; } ListCtx;

static void list_entry(void *ctx, const char *name, int is_dir, uint64_t size)
{
    ListCtx *lc = ctx;
    char line[LINE_MAX_FTP];
    const int n = snprintf(line, sizeof line, "%srw-r--r-- 1 ftp ftp %llu Jan  1  2026 %s\r\n",
                           is_dir ? "d" : "-", (unsigned long long)size, name);
    send_all(lc->data, line, (size_t)n);
}

static void handle_pasv(Session *s)
{
    if (s->pasv_listen >= 0) { close(s->pasv_listen); s->pasv_listen = -1; }
    const int l = socket(AF_INET, SOCK_STREAM, 0);
    if (l < 0) { reply(s, 425, "Cannot open the data connection"); return; }
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = 0;
    if (bind(l, (struct sockaddr *)&a, sizeof a) != 0 || listen(l, 1) != 0) { close(l); reply(s, 425, "Cannot open the data connection"); return; }
    socklen_t len = sizeof a;
    getsockname(l, (struct sockaddr *)&a, &len);
    struct sockaddr_in me;
    socklen_t ml = sizeof me;
    getsockname(s->ctl, (struct sockaddr *)&me, &ml);
    unsigned ip = ntohl(me.sin_addr.s_addr);
    if (s->cfg->advertise_ip) ip = s->cfg->advertise_ip;
    const unsigned port = ntohs(a.sin_port);
    s->pasv_listen = l;
    char text[128];
    snprintf(text, sizeof text, "Entering Passive Mode (%u,%u,%u,%u,%u,%u)",
             (ip >> 24) & 255, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, (port >> 8) & 255, port & 255);
    reply(s, 227, text);
}

static void handle_epsv(Session *s)
{
    if (s->pasv_listen >= 0) { close(s->pasv_listen); s->pasv_listen = -1; }
    const int l = socket(AF_INET, SOCK_STREAM, 0);
    if (l < 0) { reply(s, 425, "Cannot open the data connection"); return; }
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = 0;
    if (bind(l, (struct sockaddr *)&a, sizeof a) != 0 || listen(l, 1) != 0) { close(l); reply(s, 425, "Cannot open the data connection"); return; }
    socklen_t len = sizeof a;
    getsockname(l, (struct sockaddr *)&a, &len);
    const unsigned port = ntohs(a.sin_port);
    s->pasv_listen = l;
    char text[128];
    snprintf(text, sizeof text, "Entering Extended Passive Mode (|||%u|)", port);
    reply(s, 229, text);
}

static void handle_list(Session *s, const char *arg)
{
    char dir[1024];
    if (real_path(s, arg && arg[0] ? arg : "", dir, sizeof dir) != 0) { reply(s, 550, "Bad path"); return; }
    reply(s, 150, "Opening data connection for the listing");
    const int d = data_accept(s);
    if (d < 0) { reply(s, 425, "No data connection"); return; }
    ListCtx lc = { d };
    const int rc = s->cfg->fs.list(dir, list_entry, &lc);
    close(d);
    reply(s, rc == 0 ? 226 : 550, rc == 0 ? "Listing done" : "Cannot list this folder");
}

static void handle_retr(Session *s, const char *arg)
{
    char path[1024];
    if (real_path(s, arg, path, sizeof path) != 0) { reply(s, 550, "Bad path"); return; }
    FILE *f = fopen(path, "rb");
    if (!f) { reply(s, 550, "File not found"); return; }
    reply(s, 150, "Opening data connection for the file");
    const int d = data_accept(s);
    if (d < 0) { fclose(f); reply(s, 425, "No data connection"); return; }
    static unsigned char buf[XFER_BUF];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) send_all(d, (const char *)buf, n);
    fclose(f);
    close(d);
    reply(s, 226, "Transfer done");
}

static void handle_stor(Session *s, const char *arg)
{
    char path[1024];
    if (real_path(s, arg, path, sizeof path) != 0) { reply(s, 550, "Bad path"); return; }
    FILE *f = fopen(path, "wb");
    if (!f) { reply(s, 550, "Cannot write this file"); return; }
    reply(s, 150, "Opening data connection for the upload");
    const int d = data_accept(s);
    if (d < 0) { fclose(f); reply(s, 425, "No data connection"); return; }
    static unsigned char buf[XFER_BUF];
    int bad = 0;
    for (;;) {
        const ssize_t r = recv(d, buf, sizeof buf, 0);
        if (r <= 0) break;
        if (fwrite(buf, 1, (size_t)r, f) != (size_t)r) { bad = 1; break; }
    }
    fclose(f);
    close(d);
    reply(s, bad ? 451 : 226, bad ? "Write failed" : "Upload done");
}

static void handle_session(int ctl, const FtpConfig *cfg, volatile int *stop)
{
    Session s;
    memset(&s, 0, sizeof s);
    s.ctl = ctl;
    s.pasv_listen = -1;
    s.cfg = cfg;
    snprintf(s.cwd, sizeof s.cwd, "/");
    reply(&s, 220, "FILES oussi FTP ready");
    char line[LINE_MAX_FTP];
    while (!*stop) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(ctl, &rf);
        struct timeval tv = { 1, 0 };
        if (select(ctl + 1, &rf, NULL, NULL, &tv) <= 0) continue;
        if (read_line(ctl, line, sizeof line) != 0) break;
        char *arg = strchr(line, ' ');
        if (arg) *arg++ = 0;
        for (char *p = line; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
        if (!strcmp(line, "USER")) {
            snprintf(s.user, sizeof s.user, "%s", arg ? arg : "");
            s.user_seen = 1;
            reply(&s, 331, "Password needed");
        } else if (!strcmp(line, "PASS")) {
            if (s.user_seen && !strcmp(s.user, cfg->user) && arg && !strcmp(arg, cfg->pass)) {
                s.logged_in = 1;
                reply(&s, 230, "Logged in");
            } else {
                reply(&s, 530, "Login incorrect");
            }
        } else if (!strcmp(line, "QUIT")) {
            reply(&s, 221, "Goodbye");
            break;
        } else if (!strcmp(line, "NOOP")) {
            reply(&s, 200, "OK");
        } else if (!strcmp(line, "SYST")) {
            reply(&s, 215, "UNIX Type: L8");
        } else if (!strcmp(line, "FEAT")) {
            { static const char feat[] = "211-Features\r\n EPSV\r\n PASV\r\n SIZE\r\n UTF8\r\n211 End\r\n"; send_all(ctl, feat, sizeof feat - 1); }
        } else if (!strcmp(line, "TYPE") || !strcmp(line, "MODE") || !strcmp(line, "STRU") || !strcmp(line, "OPTS")) {
            reply(&s, 200, "OK");
        } else if (!s.logged_in) {
            reply(&s, 530, "Log in first");
        } else if (!strcmp(line, "PWD")) {
            char text[600];
            snprintf(text, sizeof text, "\"%s\" is the current folder", s.cwd);
            reply(&s, 257, text);
        } else if (!strcmp(line, "CWD") || !strcmp(line, "CDUP")) {
            char next[512];
            const char *target = !strcmp(line, "CDUP") ? ".." : (arg ? arg : "/");
            if (clean_cwd(s.cwd, target, next, sizeof next) != 0) { reply(&s, 550, "Bad path"); continue; }
            char path[1024];
            snprintf(path, sizeof path, "%s%s", cfg->root, next);
            if (cfg->fs.is_dir && cfg->fs.is_dir(path)) {
                snprintf(s.cwd, sizeof s.cwd, "%s", next);
                reply(&s, 250, "Folder changed");
            } else {
                reply(&s, 550, "No such folder");
            }
        } else if (!strcmp(line, "PASV")) {
            handle_pasv(&s);
        } else if (!strcmp(line, "EPSV")) {
            handle_epsv(&s);
        } else if (!strcmp(line, "LIST") || !strcmp(line, "NLST")) {
            handle_list(&s, arg);
        } else if (!strcmp(line, "RETR")) {
            handle_retr(&s, arg ? arg : "");
        } else if (!strcmp(line, "STOR")) {
            handle_stor(&s, arg ? arg : "");
        } else if (!strcmp(line, "DELE")) {
            char path[1024];
            const int ok = real_path(&s, arg ? arg : "", path, sizeof path) == 0 && cfg->fs.remove_file && cfg->fs.remove_file(path) == 0;
            reply(&s, ok ? 250 : 550, ok ? "Deleted" : "Cannot delete");
        } else if (!strcmp(line, "MKD")) {
            char path[1024];
            const int ok = real_path(&s, arg ? arg : "", path, sizeof path) == 0 && cfg->fs.mkdir && cfg->fs.mkdir(path) == 0;
            reply(&s, ok ? 257 : 550, ok ? "Folder made" : "Cannot make the folder");
        } else if (!strcmp(line, "SIZE")) {
            char path[1024];
            if (real_path(&s, arg ? arg : "", path, sizeof path) != 0) { reply(&s, 550, "Bad path"); continue; }
            FILE *f = fopen(path, "rb");
            if (!f) { reply(&s, 550, "No such file"); continue; }
            fseek(f, 0, SEEK_END);
            char text[32];
            snprintf(text, sizeof text, "%ld", ftell(f));
            fclose(f);
            reply(&s, 213, text);
        } else {
            reply(&s, 502, "Not supported");
        }
    }
    if (s.pasv_listen >= 0) close(s.pasv_listen);
}

int ftpd_serve(int port, const FtpConfig *cfg, volatile int *stop)
{
    if (!cfg || !cfg->user || !cfg->pass || !cfg->user[0] || !cfg->pass[0]) return -1;
    signal(SIGPIPE, SIG_IGN);   /* a client that hangs up must not stop the server */
    const int l = socket(AF_INET, SOCK_STREAM, 0);
    if (l < 0) return -1;
    int one = 1;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons((uint16_t)port);
    if (bind(l, (struct sockaddr *)&a, sizeof a) != 0 || listen(l, 2) != 0) { close(l); return -1; }
    while (!*stop) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(l, &rf);
        struct timeval tv = { 0, 500000 };
        if (select(l + 1, &rf, NULL, NULL, &tv) <= 0) continue;
        const int c = accept(l, NULL, NULL);
        if (c < 0) continue;
        handle_session(c, cfg, stop);
        close(c);
    }
    close(l);
    return 0;
}
