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

/* Included by rfbclient.c once per BPP. */
#ifdef LIBVNCSERVER_HAVE_LIBAVCODEC

#ifndef LIBVNCCLIENT_H264_COMMON
#define LIBVNCCLIENT_H264_COMMON

#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/pixfmt.h>
#include "h264.h"

#define RFB_CLIENT_H264_MAX_CONTEXTS 64

typedef struct rfbClientH264Context {
    struct rfbClientH264Context *prev;
    struct rfbClientH264Context *next;
    int rx;
    int ry;
    int rw;
    int rh;
    struct AVCodecParserContext *parser;
    struct AVCodecContext *decoder;
    struct AVFrame *frame;
    struct AVFrame *lastFrame;
    struct AVPacket *packet;
    rfbH264Scaler scaler;
    unsigned int refreshCountdown;
} rfbClientH264Context;

static void rfbClientH264ReleaseAllContexts(rfbClient *client);

static rfbBool
rfbClientCanDecodeH264(rfbClient *client)
{
    AVCodecParserContext *parser;
    int bpp = client->format.bitsPerPixel;

    if (!client->format.trueColour || (bpp != 8 && bpp != 16 && bpp != 32) ||
        !avcodec_find_decoder(AV_CODEC_ID_H264))
        return FALSE;

    parser = av_parser_init(AV_CODEC_ID_H264);
    if (!parser)
        return FALSE;
    av_parser_close(parser);
    return TRUE;
}

void
rfbClientH264ReleaseDecoder(rfbClient *client)
{
    if (client == NULL) {
        return;
    }

    rfbClientH264ReleaseAllContexts(client);
}

static void
rfbClientH264AppendContext(rfbClient *client, rfbClientH264Context *ctx)
{
    ctx->prev = client->h264ContextsTail;
    ctx->next = NULL;
    if (client->h264ContextsTail != NULL) {
        client->h264ContextsTail->next = ctx;
    } else {
        client->h264ContextsHead = ctx;
    }
    client->h264ContextsTail = ctx;
}

static void
rfbClientH264DetachContext(rfbClient *client, rfbClientH264Context *ctx)
{
    if (ctx->prev != NULL) {
        ctx->prev->next = ctx->next;
    } else {
        client->h264ContextsHead = ctx->next;
    }
    if (ctx->next != NULL) {
        ctx->next->prev = ctx->prev;
    } else {
        client->h264ContextsTail = ctx->prev;
    }
    ctx->prev = NULL;
    ctx->next = NULL;
}

static rfbClientH264Context *
rfbClientH264FindContext(rfbClient *client, int rx, int ry, int rw, int rh)
{
    rfbClientH264Context *ctx;

    for (ctx = client->h264ContextsHead; ctx != NULL; ctx = ctx->next) {
        if (ctx->rx == rx && ctx->ry == ry && ctx->rw == rw && ctx->rh == rh) {
            return ctx;
        }
    }

    return NULL;
}

static void
rfbClientH264ReleaseContext(rfbClient *client, rfbClientH264Context *ctx)
{
    if (ctx == NULL) {
        return;
    }

    rfbClientH264DetachContext(client, ctx);

    if (client->h264ContextCount > 0) {
        client->h264ContextCount--;
    }

    if (ctx->parser)
        av_parser_close(ctx->parser);
    if (ctx->decoder != NULL) {
        avcodec_free_context(&ctx->decoder);
    }
    av_frame_free(&ctx->frame);
    av_frame_free(&ctx->lastFrame);
    av_packet_free(&ctx->packet);
    sws_freeContext(ctx->scaler.sws);

    free(ctx);
}

static void
rfbClientH264ReleaseAllContexts(rfbClient *client)
{
    rfbClientH264Context *ctx = client->h264ContextsHead;

    while (ctx != NULL) {
        rfbClientH264Context *next = ctx->next;
        rfbClientH264ReleaseContext(client, ctx);
        ctx = next;
    }

    client->h264ContextsHead = NULL;
    client->h264ContextsTail = NULL;
    client->h264ContextCount = 0;
}

