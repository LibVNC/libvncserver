#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <rfb/rfb.h>
#include <rfb/rfbclient.h>
#include <rfb/rfbregion.h>
#include "private.h"

#define WIDTH 321
#define HEIGHT 241
#define HEADER (sz_rfbFramebufferUpdateMsg + sz_rfbFramebufferUpdateRectHeader + sz_rfbOpenH264Header)
#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s failed\n", __LINE__, #expr); exit(1); \
} } while (0)

static unsigned char wire[WIDTH * HEIGHT * 4 + HEADER];
static int length, offset;
static rfbBool offered;
static int updates, refreshes;

static int capture(rfbClientPtr cl, const char *buf, int n)
{
    (void)cl;
    CHECK(n >= 0 && (size_t)n <= sizeof(wire) - length);
    memcpy(wire + length, buf, n);
    length += n;
    return n;
}

static int receive(rfbClient *client, char *buf, unsigned int n)
{
    (void)client;
    CHECK(offset < length);
    if (n > (unsigned int)(length - offset))
        n = length - offset;
    memcpy(buf, wire + offset, n);
    offset += n;
    return n;
}

static int readEncodings(rfbClientPtr cl, char *buf, int n)
{
    (void)cl;
    return receive(NULL, buf, n);
}

static void setEncodings(rfbClientPtr cl, const unsigned char *msg, int size)
{
    offset = 0;
    length = size;
    memcpy(wire, msg, size);
    rfbProcessClientMessage(cl);
    CHECK(offset == length);
}

static rfbBool sent(rfbClient *client, const char *buf, unsigned int n)
{
    unsigned int i;
    uint32_t encoding;
    if (buf[0] == rfbFramebufferUpdateRequest && !buf[1]) {
        rfbFramebufferUpdateRequestMsg req;
        CHECK(n == sizeof(req));
        memcpy(&req, buf, n);
        CHECK(!req.x && !req.y && rfbClientSwap16IfLE(req.w) == client->width &&
              rfbClientSwap16IfLE(req.h) == client->height);
        refreshes++;
    }
    if (buf[0] == rfbSetEncodings) {
        offered = FALSE;
        for (i = sz_rfbSetEncodingsMsg; i + 4 <= n; i += 4) {
            memcpy(&encoding, buf + i, 4);
            if (rfbClientSwap32IfLE(encoding) == rfbEncodingOpenH264)
                offered = TRUE;
        }
    }
    return TRUE;
}

static void closeTransport(rfbClient *client) { (void)client; }
static const rfbSocketOps ops = { NULL, receive, sent, closeTransport, NULL };

static void updated(rfbClient *client, int x, int y, int w, int h)
{
    CHECK(x == 0 && y == 0 && w == client->width && h == client->height);
    updates++;
}

/* Use libx264 because libopenh264 may omit color metadata. */
static void testBT709(rfbClient *client)
{
    const AVCodec *codec = avcodec_find_encoder_by_name("libx264");
    AVCodecContext *enc;
    AVFrame *frame;
    AVPacket *pkt;
    rfbOpenH264Header hdr;
    int i;

    if (!codec)
        return;
    enc = avcodec_alloc_context3(codec);
    frame = av_frame_alloc();
    pkt = av_packet_alloc();
    CHECK(enc && frame && pkt);
    frame->width = enc->width = WIDTH + 1;
    frame->height = enc->height = HEIGHT + 1;
    frame->format = enc->pix_fmt = AV_PIX_FMT_YUV420P;
    enc->time_base = av_make_q(1, 30);
    enc->max_b_frames = 0;
    enc->colorspace = AVCOL_SPC_BT709;
    enc->color_range = AVCOL_RANGE_MPEG;
    CHECK(avcodec_open2(enc, codec, NULL) == 0 && av_frame_get_buffer(frame, 32) == 0);
    for (i = 0; i < 3; ++i)
        memset(frame->data[i], i == 0 ? 63 : i == 1 ? 102 : 240,
               frame->linesize[i] * (frame->height >> !!i));
    frame->pts = 0;
    CHECK(avcodec_send_frame(enc, frame) == 0 && avcodec_send_frame(enc, NULL) == 0);
    CHECK(avcodec_receive_packet(enc, pkt) == 0);
    offset = 0;
    length = HEADER;
    hdr.length = rfbClientSwap32IfLE((uint32_t)pkt->size);
    hdr.flags = rfbClientSwap32IfLE(rfbOpenH264FlagResetContext);
    memcpy(wire + HEADER - sz_rfbOpenH264Header, &hdr, sizeof(hdr));
    capture(NULL, (const char *)pkt->data, pkt->size);
    i = updates;
    CHECK(HandleRFBServerMessage(client) && updates == i + 1);
    CHECK(client->frameBuffer[0] > 248 && client->frameBuffer[1] < 8 && client->frameBuffer[2] < 8);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&enc);
}

