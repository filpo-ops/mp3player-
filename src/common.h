/* The system headers the whole player shares. Every source file includes this
 * first, so _GNU_SOURCE comes before any system header. */
#ifndef COMMON_H
#define COMMON_H

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <time.h>
#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <signal.h>
#include <pthread.h>

#include <fcntl.h>
#include <dirent.h>
#include <poll.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/shm.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <termios.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#endif
