/*
 * Tests libvncclient with a scripted transport (rfbSocketOps):
 *
 * - ReadFromRFBServer() has to wait for the transport when a message arrives
 *   in several parts, also when the first part is in the client's buffer
 *   already
 * - rfbClientCleanup() has to call the close callback while the client data
 *   is still there
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <rfb/rfbclient.h>

#define MESSAGE_SIZE 64
#define FIRST_PART_SIZE 20
/* the rest of the message arrives after this many waits */
#define WAITS_UNTIL_REST 3

typedef struct {
	char message[MESSAGE_SIZE];
	unsigned int sent;
	int waits;
} Transport;

static int transportTag;
static rfbBool clientDataSeenOnClose = FALSE;

static rfbSocket transport_connect(rfbClient* client, const char* hostname, int port)
{
	return RFB_INVALID_SOCKET;
}

static int transport_recv(rfbClient* client, char* buf, unsigned int len)
{
	Transport* t = rfbClientGetClientData(client, &transportTag);
	unsigned int available = t->waits >= WAITS_UNTIL_REST ? MESSAGE_SIZE : FIRST_PART_SIZE;
	unsigned int n = available - t->sent;

	if(n == 0) {
		errno = EAGAIN;
		return -1;
	}
	if(n > len)
		n = len;
	memcpy(buf, t->message + t->sent, n);
	t->sent += n;
	return n;
}

static rfbBool transport_send(rfbClient* client, const char* buf, unsigned int len)
{
	return TRUE;
}

static void transport_close(rfbClient* client)
{
	if(rfbClientGetClientData(client, &transportTag))
		clientDataSeenOnClose = TRUE;
}

static int transport_wait(rfbClient* client, unsigned int usecs)
{
	Transport* t = rfbClientGetClientData(client, &transportTag);
	t->waits++;
	return t->waits >= WAITS_UNTIL_REST ? 1 : 0;
}

static const rfbSocketOps transportOps = {
	transport_connect,
	transport_recv,
	transport_send,
	transport_close,
	transport_wait
};

int main(int argc, char** argv)
{
	rfbClient* client = rfbGetClient(8,3,4);
	Transport* t = calloc(1, sizeof(Transport));
	char out[MESSAGE_SIZE];
	unsigned int i;
	int ret = 0;

	if(!client || !t)
		return 1;

	for(i = 0; i < MESSAGE_SIZE; i++)
		t->message[i] = (char)i;

	rfbClientSetClientData(client, &transportTag, t);
	rfbClientSetSocketOps(client, &transportOps);
	/* anything valid: the transport does not use it */
	client->sock = 0;
	/* 10 retries, which is more than the transport needs */
	client->readTimeout = 1;

	memset(out, 0, sizeof(out));
	if(!ReadFromRFBServer(client, out, MESSAGE_SIZE)) {
		fprintf(stderr, "reading a message in two parts failed after %d waits\n", t->waits);
		ret = 1;
	} else if(memcmp(out, t->message, MESSAGE_SIZE)) {
		fprintf(stderr, "message in two parts was not read correctly\n");
		ret = 1;
	}

	if(t->waits != WAITS_UNTIL_REST) {
		fprintf(stderr, "waited %d times for the transport (should be %d)\n", t->waits, WAITS_UNTIL_REST);
		ret = 1;
	}

	rfbClientCleanup(client);

	if(!clientDataSeenOnClose) {
		fprintf(stderr, "close callback was not called with the client data in place\n");
		ret = 1;
	}

	free(t);

	return ret;
}
