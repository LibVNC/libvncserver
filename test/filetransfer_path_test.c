/* A client supplied path must not escape ftproot through a ".." component. */
#include <stdio.h>
#include <string.h>
#include <limits.h>
#include "tightvnc-filetransfer/rfbtightproto.h"
#include "tightvnc-filetransfer/handlefiletransferrequest.h"

static int failures;

static void check(const char *request, int wantRejected)
{
    char path[PATH_MAX];
    char *result;

    memset(path, 0, sizeof(path));
    strcpy(path, request);
    result = ConvertPath(path);

    if (wantRejected && result != NULL) {
        fprintf(stderr, "ConvertPath(\"%s\") left ftproot: %s\n", request, result);
        failures++;
    } else if (!wantRejected && result == NULL) {
        fprintf(stderr, "ConvertPath(\"%s\") was rejected\n", request);
        failures++;
    }
}

int main(void)
{
    char root[] = ".";

    if (!SetFtpRoot(root)) {
        fprintf(stderr, "could not set ftproot\n");
        return 1;
    }

    check("/notes.txt", 0);
    check("/sub/notes.txt", 0);
    check("/my..notes.txt", 0);
    check("/..notes", 0);
    check("/.", 0);
    check("/..", 1);
    check("/../../../../etc/passwd", 1);
    check("/sub/../../etc/passwd", 1);
    check("/..\\..\\windows\\win.ini", 1);
    check("/sub/..", 1);

    return failures ? 1 : 0;
}
