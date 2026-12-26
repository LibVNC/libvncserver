/*
 *  Copyright (C) 2025 Kibeom Lee.  All Rights Reserved.
 *
 *  This is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This software is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this software; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307,
 *  USA.
 */

#include <rfb/rfb.h>

#ifdef LIBVNCSERVER_HAVE_LIBAVCODEC

#include <limits.h>
#include <string.h>
#include <stdint.h>

#include <libavcodec/avcodec.h>
#include <libavutil/imgutils.h>
#include <libavutil/opt.h>
#include <libavutil/pixfmt.h>
#include "h264.h"

#include "private.h"

#define H264_LOG_PREFIX "H264: "

typedef struct rfbH264EncoderContext {
    struct rfbH264EncoderContext *prev;
    struct rfbH264EncoderContext *next;
    int x;
    int y;
    int w;
    int h;
    struct AVCodecContext *encoder;
    struct AVFrame *frame;
    struct AVPacket *packet;
    rfbH264Scaler scaler;
    uint8_t *rgbBuffer;
    size_t rgbBufferSize;
    uint8_t *encodeBuffer;
    size_t encodeBufferSize;
    int64_t framePts;
    rfbBool forceKeyframe;
    rfbBool openFailed;
} rfbH264EncoderContext;

#define RFB_H264_MAX_CONTEXTS 64

static void
rfbClientH264AppendContext(rfbClientPtr cl, rfbH264EncoderContext *ctx)
{
    ctx->prev = cl->h264ContextsTail;
    ctx->next = NULL;
    if (cl->h264ContextsTail != NULL) {
        cl->h264ContextsTail->next = ctx;
    } else {
        cl->h264ContextsHead = ctx;
    }
    cl->h264ContextsTail = ctx;
}

static void
rfbClientH264DetachContext(rfbClientPtr cl, rfbH264EncoderContext *ctx)
{
    if (ctx->prev != NULL) {
        ctx->prev->next = ctx->next;
    } else {
        cl->h264ContextsHead = ctx->next;
    }
    if (ctx->next != NULL) {
        ctx->next->prev = ctx->prev;
    } else {
        cl->h264ContextsTail = ctx->prev;
    }
    ctx->prev = NULL;
    ctx->next = NULL;
}

static rfbH264EncoderContext *
rfbClientH264FindContext(rfbClientPtr cl, int x, int y, int w, int h)
{
    rfbH264EncoderContext *ctx;

    for (ctx = cl->h264ContextsHead; ctx != NULL; ctx = ctx->next) {
        if (ctx->x == x && ctx->y == y && ctx->w == w && ctx->h == h) {
            return ctx;
        }
    }

    return NULL;
}

static void
rfbClientH264ReleaseContext(rfbClientPtr cl, rfbH264EncoderContext *ctx)
{
    if (ctx == NULL) {
        return;
    }

    rfbClientH264DetachContext(cl, ctx);

    if (ctx->encoder != NULL) {
        avcodec_free_context(&ctx->encoder);
    }
    av_frame_free(&ctx->frame);
    av_packet_free(&ctx->packet);
    sws_freeContext(ctx->scaler.sws);
    free(ctx->rgbBuffer);
    free(ctx->encodeBuffer);
    if (cl->h264ContextCount > 0) {
        cl->h264ContextCount--;
    }

    free(ctx);
}

static void
rfbClientH264ReleaseAllContexts(rfbClientPtr cl)
{
    rfbH264EncoderContext *ctx = cl->h264ContextsHead;

    if (ctx != NULL) {
        cl->h264NeedsResetAll = TRUE;
    }

    while (ctx != NULL) {
        rfbH264EncoderContext *next = ctx->next;
        rfbClientH264ReleaseContext(cl, ctx);
        ctx = next;
    }

    cl->h264ContextsHead = NULL;
    cl->h264ContextsTail = NULL;
    cl->h264ContextCount = 0;
}

static void
rfbClientH264MoveContextToTail(rfbClientPtr cl, rfbH264EncoderContext *ctx)
{
    if (ctx == NULL || cl->h264ContextsTail == ctx) {
        return;
    }

    rfbClientH264DetachContext(cl, ctx);
    rfbClientH264AppendContext(cl, ctx);
}