static void
rfbClientH264MoveContextToTail(rfbClient *client, rfbClientH264Context *ctx)
{
    if (ctx == NULL || client->h264ContextsTail == ctx) {
        return;
    }

    rfbClientH264DetachContext(client, ctx);
    rfbClientH264AppendContext(client, ctx);
}

static void
rfbClientH264TrimContexts(rfbClient *client)
{
    while (client->h264ContextCount > RFB_CLIENT_H264_MAX_CONTEXTS && client->h264ContextsHead != NULL) {
        rfbClientH264ReleaseContext(client, client->h264ContextsHead);
    }
}

static rfbClientH264Context *
rfbClientH264CreateContext(rfbClient *client, int rx, int ry, int rw, int rh)
{
    rfbClientH264Context *ctx;

    ctx = (rfbClientH264Context *)calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        rfbClientLogEx(client, "Failed to allocate H.264 context\n");
        return NULL;
    }

    ctx->rx = rx;
    ctx->ry = ry;
    ctx->rw = rw;
    ctx->rh = rh;

    rfbClientH264AppendContext(client, ctx);
    client->h264ContextCount++;
    rfbClientH264TrimContexts(client);

    return ctx;
}

/* FFmpeg may check max_pixels against the cropped size only. Check the
 * coded size before decoder setup and each allocation after a resize. */
static enum AVPixelFormat
rfbH264GetFormat(AVCodecContext *avctx, const enum AVPixelFormat *formats)
{
    if (FFALIGN((int64_t)avctx->coded_width, 32) * avctx->coded_height > avctx->max_pixels)
        return AV_PIX_FMT_NONE;
    return avcodec_default_get_format(avctx, formats);
}

static int
rfbH264GetBuffer(AVCodecContext *avctx, AVFrame *frame, int flags)
{
    if (FFALIGN((int64_t)frame->width, 32) * frame->height > avctx->max_pixels)
        return AVERROR(EINVAL);
    return avcodec_default_get_buffer2(avctx, frame, flags);
}

static rfbBool
rfbClientH264EnsureDecoder(rfbClient *client, rfbClientH264Context *ctx)
{
    if (ctx->decoder == NULL) {
        const AVCodec *decoder = avcodec_find_decoder(AV_CODEC_ID_H264);
        if (decoder == NULL) {
            rfbClientLogEx(client, "H.264 decoder not found\n");
            return FALSE;
        }

        ctx->decoder = avcodec_alloc_context3(decoder);
        if (ctx->decoder == NULL) {
            rfbClientLogEx(client, "Failed to allocate H.264 decoder context\n");
            return FALSE;
        }

        ctx->decoder->thread_count = 1; /* Avoid delaying output until the next update. */
        ctx->decoder->thread_type = FF_THREAD_SLICE;
        ctx->decoder->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->decoder->get_format = rfbH264GetFormat;
        ctx->decoder->get_buffer2 = rfbH264GetBuffer;

        if (avcodec_open2(ctx->decoder, decoder, NULL) < 0) {
            rfbClientLogEx(client, "Failed to open H.264 decoder\n");
            avcodec_free_context(&ctx->decoder);
            return FALSE;
        }
    }

    ctx->decoder->max_pixels = FFMIN(rfbH264PaddedPixels(client->width, client->height),
                                    RFB_H264_MAX_PIXELS);
    if (ctx->frame == NULL) {
        ctx->frame = av_frame_alloc();
        if (ctx->frame == NULL) {
            rfbClientLogEx(client, "Failed to allocate H.264 frame\n");
            return FALSE;
        }
    }

    if (ctx->lastFrame == NULL) {
        ctx->lastFrame = av_frame_alloc();
        if (ctx->lastFrame == NULL) {
            rfbClientLogEx(client, "Failed to allocate H.264 frame\n");
            return FALSE;
        }
    }

    if (ctx->packet == NULL) {
        ctx->packet = av_packet_alloc();
        if (ctx->packet == NULL) {
            rfbClientLogEx(client, "Failed to allocate H.264 packet\n");
            return FALSE;
        }
    }

    if (ctx->parser == NULL) {
        ctx->parser = av_parser_init(AV_CODEC_ID_H264);
        if (ctx->parser == NULL) {
            rfbClientLogEx(client, "Failed to create H.264 parser\n");
            return FALSE;
        }
    }

    return TRUE;
}

