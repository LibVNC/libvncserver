/*
 * Tests that WriteToRFBServer() gives up after readTimeout seconds when the
 * server stops reading, instead of waiting for ever for the socket to become
 * writable again, also while signals interrupt the wait (POSIX only: uses
 * socketpair() and an interval timer).
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <rfb/rfbclient.h>

/* far more than the socket buffers hold */
#define DATA_SIZE (16 * 1024 * 1024)

static void onAlarm(int signal)
{
	(void)signal;
}

static double now(void)
{
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1000000.0;
}

int main(int argc, char** argv)
{
	int sv[2];
	rfbClient* client;
	char* data;
	double start, elapsed;
	rfbBool sent;
	int flags;
	struct sigaction action;
	struct itimerval interval;

	if(socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
		perror("socketpair");
		return 1;
	}

	/* non-blocking like a socket of the default connect with timeout */
	flags = fcntl(sv[0], F_GETFL);
	if(flags < 0 || fcntl(sv[0], F_SETFL, flags | O_NONBLOCK) != 0) {
		perror("fcntl");
		return 1;
	}

	client = rfbGetClient(8, 3, 4);
	if(!client)
		return 1;
	client->sock = sv[0];
	client->readTimeout = 1;

	data = calloc(1, DATA_SIZE);
	if(!data)
		return 1;

	/* signals more often than readTimeout interrupt select() (no SA_RESTART):
	   they must not restart the wait */
	memset(&action, 0, sizeof(action));
	action.sa_handler = onAlarm;
	sigemptyset(&action.sa_mask);
	sigaction(SIGALRM, &action, NULL);
	memset(&interval, 0, sizeof(interval));
	interval.it_interval.tv_usec = 300000;
	interval.it_value.tv_usec = 300000;
	setitimer(ITIMER_REAL, &interval, NULL);

	/* sv[1] is never read */
	start = now();
	sent = WriteToRFBServer(client, data, DATA_SIZE);
	elapsed = now() - start;

	memset(&interval, 0, sizeof(interval));
	setitimer(ITIMER_REAL, &interval, NULL);

	free(data);
	client->sock = RFB_INVALID_SOCKET;
	rfbClientCleanup(client);
	close(sv[0]);
	close(sv[1]);

	if(sent) {
		fprintf(stderr, "FAIL: everything was written to a peer that does not read\n");
		return 1;
	}
	if(elapsed < 0.9 || elapsed > 10) {
		fprintf(stderr, "FAIL: gave up after %.2f s instead of about 1 s\n", elapsed);
		return 1;
	}

	printf("OK: gave up after %.2f s\n", elapsed);
	return 0;
}
