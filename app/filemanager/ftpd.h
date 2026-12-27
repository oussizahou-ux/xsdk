/* ftpd: a small FTP server (passive mode) for the files on the console. One client at a time.
 * Login is required: the user and password come from the app (never open without them). */
#ifndef FTPD_H
#define FTPD_H
#include <stdint.h>

typedef struct {
    int (*list)(const char *path, void (*cb)(void *ctx, const char *name, int is_dir, uint64_t size), void *ctx);
    int (*mkdir)(const char *path);
    int (*remove_file)(const char *path);
    int (*is_dir)(const char *path);
} FtpFsOps;

typedef struct {
    const char *root;
    const char *user;
    const char *pass;
    FtpFsOps fs;
} FtpConfig;

int ftpd_serve(int port, const FtpConfig *cfg, volatile int *stop);

#endif
