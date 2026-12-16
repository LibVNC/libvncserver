/* Private RFB to FFmpeg pixel format mapping for Open H.264.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef RFB_H264_PIXEL_FORMAT_H
#define RFB_H264_PIXEL_FORMAT_H

#include <rfb/rfbproto.h>
#include <libavutil/common.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>

#define RFB_H264_MAX_PAYLOAD (64 * 1024 * 1024)
#define RFB_H264_MAX_PIXELS (8192 * 4608)

/* A coded frame may cover the padded desktop even for a small rectangle. */
static int64_t
rfbH264PaddedPixels(int width, int height)
{
    return FFALIGN((int64_t)width, 64) * FFALIGN((int64_t)height, 64);
}

typedef struct {
    struct SwsContext *sws;
    int width, height, flags;
    enum AVPixelFormat src, dst;
} rfbH264Scaler;

/* swscale normalizes RGB0 and YUVJ formats internally, so cache the
 * requested formats rather than comparing them with the normalized ones. */
static struct SwsContext *
rfbH264GetScaler(rfbH264Scaler *s, int width, int height, enum AVPixelFormat src,
                 enum AVPixelFormat dst, int flags)
{
    if (!s->sws || s->width != width || s->height != height ||
        s->src != src || s->dst != dst || s->flags != flags) {
        sws_freeContext(s->sws);
        s->sws = sws_getContext(width, height, src, width, height, dst, flags, NULL, NULL, NULL);
        s->width = width;
        s->height = height;
        s->src = src;
        s->dst = dst;
        s->flags = flags;
    }
    return s->sws;
}

static enum AVPixelFormat
rfbH264PixelFormat(const rfbPixelFormat *fmt)
{
    int r = fmt->redShift, g = fmt->greenShift, b = fmt->blueShift;
    int bits = fmt->bitsPerPixel;

    /* Packed RGB24 may lack the input padding required by swscale.
     * Use exact RFB scaling for low bit depths to avoid dithering. */
    if (bits != 32 || fmt->redMax != 255 || fmt->greenMax != 255 || fmt->blueMax != 255)
        return AV_PIX_FMT_NONE;

    /* RFB shifts count bits; FFmpeg names these formats in byte order. */
    if (fmt->bigEndian) {
        r = bits - 8 - r;
        g = bits - 8 - g;
        b = bits - 8 - b;
    }
    if (r == 0 && g == 8 && b == 16) return AV_PIX_FMT_RGB0;
    if (b == 0 && g == 8 && r == 16) return AV_PIX_FMT_BGR0;
    if (r == 8 && g == 16 && b == 24) return AV_PIX_FMT_0RGB;
    if (b == 8 && g == 16 && r == 24) return AV_PIX_FMT_0BGR;
    return AV_PIX_FMT_NONE;
}

#endif
