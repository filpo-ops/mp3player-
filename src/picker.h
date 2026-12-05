/* The desktop's file dialog (kdialog or zenity) run as a child process, polled without blocking */
#ifndef PICKER_H
#define PICKER_H

#include "common.h"

/* Native desktop file dialog run as a child process and polled without blocking,
 * so playback and the window keep running while the dialog is open. With multi
 * set it allows several files, printed one per line. */
enum { PICK_OPEN, PICK_CONVERT, PICK_ADD };
typedef struct {
    pid_t pid;
    int fd, len, multi, purpose;
    char out[65536];
} FilePicker;

void picker_open(FilePicker *pk, int multi, int purpose);
int picker_poll(FilePicker *pk);
void picker_cancel(FilePicker *pk);

#endif