static void testSequence(rfbClientPtr cl, rfbClient *client)
{
    rfbOpenH264Header hdr;
    int idr, delta, first = length, before = updates, requests = refreshes;

    /* Keep the parameter sets from the blue IDR, then encode a white delta. */
    for (idr = HEADER; idr < first - 4; ++idr)
        if (!wire[idr] && !wire[idr+1] && wire[idr+2] == 1 && (wire[idr+3] & 31) == 5)
            break;
    CHECK(idr < first - 4);
    memset(cl->screen->frameBuffer, 255, WIDTH * HEIGHT * 4);
    CHECK(rfbSendRectEncodingH264(cl, 0, 0, WIDTH, HEIGHT));
    delta = first + HEADER - sz_rfbFramebufferUpdateMsg;
    CHECK(length > delta);
    memmove(wire + first, wire + delta, length - delta);
    length -= delta - first;
    hdr.length = rfbClientSwap32IfLE((uint32_t)(length - HEADER));
    hdr.flags = rfbClientSwap32IfLE(rfbOpenH264FlagResetContext);
    memcpy(wire + HEADER - sizeof(hdr), &hdr, sizeof(hdr));
    offset = 0;
    CHECK(HandleRFBServerMessage(client) && updates == before + 1);
    CHECK(client->frameBuffer[0] > 240 && client->frameBuffer[1] > 240);

    /* Without the IDR, FFmpeg can consume the delta but produce no output. */
    memmove(wire + idr, wire + first, length - first);
    length -= first - idr;
    hdr.length = rfbClientSwap32IfLE((uint32_t)(length - HEADER));
    memcpy(wire + HEADER - sizeof(hdr), &hdr, sizeof(hdr));
    offset = 0;
    CHECK(HandleRFBServerMessage(client) && updates == before + 1 && refreshes == requests + 1);
}