static void
rfbClientH264MarkAllForKeyframe(rfbClientPtr cl)
{
    rfbH264EncoderContext *ctx;

    for (ctx = cl->h264ContextsHead; ctx != NULL; ctx = ctx->next) {
        ctx->forceKeyframe = TRUE;
    }
}

static rfbH264EncoderContext *
rfbClientH264AcquireContext(rfbClientPtr cl, int x, int y, int w, int h)
{
    rfbH264EncoderContext *ctx = rfbClientH264FindContext(cl, x, y, w, h);

    if (ctx)
        return ctx;

    if (!x && !y && w == cl->scaledScreen->width && h == cl->scaledScreen->height)
        rfbClientH264ReleaseAllContexts(cl);

    if (cl->h264ContextCount >= RFB_H264_MAX_CONTEXTS && cl->h264ContextsHead != NULL) {
        rfbClientH264ReleaseContext(cl, cl->h264ContextsHead);
    }

    ctx = (rfbH264EncoderContext *)calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        rfbLog(H264_LOG_PREFIX "failed to allocate encoder context\n");
        return NULL;
    }

    ctx->x = x;
    ctx->y = y;
    ctx->w = w;
    ctx->h = h;
    ctx->forceKeyframe = TRUE;
    ctx->framePts = 0;

    rfbClientH264AppendContext(cl, ctx);
    cl->h264ContextCount++;

    return ctx;
}

static rfbBool
rfbClientH264EnsureEncodeCapacity(rfbH264EncoderContext *ctx, size_t required)
{
    if (required > ctx->encodeBufferSize) {
        uint8_t *buf = (uint8_t *)realloc(ctx->encodeBuffer, required);
        if (buf == NULL) {
            rfbLog(H264_LOG_PREFIX "failed to allocate %lu bytes for encoded buffer\n", (unsigned long)required);
            return FALSE;
        }
        ctx->encodeBuffer = buf;
        ctx->encodeBufferSize = required;
    }
    return TRUE;
}

static rfbBool
rfbClientH264AppendBytes(rfbH264EncoderContext *ctx, const uint8_t *data, size_t len, size_t *offset)
{
    if (len > RFB_H264_MAX_PAYLOAD - *offset || !rfbClientH264EnsureEncodeCapacity(ctx, *offset + len)) {
        return FALSE;
    }
    memcpy(ctx->encodeBuffer + *offset, data, len);
    *offset += len;
    return TRUE;
}

static const AVCodec *
rfbH264SoftwareEncoder(void)
{
    const AVCodec *codec = avcodec_find_encoder_by_name("libx264");
    return codec ? codec : avcodec_find_encoder_by_name("libopenh264");
}

static rfbBool
rfbH264ValidSize(int w, int h)
{
    return w > 0 && h > 0 && w <= UINT16_MAX && h <= UINT16_MAX &&
           rfbH264PaddedPixels(w, h) <= RFB_H264_MAX_PIXELS;
}

rfbBool
rfbH264EncoderAvailable(rfbScreenInfoPtr screen)
{
    return screen->serverFormat.trueColour && rfbH264ValidSize(screen->width, screen->height) &&
           rfbH264SoftwareEncoder() != NULL;
}

void
rfbClientH264ReleaseEncoder(rfbClientPtr cl)
{
    if (cl == NULL) {
        return;
    }

    rfbClientH264ReleaseAllContexts(cl);
    cl->h264ForceKeyframe = FALSE;
    cl->h264NeedsResetAll = FALSE;
}

