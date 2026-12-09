/* Minimal unistd.h for the goc QuickJS host (declarations only; see
 * stdlib.h). */
#ifndef GOC_INC_UNISTD_H
#define GOC_INC_UNISTD_H
#include <stddef.h>
typedef long ssize_t;
typedef int pid_t;
ssize_t readlink(const char *path, char *buf, size_t size);
#endif
