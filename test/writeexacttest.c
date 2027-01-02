/*
 * rfbWriteExact() on a client whose socket is already closed has to fail
 * with EBADF and release the client's output mutex, so that
 * rfbClientConnectionGone() does not block on it forever.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <rfb/rfb.h>

#if defined(LIBVNCSERVER_HAVE_LIBPTHREAD) || defined(LIBVNCSERVER_HAVE_WIN32THREADS)
int main(void)
{
	struct _rfbClientRec cl;
	int ret, err;

	memset(&cl, 0, sizeof(cl));
	cl.sock = RFB_INVALID_SOCKET;
	INIT_MUTEX(cl.outputMutex);

	errno = 0;
	ret = rfbWriteExact(&cl, "x", 1);
	err = errno;

	if(ret != -1 || err != EBADF) {
		fprintf(stderr, "expected -1/EBADF, got %d/%d\n", ret, err);
		return 1;
	}
#ifdef LIBVNCSERVER_HAVE_LIBPTHREAD
	if(pthread_mutex_trylock(&cl.outputMutex) != 0) {
		fprintf(stderr, "outputMutex still held after failed write\n");
		return 1;
	}
	pthread_mutex_unlock(&cl.outputMutex);
#endif
	TINI_MUTEX(cl.outputMutex);
	return 0;
}
#else
int main(void)
{
	return 77;
}
#endif
