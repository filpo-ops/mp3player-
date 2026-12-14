/* Single-instance IPC over a Unix domain socket in $XDG_RUNTIME_DIR/mp3_player.sock */
#ifndef IPC_H
#define IPC_H

#include "common.h"

/* Try to forward CLI paths (or a raise request) to an already-running instance.
 * Returns 1 if a live instance handled the request, 0 if no instance is listening. */
int ipc_forward(int enqueue, int npaths, char *const paths[]);

/* Start listening as the primary instance. Returns 1 on success, 0 on failure. */
int ipc_listen(void);

/* Listening file descriptor for poll(), or -1 when not listening. */
int ipc_fd(void);

/* Poll for a pending client message. Sets *enqueue and *raise when a message arrives.
 * Returns a newly allocated NUL-terminated '\n'-separated list of paths (caller frees),
 * or NULL if no paths (or no message). */
char *ipc_poll(int *enqueue, int *raise);

/* Close and unlink our socket (only if we own it). */
void ipc_close(void);

#endif