static rfbBool
rfbClientH264EnsureEncoder(rfbH264EncoderContext *ctx)
{
    /* Pad YUV420P to even dimensions, keeping the original RFB rectangle. */
    const int width = FFMAX((ctx->w + 1) & ~1, 16);
    const int height = FFMAX((ctx->h + 1) & ~1, 16);

    if (ctx->encoder == NULL) {
        const AVCodec *codec = rfbH264SoftwareEncoder();
        AVCodecContext *codecCtx;

        if (codec == NULL) {
            rfbLog(H264_LOG_PREFIX "H.264 encoder not available\n");
            return FALSE;
        }

        codecCtx = avcodec_alloc_context3(codec);
        if (codecCtx == NULL) {
            rfbLog(H264_LOG_PREFIX "failed to allocate encoder context\n");
            return FALSE;
        }

        codecCtx->width = width;
        codecCtx->height = height;
        codecCtx->time_base = av_make_q(1, 30);
        codecCtx->framerate = av_make_q(30, 1);
#ifdef AV_PROFILE_H264_CONSTRAINED_BASELINE
        codecCtx->profile = AV_PROFILE_H264_CONSTRAINED_BASELINE;
#else
        codecCtx->profile = FF_PROFILE_H264_CONSTRAINED_BASELINE;
#endif
        /* Match swscale's default limited-range BT.601 conversion. */
        codecCtx->color_range = AVCOL_RANGE_MPEG;
        codecCtx->colorspace = AVCOL_SPC_SMPTE170M;
        codecCtx->color_primaries = AVCOL_PRI_SMPTE170M;
        codecCtx->color_trc = AVCOL_TRC_SMPTE170M;
        codecCtx->gop_size = INT_MAX;
        codecCtx->max_b_frames = 0;
        codecCtx->pix_fmt = AV_PIX_FMT_YUV420P;
        codecCtx->thread_count = 1;
        codecCtx->slices = 1; /* Some viewers treat each slice as a frame. */
        codecCtx->thread_type = FF_THREAD_SLICE;
        codecCtx->flags |= AV_CODEC_FLAG_LOW_DELAY;

        codecCtx->bit_rate = (int64_t)width * height * 4;

        if (strcmp(codec->name, "libx264") == 0 &&
            (av_opt_set(codecCtx->priv_data, "profile", "baseline", 0) < 0 ||
             av_opt_set(codecCtx->priv_data, "preset", "veryfast", 0) < 0 ||
             av_opt_set(codecCtx->priv_data, "tune", "zerolatency", 0) < 0 ||
             av_opt_set(codecCtx->priv_data, "forced-idr", "1", 0) < 0)) {
            ctx->openFailed = TRUE;
            avcodec_free_context(&codecCtx);
            return FALSE;
        }

        if (avcodec_open2(codecCtx, codec, NULL) < 0) {
            ctx->openFailed = TRUE;
            rfbLog(H264_LOG_PREFIX "failed to open encoder\n");
            avcodec_free_context(&codecCtx);
            return FALSE;
        }

        ctx->encoder = codecCtx;
        ctx->framePts = 0;
        ctx->forceKeyframe = TRUE;
    }

    if (ctx->frame == NULL) {
        ctx->frame = av_frame_alloc();
        if (ctx->frame == NULL) {
            rfbLog(H264_LOG_PREFIX "failed to allocate frame\n");
            avcodec_free_context(&ctx->encoder);
            ctx->encoder = NULL;
            return FALSE;
        }
        ctx->frame->format = ctx->encoder->pix_fmt;
        ctx->frame->width = ctx->encoder->width;
        ctx->frame->height = ctx->encoder->height;

        if (av_frame_get_buffer(ctx->frame, 32) < 0) {
            rfbLog(H264_LOG_PREFIX "failed to allocate frame buffer\n");
            av_frame_free(&ctx->frame);
            avcodec_free_context(&ctx->encoder);
            ctx->encoder = NULL;
            return FALSE;
        }
    }

    if (ctx->packet == NULL) {
        ctx->packet = av_packet_alloc();
        if (ctx->packet == NULL) {
            rfbLog(H264_LOG_PREFIX "failed to allocate packet\n");
            av_frame_free(&ctx->frame);
            avcodec_free_context(&ctx->encoder);
            ctx->encoder = NULL;
            return FALSE;
        }
    }

    return TRUE;
}

