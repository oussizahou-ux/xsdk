/* Small stand-ins for two symbols the Xbox FFmpeg build needs and the Xbox C library does not provide.
 * ffmpeg_video_work: a timing hook of the patched FFmpeg (it does nothing here).
 * times: process times, used by FFmpeg only for its timing; the Xbox has none, so it reports "not available". */
void ffmpeg_video_work(unsigned us, int frame)
{
    (void)us;
    (void)frame;
}

long times(void *buf)
{
    (void)buf;
    return -1;
}