static rfbBool
rfbClientH264EnsureRawBuffer(rfbClient *client, int required)
{
    if (client->raw_buffer_size < required) {
        char *newBuffer = (char *)realloc(client->raw_buffer, required);
        if (newBuffer == NULL) {
            rfbClientLogEx(client, "Failed to allocate %d bytes for H.264 pixels\n", required);
            return FALSE;
        }
        client->raw_buffer = newBuffer;
        client->raw_buffer_size = required;
    }

    return TRUE;
}

static uint32_t
rfbClientH264ScaleComponent(uint8_t value, uint16_t max)
{
    if (max == 0) {
        return 0;
    }
    return (uint32_t)((value * (uint32_t)max + 127) / 255);
}

/* The color matrix or range can change without a change in frame size. */
static rfbBool
rfbClientH264SetColorspace(struct SwsContext *sws, const AVFrame *frame)
{
    int space, fullRange = frame->color_range == AVCOL_RANGE_JPEG;
    const int *coeffs;

    if (frame->color_range == AVCOL_RANGE_UNSPECIFIED)
        fullRange = frame->format == AV_PIX_FMT_YUVJ420P || frame->format == AV_PIX_FMT_YUVJ422P ||
                    frame->format == AV_PIX_FMT_YUVJ444P || frame->format == AV_PIX_FMT_YUVJ440P ||
                    frame->format == AV_PIX_FMT_YUVJ411P;
    switch (frame->colorspace) {
    case AVCOL_SPC_BT709:      space = SWS_CS_ITU709; break;
    case AVCOL_SPC_FCC:        space = SWS_CS_FCC; break;
    case AVCOL_SPC_SMPTE240M:  space = SWS_CS_SMPTE240M; break;
    case AVCOL_SPC_BT2020_NCL: space = SWS_CS_BT2020; break;
    default:                   space = SWS_CS_ITU601; break;
    }
    coeffs = sws_getCoefficients(space);
    return sws_setColorspaceDetails(sws, coeffs, fullRange,
                                    coeffs, 1, 0, 1 << 16, 1 << 16) >= 0;
}

/* In-place packing is safe: each output pixel takes at most four bytes. */
static void
rfbH264PackPixels(const rfbPixelFormat *fmt, uint8_t *buffer, int stride, int width, int height)
{
    uint32_t red[256], green[256], blue[256];
    int bytes = fmt->bitsPerPixel / 8, i, x, y;
    uint8_t *dst = buffer;

    for (i = 0; i < 256; ++i) {
        red[i] = rfbClientH264ScaleComponent(i, fmt->redMax) << fmt->redShift;
        green[i] = rfbClientH264ScaleComponent(i, fmt->greenMax) << fmt->greenShift;
        blue[i] = rfbClientH264ScaleComponent(i, fmt->blueMax) << fmt->blueShift;
    }
    for (y = 0; y < height; ++y) {
        const uint8_t *src = buffer + (size_t)y * stride;
        for (x = 0; x < width; ++x, src += 4, dst += bytes) {
            uint32_t pixel = red[src[0]] | green[src[1]] | blue[src[2]];
            if (bytes == 1) {
                dst[0] = (uint8_t)pixel;
            } else if (bytes == 2) {
                dst[fmt->bigEndian ? 1 : 0] = (uint8_t)pixel;
                dst[fmt->bigEndian ? 0 : 1] = (uint8_t)(pixel >> 8);
            } else {
                for (i = 0; i < bytes; ++i)
                    dst[fmt->bigEndian ? bytes - 1 - i : i] = (uint8_t)(pixel >> (8 * i));
            }
        }
    }
}