static rfbBool
rfbClientH264EnsureRgbBuffer(rfbH264EncoderContext *ctx)
{
    int size = av_image_get_buffer_size(AV_PIX_FMT_RGB0, ctx->encoder->width,
                                        ctx->encoder->height, 1);
    size_t required;

    if (size < 0)
        return FALSE;
    required = (size_t)size + AV_INPUT_BUFFER_PADDING_SIZE;

    if (required > ctx->rgbBufferSize) {
        uint8_t *buf = (uint8_t *)realloc(ctx->rgbBuffer, required);
        if (buf == NULL) {
            rfbLog(H264_LOG_PREFIX "failed to allocate RGB buffer (%lu bytes)\n", (unsigned long)required);
            return FALSE;
        }
        memset(buf + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
        ctx->rgbBuffer = buf;
        ctx->rgbBufferSize = required;
    }
    return TRUE;
}

static uint8_t
rfbClientH264ScaleComponent(uint32_t value, uint32_t max)
{
    if (max == 0) {
        return 0;
    }
    return (uint8_t)((value * 255U + (max / 2U)) / max);
}

static void
rfbH264UnpackPixels(const rfbPixelFormat *fmt, const uint8_t *src, int stride,
                    uint8_t *dst, int dstStride, int width, int height)
{
    uint8_t red[256], green[256], blue[256];
    int bytes = fmt->bitsPerPixel / 8, i, x, y;
    rfbBool useLut = fmt->redMax <= 255 && fmt->greenMax <= 255 && fmt->blueMax <= 255;

    if (useLut) {
        for (i = 0; i <= fmt->redMax; ++i)
            red[i] = rfbClientH264ScaleComponent(i, fmt->redMax);
        for (i = 0; i <= fmt->greenMax; ++i)
            green[i] = rfbClientH264ScaleComponent(i, fmt->greenMax);
        for (i = 0; i <= fmt->blueMax; ++i)
            blue[i] = rfbClientH264ScaleComponent(i, fmt->blueMax);
    }
    for (y = 0; y < height; ++y) {
        const uint8_t *in = src + (size_t)y * stride;
        uint8_t *out = dst + (size_t)y * dstStride;
        for (x = 0; x < width; ++x, in += bytes, out += 4) {
            uint32_t pixel = 0, r, g, b;
            if (bytes == 1)
                pixel = in[0];
            else if (bytes == 2)
                pixel = fmt->bigEndian ? (in[0] << 8) | in[1] : (in[1] << 8) | in[0];
            else
                for (i = 0; i < bytes; ++i)
                    pixel = (pixel << 8) | in[fmt->bigEndian ? i : bytes - 1 - i];
            r = (pixel >> fmt->redShift) & fmt->redMax;
            g = (pixel >> fmt->greenShift) & fmt->greenMax;
            b = (pixel >> fmt->blueShift) & fmt->blueMax;
            out[0] = useLut ? red[r] : rfbClientH264ScaleComponent(r, fmt->redMax);
            out[1] = useLut ? green[g] : rfbClientH264ScaleComponent(g, fmt->greenMax);
            out[2] = useLut ? blue[b] : rfbClientH264ScaleComponent(b, fmt->blueMax);
            out[3] = 0;
        }
    }
}

static rfbBool
rfbClientH264ConvertFrame(rfbScreenInfoPtr screen, rfbH264EncoderContext *ctx)
{
    const rfbPixelFormat *fmt = &screen->serverFormat;
    const int bits = fmt->bitsPerPixel, bytes = bits / 8;
    const int stride = screen->paddedWidthInBytes;
    AVFrame *frame = ctx->frame;
    enum AVPixelFormat format = rfbH264PixelFormat(fmt);
    struct SwsContext *sws;
    const uint8_t *src[4] = { NULL };
    int linesize[4] = { 0 };

    if (!fmt->trueColour || (bits != 8 && bits != 16 && bits != 24 && bits != 32) ||
        fmt->redShift >= bits || fmt->greenShift >= bits || fmt->blueShift >= bits)
        return FALSE;

    src[0] = (const uint8_t *)screen->frameBuffer + (size_t)ctx->y * stride + (size_t)ctx->x * bytes;
    linesize[0] = stride;
    if (format == AV_PIX_FMT_NONE || frame->width != ctx->w || frame->height != ctx->h) {
        const int step = 4;
        int x, y;
        uint8_t *dst;
        if (!rfbClientH264EnsureRgbBuffer(ctx))
            return FALSE;
        linesize[0] = frame->width * step;
        dst = ctx->rgbBuffer;
        if (format == AV_PIX_FMT_NONE)
            rfbH264UnpackPixels(fmt, src[0], stride, dst, linesize[0], ctx->w, ctx->h);
        for (y = 0; y < ctx->h; ++y, dst += linesize[0]) {
            if (format != AV_PIX_FMT_NONE)
                memcpy(dst, src[0] + (size_t)y * stride, ctx->w * step);
            for (x = ctx->w; x < frame->width; ++x)
                memcpy(dst + x * step, dst + (ctx->w - 1) * step, step);
        }
        for (; y < frame->height; ++y, dst += linesize[0])
            memcpy(dst, dst - linesize[0], linesize[0]);
        src[0] = ctx->rgbBuffer;
        if (format == AV_PIX_FMT_NONE)
            format = AV_PIX_FMT_RGB0;
    }

    sws = rfbH264GetScaler(&ctx->scaler, frame->width, frame->height, format,
                           frame->format, SWS_BILINEAR | SWS_ACCURATE_RND);
    return sws && sws_scale(sws, src, linesize, 0, frame->height,
                            frame->data, frame->linesize) == frame->height;
}

static rfbBool
rfbClientH264EncodeFrame(rfbScreenInfoPtr screen, rfbH264EncoderContext *ctx, rfbBool forceKeyframe, size_t *encodedSizeOut)
{
    AVCodecContext *codecCtx = ctx->encoder;
    AVFrame *frame = ctx->frame;
    AVPacket *packet = ctx->packet;
    size_t encodedSize = 0;
    int ret;

    if (codecCtx == NULL || frame == NULL || packet == NULL) {
        return FALSE;
    }

    if (av_frame_make_writable(frame) < 0) {
        rfbLog(H264_LOG_PREFIX "frame not writable\n");
        return FALSE;
    }

    frame->pict_type = forceKeyframe ? AV_PICTURE_TYPE_I : AV_PICTURE_TYPE_P;
#ifdef AV_FRAME_FLAG_KEY
    if (forceKeyframe)
        frame->flags |= AV_FRAME_FLAG_KEY;
    else
        frame->flags &= ~AV_FRAME_FLAG_KEY;
#endif

    if (!rfbClientH264ConvertFrame(screen, ctx))
        return FALSE;

    frame->pts = ctx->framePts++;

    ret = avcodec_send_frame(codecCtx, frame);
    if (ret < 0) {
        rfbLog(H264_LOG_PREFIX "encoder rejected frame (%d)\n", ret);
        return FALSE;
    }

    for (;;) {
        ret = avcodec_receive_packet(codecCtx, packet);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) {
            break;
        }
        if (ret < 0) {
            rfbLog(H264_LOG_PREFIX "encoder failed (%d)\n", ret);
            return FALSE;
        }

        /* Both software encoders emit Annex B with in-band SPS/PPS. */
        if (packet->size < 4 || packet->data[0] || packet->data[1] ||
            !(packet->data[2] == 1 || (!packet->data[2] && packet->data[3] == 1)) ||
            !rfbClientH264AppendBytes(ctx, packet->data, packet->size, &encodedSize)) {
            av_packet_unref(packet);
            return FALSE;
        }
        av_packet_unref(packet);
    }

    if (encodedSize == 0) {
        rfbLog(H264_LOG_PREFIX "encoder produced no output\n");
        return FALSE;
    }

    *encodedSizeOut = encodedSize;
    return TRUE;
}