static void roundTrip(rfbClientPtr cl, int bytes, rfbBool custom)
{
    rfbClient *client = rfbGetClient(bytes == 2 ? 5 : 8, 3, bytes);
    rfbPixelFormat *fmt;
    rfbFramebufferUpdateRectHeader rect;
    rfbOpenH264Header hdr;
    int channel, i;
    int width = cl->screen->width, height = cl->screen->height;
    int srcBytes = cl->screen->serverFormat.bitsPerPixel / 8;
    uint32_t pixel;

    CHECK(client);
    fmt = &client->format;
    if (custom) {
        fmt->bigEndian = TRUE;
        fmt->depth = 12;
        fmt->redMax = fmt->greenMax = fmt->blueMax = 15;
        fmt->redShift = 8;
        fmt->greenShift = 4;
        fmt->blueShift = 0;
    }
    rfbClientSetSocketOps(client, &ops);
    client->sock = 0;
    memset(&client->supportedMessages, 255, sizeof(client->supportedMessages));
    client->appData.encodingsString = "h264 raw";
    CHECK(SetFormatAndEncodings(client));
    CHECK(!!offered == (bytes != 3));
    if (bytes == 3) {
        rfbClientCleanup(client);
        return;
    }
    client->GotFrameBufferUpdate = updated;
    updates = refreshes = 0;
    client->width = width;
    client->height = height;
    rfbClientSetUpdateRect(client, NULL);
    client->frameBuffer = calloc(width * height, bytes);
    CHECK(client->frameBuffer);
    cl->h264ForceKeyframe = TRUE;
    for (channel = 0; channel < 3; channel++) {
        for (i = 0; i < width * height; i++) {
            char *p = cl->screen->frameBuffer + srcBytes * i;
            memset(p, 0, srcBytes);
            p[channel] = (char)255;
        }
        offset = 0;
        length = sz_rfbFramebufferUpdateMsg;
        wire[3] = 1;
        CHECK(rfbSendRectEncodingH264(cl, 0, 0, width, height));
        CHECK(length > HEADER);
        memcpy(&rect, wire + sz_rfbFramebufferUpdateMsg, sizeof(rect));
        memcpy(&hdr, wire + HEADER - sz_rfbOpenH264Header, sizeof(hdr));
        CHECK(rfbClientSwap32IfLE(rect.encoding) == 50);
        CHECK(rfbClientSwap16IfLE(rect.r.w) == width && rfbClientSwap16IfLE(rect.r.h) == height);
        CHECK(rfbClientSwap32IfLE(hdr.length) == (uint32_t)(length - HEADER));
        CHECK(!!(rfbClientSwap32IfLE(hdr.flags) & rfbOpenH264FlagResetAllContexts) == (channel == 0));
        if (!channel) {
            /* The first byte after the SPS NAL header is profile_idc. */
            for (i = HEADER; i < length - 4; i++)
                if (!wire[i] && !wire[i+1] && wire[i+2] == 1 && (wire[i+3] & 31) == 7)
                    break;
            CHECK(i < length - 4 && wire[i+4] == 66);
        }
        CHECK(HandleRFBServerMessage(client));
        CHECK(offset == length && client->h264ContextCount == 1);
        for (i = 0; i < width * height; i += width * height - 1) {
            int j, shifts[3], maxima[3];
            pixel = 0;
            for (j = 0; j < bytes; j++)
                pixel = (pixel << 8) | client->frameBuffer[i * bytes + (fmt->bigEndian ? j : bytes - 1 - j)];
            shifts[0] = fmt->redShift;
            shifts[1] = fmt->greenShift;
            shifts[2] = fmt->blueShift;
            maxima[0] = fmt->redMax;
            maxima[1] = fmt->greenMax;
            maxima[2] = fmt->blueMax;
            for (j = 0; j < 3; j++) {
                int value = (pixel >> shifts[j]) & maxima[j];
                int expected = j == channel ? maxima[j] : 0;
                /* OpenH264 can lose chroma at the padded bottom-right edge. */
                int tolerance = i ? (maxima[j] + 7) / 8 : maxima[j] / 30;
                CHECK(abs(value - expected) <= tolerance);
            }
        }
    }
    CHECK(updates == 3);
    offset = 0;
    length = HEADER;
    hdr.length = 0;
    hdr.flags = rfbClientSwap32IfLE(rfbOpenH264FlagResetContext);
    memcpy(wire + HEADER - sz_rfbOpenH264Header, &hdr, sizeof(hdr));
    CHECK(HandleRFBServerMessage(client) && client->h264ContextCount == 0);
    CHECK(updates == 3 && refreshes == 0);
    if (bytes == 4) {
        /* Replay an undecodable delta to check refresh throttling, even
         * when the response resets the decoder but fails to recover. */
        length = sz_rfbFramebufferUpdateMsg;
        CHECK(rfbSendRectEncodingH264(cl, 0, 0, width, height));
        for (i = 0; i <= 30; ++i) {
            offset = 0;
            wire[HEADER - 1] = i == 1 ? rfbOpenH264FlagResetAllContexts : 0;
            CHECK(HandleRFBServerMessage(client) && updates == 3);
            CHECK(refreshes == (i < 30 ? 1 : 2));
        }
        cl->h264ForceKeyframe = TRUE;
        length = sz_rfbFramebufferUpdateMsg;
        offset = 0;
        CHECK(rfbSendRectEncodingH264(cl, 0, 0, width, height));
        memset(wire + HEADER - 4, 0, 4); /* Recover on IDR alone, without reset flags. */
        CHECK(HandleRFBServerMessage(client) && updates == 4);
        testSequence(cl, client);
        testBT709(client);

        /* Drain zero-area payloads after applying resets, without decoding. */
        offset = 0;
        rect.r.w = 0;
        memcpy(wire + sz_rfbFramebufferUpdateMsg, &rect, sizeof(rect));
        wire[HEADER - 1] = rfbOpenH264FlagResetAllContexts;
        i = updates;
        CHECK(HandleRFBServerMessage(client) && !client->h264ContextCount);
        CHECK(offset == length && !client->buffered && updates == i && refreshes == 3);

        /* 144x112 fits the 128x128 budget until the stride is aligned. */
        length = sz_rfbFramebufferUpdateMsg;
        CHECK(rfbSendRectEncodingH264(cl, 0, 0, 144, 112));
        client->width = client->height = 100;
        rect.r.w = rect.r.h = rfbClientSwap16IfLE(100);
        memcpy(wire + sz_rfbFramebufferUpdateMsg, &rect, sizeof(rect));
        offset = 0;
        CHECK(HandleRFBServerMessage(client) && updates == i && refreshes == 4);

        /* A padded small frame fits a 5x7 rectangle, not the whole desktop. */
        offset = 0;
        length = sz_rfbFramebufferUpdateMsg;
        CHECK(rfbSendRectEncodingH264(cl, 0, 0, 5, 7));
        client->width = 5;
        client->height = 7;
        CHECK(HandleRFBServerMessage(client) && updates == i + 1);
        client->width = width;
        client->height = height;
        offset = 0;
        rect.r.w = rfbClientSwap16IfLE(width);
        rect.r.h = rfbClientSwap16IfLE(height);
        memcpy(wire + sz_rfbFramebufferUpdateMsg, &rect, sizeof(rect));
        CHECK(HandleRFBServerMessage(client) && updates == i + 1);

        offset = 0;
        length = HEADER;
        hdr.length = rfbClientSwap32IfLE(64 * 1024 * 1024 + 1);
        hdr.flags = 0;
        memcpy(wire + HEADER - sz_rfbOpenH264Header, &hdr, sizeof(hdr));
        CHECK(!HandleRFBServerMessage(client));
    }
    free(client->frameBuffer);
    rfbClientCleanup(client);
}