static rfbBool
rfbClientH264BlitFrame(rfbClient *client, rfbClientH264Context *ctx, AVFrame *frame, int destBpp)
{
    const rfbPixelFormat *fmt = &client->format;
    enum AVPixelFormat format = rfbH264PixelFormat(fmt);
    struct SwsContext *sws;
    int64_t width = FFALIGN((int64_t)frame->width, 32);
    int rowBytes = ctx->rw * (destBpp / 8);
    int stride[4] = { 0 };
    uint8_t *dst[4] = { NULL };
    int y;

    if (!fmt->trueColour || fmt->redShift >= destBpp || fmt->greenShift >= destBpp ||
        fmt->blueShift >= destBpp)
        return FALSE;

    /* Direct output and the intermediate RGB0 buffer both use four bytes per pixel. */
    if (width * frame->height > ctx->decoder->max_pixels)
        return FALSE;
    stride[0] = (int)width * 4;
    if (!rfbClientH264EnsureRawBuffer(client, stride[0] * frame->height))
        return FALSE;
    dst[0] = (uint8_t *)client->raw_buffer;
    sws = rfbH264GetScaler(&ctx->scaler, frame->width, frame->height, frame->format,
                           format == AV_PIX_FMT_NONE ? AV_PIX_FMT_RGB0 : format, SWS_BILINEAR);
    if (!sws || !rfbClientH264SetColorspace(sws, frame) ||
        sws_scale(sws, (const uint8_t * const *)frame->data, frame->linesize,
                  0, frame->height, dst, stride) != frame->height)
        return FALSE;

    if (format == AV_PIX_FMT_NONE) {
        rfbH264PackPixels(fmt, dst[0], stride[0], ctx->rw, ctx->rh);
    } else if (rowBytes != stride[0]) {
        for (y = 1; y < ctx->rh; ++y)
            memmove(dst[0] + (size_t)y * rowBytes, dst[0] + (size_t)y * stride[0], rowBytes);
    }
    client->GotBitmap(client, dst[0], ctx->rx, ctx->ry, ctx->rw, ctx->rh);
    return TRUE;
}

static rfbBool
rfbClientH264DecodePacket(rfbClient *client, rfbClientH264Context *ctx)
{
    int ret = avcodec_send_packet(ctx->decoder, ctx->packet);

    if (ret >= 0) {
        while ((ret = avcodec_receive_frame(ctx->decoder, ctx->frame)) >= 0) {
            if (ctx->frame->decode_error_flags || (ctx->frame->flags & AV_FRAME_FLAG_CORRUPT)) {
                av_frame_unref(ctx->frame);
                ret = AVERROR_INVALIDDATA;
                break;
            }
            av_frame_unref(ctx->lastFrame);
            av_frame_move_ref(ctx->lastFrame, ctx->frame);
        }
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
            return TRUE;
    }
    if (ret == AVERROR_INVALIDDATA) {
        av_frame_unref(ctx->lastFrame);
        avcodec_flush_buffers(ctx->decoder);
        if (!ctx->refreshCountdown)
            ctx->refreshCountdown = 1;
        return TRUE;
    }
    rfbClientLogEx(client, "H.264 decoder failed (%d)\n", ret);
    return FALSE;
}

