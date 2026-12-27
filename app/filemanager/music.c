#include "music.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "fileops.h"
#include "player.h"

static const char *const candidates[] = {
    "hdd:/FILES oussi/GY7",
    "hdd:/Apps/FILES oussi/GY7",
    "usb0:/FILES oussi/GY7",
    "usb1:/FILES oussi/GY7",
    "usb0:/Apps/FILES oussi/GY7",
    "game:/FILES oussi/GY7",
    "game:/GY7",
    "hdd:/GY7",
    "usb0:/GY7",
    "usb1:/GY7",
};

static char g_music_extra[FO_PATH] = "";

void music_set_extra(const char *folder)
{
    snprintf(g_music_extra, sizeof g_music_extra, "%s/GY7", folder);
}

bool music_find(char *out, int cap)
{
    if (g_music_extra[0] && fo_is_dir(g_music_extra)) {
        snprintf(out, cap, "%s", g_music_extra);
        return true;
    }
    for (size_t i = 0; i < sizeof candidates / sizeof candidates[0]; i++) {
        if (fo_is_dir(candidates[i])) {
            snprintf(out, cap, "%s", candidates[i]);
            return true;
        }
    }
    return false;
}

static bool is_wav(const char *name)
{
    const size_t l = strlen(name);
    return l > 4 && !strcasecmp(name + l - 4, ".wav");
}

int music_load(const char *dir)
{
    static char paths[PLAYER_MAX_TRACKS][PLAYER_PATH];
    FoEntry *list = NULL;
    int n = 0, count = 0;
    if (fo_list(dir, &list, &n) != FO_OK)
        return 0;
    for (int i = 0; i < n && count < PLAYER_MAX_TRACKS; i++) {
        if (list[i].is_dir || !is_wav(list[i].name))
            continue;
        if (fo_join(paths[count], PLAYER_PATH, dir, list[i].name) == FO_OK)
            count++;
    }
    fo_list_free(list);
    player_set_list((const char (*)[PLAYER_PATH])paths, count, 0);
    return count;
}
