#pragma once
#define SIGINT 2
#define SIGTERM 15
typedef void (*sighandler_t)(int);
static inline sighandler_t signal(int s, sighandler_t h) { (void)s; return h; }