/* Some distributions register libopenh264 but ship a stub encoder. */
static rfbBool encoderAvailable(void)
{
    const AVCodec *codec;
    AVCodecContext *ctx;
    int ret;

    if (avcodec_find_encoder_by_name("libx264"))
        return TRUE;
    codec = avcodec_find_encoder_by_name("libopenh264");
    if (!codec)
        return FALSE;
    ctx = avcodec_alloc_context3(codec);
    CHECK(ctx);
    ctx->width = WIDTH + 1;
    ctx->height = HEIGHT + 1;
    ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx->time_base = av_make_q(1, 30);
    ctx->slices = 1;
    ret = avcodec_open2(ctx, codec, NULL);
    avcodec_free_context(&ctx);
    if (ret == AVERROR_UNKNOWN || ret == AVERROR_EXTERNAL)
        return FALSE;
    CHECK(ret >= 0);
    return TRUE;
}

int main(int argc, char **argv)
{
    rfbClientPtr cl;
    rfbScreenInfoPtr screen, packed;
    AVCodecParserContext *parser;
    int bytes, logLevel = av_log_get_level();
    const unsigned char encodings[] = {
        rfbSetEncodings, 0, 0, 2, 0, 0, 0, rfbEncodingOpenH264,
        0, 0, 0, rfbEncodingHextile
    };
    const unsigned char empty[] = { rfbSetEncodings, 0, 0, 0 };
    const unsigned char copyOnly[] = { rfbSetEncodings, 0, 0, 1, 0, 0, 0, rfbEncodingCopyRect };
    rfbFramebufferUpdateRectHeader rect;

    if (!encoderAvailable() || !avcodec_find_decoder(AV_CODEC_ID_H264))
        return 77;
    parser = av_parser_init(AV_CODEC_ID_H264);
    if (!parser)
        return 77;
    av_parser_close(parser);
    screen = rfbGetScreen(&argc, argv, WIDTH, HEIGHT, 8, 3, 4);
    CHECK(screen && rfbH264EncoderAvailable(screen));
    screen->frameBuffer = calloc(WIDTH * HEIGHT, 4);
    cl = calloc(1, sizeof(*cl));
    CHECK(screen->frameBuffer && cl);
    cl->screen = cl->scaledScreen = screen;
    cl->format = screen->serverFormat;
    cl->writeToSocket = capture;
    cl->translateFn = rfbTranslateNone;
    INIT_MUTEX(cl->updateMutex);
    INIT_MUTEX(cl->outputMutex);
    INIT_MUTEX(cl->sendMutex);
    /* Even dimensions exercise packed input without YUV edge padding. */
    packed = rfbGetScreen(&argc, argv, WIDTH - 1, HEIGHT - 1, 8, 3, 3);
    CHECK(packed);
    packed->frameBuffer = calloc(packed->width * packed->height, 3);
    CHECK(packed->frameBuffer);
    cl->screen = cl->scaledScreen = packed;
    roundTrip(cl, 2, FALSE);
    cl->screen = cl->scaledScreen = screen;
    free(packed->frameBuffer);
    rfbScreenCleanup(packed);

    for (bytes = 1; bytes <= 4; bytes++)
        roundTrip(cl, bytes, FALSE);
    roundTrip(cl, 2, TRUE);
    rfbClientH264ReleaseEncoder(cl);

    cl->host = "test";
    cl->state = RFB_NORMAL;
    cl->readFromSocket = readEncodings;

    screen->serverFormat.trueColour = FALSE;
    setEncodings(cl, encodings, sizeof(encodings));
    CHECK(cl->preferredEncoding == rfbEncodingHextile);

    screen->serverFormat.trueColour = TRUE;
    screen->width = 8192;
    screen->height = 4609;
    setEncodings(cl, encodings, sizeof(encodings));
    CHECK(cl->preferredEncoding == rfbEncodingHextile);
    screen->width = WIDTH;
    screen->height = HEIGHT;
    setEncodings(cl, encodings, sizeof(encodings));
    CHECK(cl->preferredEncoding == rfbEncodingOpenH264);
    cl->enableCursorShapeUpdates = TRUE;
    cl->requestedRegion = sraRgnCreateRect(0, 0, WIDTH, HEIGHT);
    cl->modifiedRegion = sraRgnCreateRgn(cl->requestedRegion);
    cl->copyRegion = sraRgnCreate();
    screen->progressiveSliceHeight = 32;
    length = 0;
    CHECK(rfbSendFramebufferUpdate(cl, cl->modifiedRegion));
    CHECK(length > HEADER && sraRgnEmpty(cl->modifiedRegion));

    /* Cursor-only damage must use the same full-screen encoder. */
    screen->progressiveSliceHeight = 0;
    cl->enableCursorShapeUpdates = FALSE;
    screen->cursorX = 80;
    screen->cursorY = 60;
    sraRgnDestroy(cl->requestedRegion);
    cl->requestedRegion = sraRgnCreateRect(0, 0, WIDTH, HEIGHT);
    length = 0;
    CHECK(rfbSendFramebufferUpdate(cl, cl->modifiedRegion));
    CHECK(length > HEADER && cl->h264ContextCount == 1);
    memcpy(&rect, wire + sz_rfbFramebufferUpdateMsg, sizeof(rect));
    CHECK(Swap32IfLE(rect.encoding) == rfbEncodingOpenH264);
    CHECK(Swap16IfLE(rect.r.w) == WIDTH && Swap16IfLE(rect.r.h) == HEIGHT);

    /* A format change after negotiation can make H.264 unavailable. */
    cl->enableCursorShapeUpdates = TRUE;
    screen->serverFormat.trueColour = FALSE;
    sraRgnDestroy(cl->modifiedRegion);
    cl->modifiedRegion = sraRgnCreateRect(20, 20, 30, 30);
    sraRgnOr(cl->requestedRegion, cl->modifiedRegion);
    length = 0;
    CHECK(rfbSendFramebufferUpdate(cl, cl->modifiedRegion));
    CHECK(cl->preferredEncoding == rfbEncodingOpenH264);
    CHECK(length == sz_rfbFramebufferUpdateMsg + sz_rfbFramebufferUpdateRectHeader + 10 * 10 * 4);
    CHECK(wire[2] == 0 && wire[3] == 1);
    memcpy(&rect, wire + sz_rfbFramebufferUpdateMsg, sizeof(rect));
    CHECK(Swap32IfLE(rect.encoding) == rfbEncodingRaw);
    CHECK(Swap16IfLE(rect.r.x) == 20 && Swap16IfLE(rect.r.y) == 20);
    CHECK(Swap16IfLE(rect.r.w) == 10 && Swap16IfLE(rect.r.h) == 10);

    screen->serverFormat.trueColour = TRUE;
    sraRgnDestroy(cl->modifiedRegion);
    cl->modifiedRegion = sraRgnCreateRect(20, 20, 30, 30);
    sraRgnOr(cl->requestedRegion, cl->modifiedRegion);
    length = 0;
    CHECK(rfbSendFramebufferUpdate(cl, cl->modifiedRegion) && length > HEADER);
    memcpy(&rect, wire + sz_rfbFramebufferUpdateMsg, sizeof(rect));
    CHECK(Swap32IfLE(rect.encoding) == rfbEncodingOpenH264);

    /* A new list without a pixel encoding withdraws H.264 support. */
    setEncodings(cl, empty, sizeof(empty));
    CHECK(cl->preferredEncoding == rfbEncodingRaw);
    setEncodings(cl, encodings, sizeof(encodings));
    CHECK(cl->preferredEncoding == rfbEncodingOpenH264);
    setEncodings(cl, copyOnly, sizeof(copyOnly));
    CHECK(cl->preferredEncoding == rfbEncodingRaw && cl->useCopyRect);

    sraRgnDestroy(cl->requestedRegion);
    sraRgnDestroy(cl->modifiedRegion);
    sraRgnDestroy(cl->copyRegion);
    rfbClientH264ReleaseEncoder(cl);
    CHECK(av_log_get_level() == logLevel);
    TINI_MUTEX(cl->sendMutex);
    TINI_MUTEX(cl->outputMutex);
    TINI_MUTEX(cl->updateMutex);
    rfbResetStats(cl);
    free(cl);
    free(screen->frameBuffer);
    rfbScreenCleanup(screen);
    return 0;
}