static rfbH264EncoderContext *
rfbClientH264PrepareContext(rfbClientPtr cl, int x, int y, int w, int h)
{
    rfbH264EncoderContext *ctx;
    rfbBool forceKeyframe;

    if (!rfbH264ValidSize(w, h))
        return NULL;

    /* Do not hold updateMutex while encoding or writing to the socket. */
    LOCK(cl->updateMutex);
    forceKeyframe = cl->h264ForceKeyframe;
    cl->h264ForceKeyframe = FALSE;
    UNLOCK(cl->updateMutex);
    if (forceKeyframe) {
        rfbClientH264MarkAllForKeyframe(cl);
        cl->h264NeedsResetAll = TRUE;
    }

    ctx = rfbClientH264AcquireContext(cl, x, y, w, h);
    if (!ctx)
        return NULL;
    if (forceKeyframe)
        ctx->openFailed = FALSE;
    if (ctx->openFailed || !rfbClientH264EnsureEncoder(ctx))
        return NULL;
    return ctx;
}

rfbBool
rfbH264PrepareUpdate(rfbClientPtr cl)
{
    if (!cl->scaledScreen->serverFormat.trueColour)
        return FALSE;
    return rfbClientH264PrepareContext(cl, 0, 0, cl->scaledScreen->width,
                                       cl->scaledScreen->height) != NULL;
}

