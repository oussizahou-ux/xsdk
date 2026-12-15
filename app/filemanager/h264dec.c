#include "h264dec.h"

#include <string.h>
#include <stdlib.h>

#include "codec_api.h"

struct H264Dec {
    ISVCDecoder *dec;
};

int h264dec_open(H264Dec **out)
{
    H264Dec *d = calloc(1, sizeof *d);
    if (!d) return -1;
    if (WelsCreateDecoder(&d->dec) != 0 || !d->dec) { free(d); return -2; }
    SDecodingParam p;
    memset(&p, 0, sizeof p);
    p.sVideoProperty.size = sizeof(SVideoProperty);
    p.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    p.uiCpuLoad = 0;
    if ((*d->dec)->Initialize(d->dec, &p) != 0) { WelsDestroyDecoder(d->dec); free(d); return -3; }
    *out = d;
    return 0;
}

void h264dec_close(H264Dec *d)
{
    if (!d) return;
    if (d->dec) WelsDestroyDecoder(d->dec);
    free(d);
}

/* one NAL unit (from its start code up to the next one) */
static int next_nal(const uint8_t *p, size_t len, size_t *start, size_t *end)
{
    size_t i = *end;
    /* find the next 00 00 01 or 00 00 00 01 starting at i */
    while (i + 3 <= len && !(p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1)) i++;
    if (i + 3 > len) return 0;
    *start = i;
    size_t j = i + 3;
    while (j + 3 <= len && !(p[j] == 0 && p[j + 1] == 0 && (p[j + 2] == 1 || (p[j + 2] == 0 && j + 3 < len && p[j + 3] == 1)))) j++;
    *end = (j + 3 <= len) ? j : len;
    return 1;
}

int h264dec_feed(H264Dec *d, const uint8_t *data, size_t len, H264FrameFn fn, void *ctx)
{
    if (!d || !fn) return -1;
    int pictures = 0;
    size_t start = 0, end = 0;
    /* the first NAL starts at the first start code */
    if (!next_nal(data, len, &start, &end)) return 0;
    for (;;) {
        size_t s = start, e = end;
        size_t ns = e, ne = e;
        const int more = next_nal(data, len, &ns, &ne);
        (void)more;
        unsigned char *planes[3] = { NULL, NULL, NULL };
        SBufferInfo info;
        memset(&info, 0, sizeof info);
        const DECODING_STATE st = (*d->dec)->DecodeFrameNoDelay(d->dec, data + s, (int)(e - s), planes, &info);
        if (st != dsErrorFree && st != dsFramePending) return -2;
        if (info.iBufferStatus == 1) {
            const int w = info.UsrData.sSystemBuffer.iWidth;
            const int h = info.UsrData.sSystemBuffer.iHeight;
            if (fn(ctx, w, h, info.pDst[0], info.UsrData.sSystemBuffer.iStride[0],
                   info.pDst[1], info.pDst[2], info.UsrData.sSystemBuffer.iStride[1]) != 0) return -3;
            pictures++;
        }
        if (!more) break;
        start = ns;
        end = ne;
    }
    return pictures;
}
