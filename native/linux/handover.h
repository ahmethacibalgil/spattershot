// A second start of the app hands its file to the running one through a named pipe. A local socket
// would need the same system calls as a network connection, and the app imports none of them.
#pragma once
#include <stdbool.h>
#include <stddef.h>

// A message is a full path and a zero byte; no path means "show the window". The kernel writes up to
// this many bytes in one piece, so the messages of two starts cannot mix.
enum { SPATTER_HANDOVER_MAX = 4096 };

// `dir` must belong to this user alone; it is created when it is missing.
// The running app opens the pipe. Returns a descriptor, or -1.
int spatter_handover_open(const char *dir);
void spatter_handover_close(const char *dir, int fd);

// The second start sends `path`, which may be relative, or NULL. False when nobody takes it within
// `limit_ms`, or when it is too long.
bool spatter_handover_send(const char *dir, const char *path, unsigned limit_ms);

// What was read and not yet taken.
typedef struct { char bytes[SPATTER_HANDOVER_MAX]; size_t len; } SpatterHandover;

// The next message, without waiting. True and a malloc'd path, or true and NULL for "show the window";
// false when there is none. Anything that is not a full path is dropped.
bool spatter_handover_next(SpatterHandover *h, int fd, char **path);