rfbBool
rfbSendRectEncodingH264(rfbClientPtr cl,
                        int x,
                        int y,
                        int w,
                        int h)
{
    size_t encodedSize = 0;
    rfbFramebufferUpdateRectHeader rect;
    rfbOpenH264Header hdr;
    uint32_t flags = rfbOpenH264FlagNone;
    int64_t rawEquivalent;
    rfbH264EncoderContext *ctx;
    rfbBool forceKeyframe;

    if (cl == NULL || cl->scaledScreen == NULL || cl->scaledScreen->frameBuffer == NULL) {
        return FALSE;
    }

    if (w <= 0 || h <= 0)
        return TRUE;
    if (x < 0 || y < 0 || w > cl->scaledScreen->width - x || h > cl->scaledScreen->height - y)
        return FALSE;

    ctx = rfbClientH264PrepareContext(cl, x, y, w, h);
    if (!ctx)
        return rfbSendRectEncodingRaw(cl, x, y, w, h);

    forceKeyframe = ctx->forceKeyframe || cl->h264NeedsResetAll;

    if (!rfbClientH264EncodeFrame(cl->scaledScreen, ctx, forceKeyframe, &encodedSize)) {
        goto encodeFailed;
    }

    rect.r.x = Swap16IfLE((uint16_t)x);
    rect.r.y = Swap16IfLE((uint16_t)y);
    rect.r.w = Swap16IfLE((uint16_t)w);
    rect.r.h = Swap16IfLE((uint16_t)h);
    rect.encoding = Swap32IfLE(rfbEncodingOpenH264);

    if (cl->h264NeedsResetAll) {
        flags |= rfbOpenH264FlagResetAllContexts;
    }
    if (forceKeyframe) {
        flags |= rfbOpenH264FlagResetContext;
    }

    hdr.length = Swap32IfLE((uint32_t)encodedSize);
    hdr.flags = Swap32IfLE(flags);

    ctx->forceKeyframe = FALSE;

    if (cl->ublen + sz_rfbFramebufferUpdateRectHeader + sz_rfbOpenH264Header > UPDATE_BUF_SIZE) {
        if (!rfbSendUpdateBuf(cl)) {
            return FALSE;
        }
    }

    memcpy(&cl->updateBuf[cl->ublen], &rect, sz_rfbFramebufferUpdateRectHeader);
    cl->ublen += sz_rfbFramebufferUpdateRectHeader;
    memcpy(&cl->updateBuf[cl->ublen], &hdr, sz_rfbOpenH264Header);
    cl->ublen += sz_rfbOpenH264Header;

    if (!rfbSendUpdateBuf(cl)) {
        return FALSE;
    }

    if (rfbWriteExact(cl, (char *)ctx->encodeBuffer, (int)encodedSize) <= 0) {
        rfbLogPerror(H264_LOG_PREFIX "write");
        rfbCloseClient(cl);
        return FALSE;
    }

    rawEquivalent = (int64_t)w * h * (cl->format.bitsPerPixel / 8);
    rfbStatRecordEncodingSent(cl, rfbEncodingOpenH264,
                              sz_rfbFramebufferUpdateRectHeader + sz_rfbOpenH264Header + (int)encodedSize,
                              (int)FFMIN(INT_MAX, sz_rfbFramebufferUpdateRectHeader + rawEquivalent));

    if (flags & rfbOpenH264FlagResetAllContexts) {
        cl->h264NeedsResetAll = FALSE;
    }

    rfbClientH264MoveContextToTail(cl, ctx);

    return TRUE;

encodeFailed:
    /* The update header already counts this rectangle. Send Raw instead. */
    rfbClientH264ReleaseContext(cl, ctx);
    return rfbSendRectEncodingRaw(cl, x, y, w, h);
}

#endif /* LIBVNCSERVER_HAVE_LIBAVCODEC */
