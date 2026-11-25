#pragma once
#include <stddef.h>
#define F_OK 0
#define R_OK 4
int access(const char *path, int mode);
int isatty(int fd);
int chdir(const char *path);
int close(int fd);
int read(int fd, void *buf, size_t count);
int write(int fd, const void *buf, size_t count);