/* Decode every frame in the rectangle but display only the last one. */
static rfbBool
rfbClientH264Decode(rfbClient *client, rfbClientH264Context *ctx, uint8_t *data, int size,
                    int destBpp, rfbBool *updated)
{
    rfbBool ok = TRUE;
    rfbBool stalled = FALSE;

    while (ok && size > 0) {
        int used = av_parser_parse2(ctx->parser, ctx->decoder,
                                    &ctx->packet->data, &ctx->packet->size,
                                    data, size, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
        /* FFmpeg 4.4 can consume zero bytes once after a flush. */
        if (used < 0 || (stalled && !used && !ctx->packet->size)) {
            rfbClientLogEx(client, "H.264 parser failed (%d)\n", used);
            ok = FALSE;
            break;
        }
        stalled = !used && !ctx->packet->size;
        data += used;
        size -= used;

        if (ctx->packet->size > 0) {
            ok = rfbClientH264DecodePacket(client, ctx);
        }
    }

    if (ok) {
        /* Flush the last frame without waiting for the next rectangle. */
        if (av_parser_parse2(ctx->parser, ctx->decoder, &ctx->packet->data, &ctx->packet->size,
                             NULL, 0, AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0) < 0) {
            ok = FALSE;
        } else if (ctx->packet->size > 0) {
            ok = rfbClientH264DecodePacket(client, ctx);
        }
    }

    if (ok && ctx->lastFrame->data[0] != NULL) {
        if (ctx->lastFrame->width >= ctx->rw && ctx->lastFrame->height >= ctx->rh) {
            ok = rfbClientH264BlitFrame(client, ctx, ctx->lastFrame, destBpp);
            if (ok)
                ctx->refreshCountdown = 0;
            *updated = ok;
        }
    }
    av_frame_unref(ctx->lastFrame);

    /* The server need not send periodic keyframes. Retry only after
     * 30 more rectangles without usable output. */
    if (ok && !client->requestedResize && ctx->refreshCountdown > 0) {
        if (--ctx->refreshCountdown == 0) {
            ctx->refreshCountdown = 30;
            ok = SendFramebufferUpdateRequest(client, ctx->rx, ctx->ry, ctx->rw, ctx->rh, FALSE);
        }
    }
    return ok;
}

#endif /* LIBVNCCLIENT_H264_COMMON */

#define HandleH264BPP CONCAT2E(HandleH264, BPP)

static rfbBool
HandleH264BPP(rfbClient *client, int rx, int ry, int rw, int rh, rfbBool *updated)
{
    rfbOpenH264Header header;
    rfbClientH264Context *ctx;
    uint32_t dataBytes, flags;
    uint8_t *data;
    unsigned int refreshCountdown;
    rfbBool ok;

    *updated = FALSE;
    if (!ReadFromRFBServer(client, (char *)&header, sz_rfbOpenH264Header)) {
        return FALSE;
    }
    dataBytes = rfbClientSwap32IfLE(header.length);
    flags = rfbClientSwap32IfLE(header.flags);
    if (dataBytes > RFB_H264_MAX_PAYLOAD) {
        rfbClientLogEx(client, "H.264 payload too large (%u bytes)\n", dataBytes);
        return FALSE;
    }

    /* A refresh can itself reset the decoder before delivering a good frame. */
    ctx = rfbClientH264FindContext(client, rx, ry, rw, rh);
    refreshCountdown = ctx ? ctx->refreshCountdown : 0;
    if (flags & rfbOpenH264FlagResetAllContexts) {
        rfbClientH264ReleaseAllContexts(client);
        ctx = NULL;
    } else if (ctx != NULL && (flags & rfbOpenH264FlagResetContext)) {
        rfbClientH264ReleaseContext(client, ctx);
        ctx = NULL;
    }

    if (dataBytes == 0) {
        return TRUE;
    }

    if (!rw || !rh) {
        while (dataBytes) {
            unsigned int chunk = FFMIN(dataBytes, sizeof(client->buffer));
            if (!ReadFromRFBServer(client, client->buffer, chunk))
                return FALSE;
            dataBytes -= chunk;
        }
        return TRUE;
    }

    if (ctx == NULL) {
        ctx = rfbClientH264CreateContext(client, rx, ry, rw, rh);
        if (ctx == NULL) {
            return FALSE;
        }
        /* A fresh decoder can accept a delta without producing a frame or an error. */
        ctx->refreshCountdown = refreshCountdown ? refreshCountdown : 1;
    }

    if (!rfbClientH264EnsureDecoder(client, ctx)) {
        rfbClientH264ReleaseContext(client, ctx);
        return FALSE;
    }

    data = av_malloc((size_t)dataBytes + AV_INPUT_BUFFER_PADDING_SIZE);
    if (data == NULL) {
        rfbClientLogEx(client, "Failed to allocate H.264 buffer of %u bytes\n", dataBytes);
        return FALSE;
    }

    memset(data + dataBytes, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    ok = ReadFromRFBServer(client, (char *)data, dataBytes) &&
         rfbClientH264Decode(client, ctx, data, (int)dataBytes, BPP, updated);
    av_packet_unref(ctx->packet);
    av_free(data);
    if (!ok) {
        return FALSE;
    }

    rfbClientH264MoveContextToTail(client, ctx);
    return TRUE;
}

#undef HandleH264BPP

#endif /* LIBVNCSERVER_HAVE_LIBAVCODEC */
