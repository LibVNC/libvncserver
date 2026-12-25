/* An oversized ServerCutText must not hide or corrupt the next message. */
#include <rfb/rfbclient.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef LIBVNCSERVER_HAVE_LIBZ
#include <zlib.h>
#endif

#define LIMIT (1 << 20)

static const unsigned char followup[] = {rfbServerCutText, 0, 0, 0, 0, 0, 0, 2, 'o', 'k'};
static unsigned char input[sz_rfbServerCutTextMsg + LIMIT + 1 + sizeof(followup)];
static unsigned int offset, available;
static int received, receivedUTF8;
static int gotFollowup;

static int readInput(rfbClient *client, char *buf, unsigned int len)
{
    if (len > available - offset)
        len = available - offset;
    memcpy(buf, input + offset, len);
    offset += len;
    return len;
}

static void gotText(rfbClient *client, const char *text, int len)
{
    received = len;
    gotFollowup = len == 2 && !memcmp(text, "ok", 2);
}

static void gotUTF8(rfbClient *client, const char *text, int len)
{
    receivedUTF8 = len;
}

static void prepareMessage(rfbClient *client, uint32_t length)
{
    rfbServerCutTextMsg header = {rfbServerCutText, 0, 0, 0};
    header.length = rfbClientSwap32IfLE(length);
    memcpy(input, &header, sz_rfbServerCutTextMsg);
    available = sz_rfbServerCutTextMsg;
    offset = 0;
    received = receivedUTF8 = -1;
    gotFollowup = 0;
}

static int checkMessages(rfbClient *client, int length, int expected)
{
    prepareMessage(client, (uint32_t)length);
    available += abs(length);
    memcpy(input + available, followup, sizeof(followup));
    available += sizeof(followup);

    if (!HandleRFBServerMessage(client) ||
        received != (length < 0 ? -1 : expected) ||
        receivedUTF8 != (length < 0 ? expected : -1)) {
        fprintf(stderr, "Unexpected ServerCutText result for length %d\n", length);
        return 0;
    }
    if (!HandleRFBServerMessage(client) || !gotFollowup) {
        fprintf(stderr, "Lost message after ServerCutText of length %d\n", length);
        return 0;
    }
    return 1;
}

static int checkTruncated(rfbClient *client, uint32_t length, unsigned int bytes)
{
    prepareMessage(client, length);
    available += bytes;
    if (HandleRFBServerMessage(client) || received != -1 || receivedUTF8 != -1) {
        fprintf(stderr, "Accepted truncated ServerCutText of length %u\n", (unsigned int)length);
        return 0;
    }
    return 1;
}

#ifdef LIBVNCSERVER_HAVE_LIBZ
static int checkCompressed(rfbClient *client, uint32_t size, int expected)
{
    static unsigned char plain[4 + LIMIT + 1];
    unsigned char *payload = input + sz_rfbServerCutTextMsg;
    uint32_t flags = rfbClientSwap32IfLE(rfbExtendedClipboard_Provide | rfbExtendedClipboard_Text);
    uint32_t length = rfbClientSwap32IfLE(size);
    uLongf compressed = LIMIT - 4;

    memcpy(plain, &length, 4);
    memset(plain + 4, 'a', size - 1);
    plain[4 + size - 1] = 0;
    memcpy(payload, &flags, 4);
    if (compress(payload + 4, &compressed, plain, 4 + size) != Z_OK)
        return 0;
    return checkMessages(client, -(int)(compressed + 4), expected);
}
#endif

int main(void)
{
    static const rfbSocketOps ops = {NULL, readInput, NULL, NULL, NULL};
    rfbClient *client = rfbGetClient(8, 3, 4);
    int result = 1;

    if (!client)
        return 1;
    rfbClientSetSocketOps(client, &ops);
    client->GotXCutText = gotText;
    client->GotXCutTextUTF8 = gotUTF8;

    memset(input + sz_rfbServerCutTextMsg, 'a', LIMIT + 1);
    if (!checkMessages(client, LIMIT, LIMIT) ||
        !checkMessages(client, LIMIT + 1, -1) ||
        !checkTruncated(client, LIMIT + 1, LIMIT))
        goto done;

#ifdef LIBVNCSERVER_HAVE_LIBZ
    if (!checkMessages(client, -(LIMIT + 1), -1) ||
        !checkTruncated(client, 0x80000000U, 0) ||
        !checkCompressed(client, LIMIT, LIMIT) ||
        !checkCompressed(client, LIMIT + 1, -1))
        goto done;
#endif

#ifndef LIBVNCSERVER_HAVE_LIBZ
    /* Without Extended Clipboard the length is an unsigned 32-bit value. */
    if (!checkTruncated(client, 0xfffffffcU, 4))
        goto done;
#endif

    result = 0;
done:
    rfbClientCleanup(client);
    return result;
}
