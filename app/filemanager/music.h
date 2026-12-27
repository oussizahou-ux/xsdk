/* music: the songs that play by themselves. They live in a folder named GY7, inside the app's folder
 * (for example hdd:/FILES oussi/GY7). The first copy of GY7 found is used. */
#ifndef MUSIC_H
#define MUSIC_H

#include <stdbool.h>

#define MUSIC_PATH 512

/* Finds the GY7 folder and writes its path into out. False if none of the places has one. */
bool music_find(char *out, int cap);
void music_set_extra(const char *folder);   /* the GY7 folder inside this folder is looked at first */
/* Makes the folder's WAV files the playlist (in name order) and returns how many. */
int music_load(const char *dir);

#endif
