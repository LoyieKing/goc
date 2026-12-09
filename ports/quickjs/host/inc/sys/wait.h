/* Minimal sys/wait.h: the CLI's process bridge lives in Go (cli/std_os.go);
 * C needs only the Linux option bits qjs:os exports. */
#ifndef GOC_INC_SYS_WAIT_H
#define GOC_INC_SYS_WAIT_H
#define WNOHANG 1
#define WUNTRACED 2
#endif
