/*
 * The buffers of the RRE, CoRRE and Zlib encoders have to fit the rectangle
 * that is sent, also if the size of the whole screen in the client's pixel
 * format does not fit in an int.
 */
#include <rfb/rfb.h>

/* 1 GB at 8 bits per pixel, but 4 GB for a client that uses 32 */
#define SCREEN_SIZE 32768
#define RECT_SIZE 48

typedef rfbBool (*sendRectProc)(rfbClientPtr cl, int x, int y, int w, int h);

static int check(rfbScreenInfoPtr screen, const char *name, sendRectProc sendRect,
                 int w, int h, rfbBool expected)
{
    rfbBool result;
    int failed;
    rfbClientPtr cl = calloc(1, sizeof(rfbClientRec));

    if (!cl)
        return 1;
    cl->screen = cl->scaledScreen = screen;
    cl->host = "test";
    cl->sock = RFB_INVALID_SOCKET;
    cl->closeStarted = TRUE; /* there is no connection to close */
    INIT_MUTEX(cl->closeMutex);
    cl->correMaxWidth = cl->correMaxHeight = RECT_SIZE;
    cl->format = screen->serverFormat;
    cl->format.bitsPerPixel = 32;
    cl->format.depth = 24;
    cl->format.redMax = cl->format.greenMax = cl->format.blueMax = 255;
    cl->format.redShift = 0;
    cl->format.greenShift = 8;
    cl->format.blueShift = 16;
    /* as if an earlier rectangle had left one pixel */
    cl->beforeEncBuf = malloc(4);
    if (!cl->beforeEncBuf)
        return 1;
    cl->beforeEncBufSize = 4;
    memset(cl->beforeEncBuf, 0xff, 4);

    result = rfbSetTranslateFunction(cl) && sendRect(cl, 0, 0, w, h);
    failed = !result != !expected;
    if (expected && (cl->beforeEncBufSize < w * h * 4 || cl->afterEncBufSize < 4))
        failed = 1;
    /* the background is sent even without any lines, it must not be old data */
    if (h == 0 && (cl->ublen < 4 || memcmp(cl->updateBuf + cl->ublen - 4, "\0\0\0", 4)))
        failed = 1;
    if (failed)
        fprintf(stderr, "%s %dx%d: returned %d, buffer sizes %d and %d\n", name,
                w, h, result, cl->beforeEncBufSize, cl->afterEncBufSize);

#ifdef LIBVNCSERVER_HAVE_LIBZ
    if (cl->compStreamInited)
        deflateEnd(&cl->compStream);
#endif
    rfbResetStats(cl);
    TINI_MUTEX(cl->closeMutex);
    free(cl->beforeEncBuf);
    free(cl->afterEncBuf);
    free(cl->translateLookupTable);
    free(cl);
    return failed;
}

int main(int argc, char **argv)
{
    int failed = 0;
    rfbScreenInfoPtr screen = rfbGetScreen(&argc, argv, SCREEN_SIZE, SCREEN_SIZE, 8, 3, 1);

    if (!screen)
        return 1;
    /* only the lines of the small rectangles are ever read */
    screen->frameBuffer = calloc(RECT_SIZE, screen->paddedWidthInBytes);
    if (!screen->frameBuffer)
        return 1;

    failed += check(screen, "rre", rfbSendRectEncodingRRE, RECT_SIZE, RECT_SIZE, TRUE);
    failed += check(screen, "rre", rfbSendRectEncodingRRE, RECT_SIZE, 0, TRUE);
    failed += check(screen, "corre", rfbSendRectEncodingCoRRE, RECT_SIZE, RECT_SIZE, TRUE);
    failed += check(screen, "corre", rfbSendRectEncodingCoRRE, RECT_SIZE, 0, TRUE);
#ifdef LIBVNCSERVER_HAVE_LIBZ
    failed += check(screen, "zlib", rfbSendRectEncodingZlib, RECT_SIZE, RECT_SIZE, TRUE);
#endif
    /* too large, has to be refused before the framebuffer is read */
    failed += check(screen, "rre", rfbSendRectEncodingRRE, SCREEN_SIZE, SCREEN_SIZE, FALSE);

    free(screen->frameBuffer);
    rfbScreenCleanup(screen);
    return failed != 0;
}
