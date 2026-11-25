#pragma once
#include <sys/types.h>
struct stat { uint32_t st_size; uint32_t st_mode; };
int mkdir(const char *path, uint32_t mode);
