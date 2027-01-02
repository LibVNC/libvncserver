#include <errno.h>
#include <rfb/rfb.h>

/* rfbWriteExact() on a closed socket must fail with EBADF and release the
   client's output mutex, otherwise rfbClientConnectionGone() blocks forever. */
static int check_write_exact_unlocks(void)
{
	struct _rfbClientRec cl;
	int r, err, ok = 0;

	memset(&cl, 0, sizeof(cl));
	cl.sock = RFB_INVALID_SOCKET;
	INIT_MUTEX(cl.outputMutex);

	errno = 0;
	r = rfbWriteExact(&cl, "x", 1);
	err = errno;
	if(r != -1 || err != EBADF) {
		fprintf(stderr, "rfbWriteExact returned %d/errno %d (should be -1/EBADF)\n", r, err);
		ok = 1;
	}
#ifdef LIBVNCSERVER_HAVE_LIBPTHREAD
	if(pthread_mutex_trylock(&cl.outputMutex) != 0) {
		fprintf(stderr, "outputMutex still held after failed rfbWriteExact\n");
		ok = 1;
	} else
		pthread_mutex_unlock(&cl.outputMutex);
#endif
	TINI_MUTEX(cl.outputMutex);
	return ok;
}

int main(int argc,char** argv)
{
	int fake_argc=6;
	char* fake_argv[6]={
		"dummy_program","-alwaysshared","-httpport","3002","-nothing","-dontdisconnect"
	};
	rfbScreenInfoPtr screen;
	rfbBool ret=0;

	ret = check_write_exact_unlocks();

	screen = rfbGetScreen(&fake_argc,fake_argv,1024,768,8,3,1);
	if(!screen)
          return ret;

#define CHECK(a,b) if(screen->a!=b) { fprintf(stderr,#a " is %d (should be " #b ")\n",screen->a); ret=1; }
	CHECK(width,1024);
	CHECK(height,768);
	CHECK(alwaysShared,TRUE);
	CHECK(httpPort,3002);
	CHECK(dontDisconnect,TRUE);
	if(fake_argc!=2) {
		fprintf(stderr,"fake_argc is %d (should be 2)\n",fake_argc);
		ret=1;
	}
	if(strcmp(fake_argv[1],"-nothing")) {
		fprintf(stderr,"fake_argv[1] is %s (should be -nothing)\n",fake_argv[1]);
		ret=1;
	}
	return ret;
}

