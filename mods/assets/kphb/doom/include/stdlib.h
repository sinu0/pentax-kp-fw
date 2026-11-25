#pragma once
#include <stddef.h>
void *malloc(size_t size);
void *calloc(size_t nmemb, size_t size);
void *realloc(void *ptr, size_t size);
void free(void *ptr);
int abs(int x);
int atoi(const char *s);
double atof(const char *s);
long strtol(const char *nptr, char **endptr, int base);
char *getenv(const char *name);
int system(const char *cmd);
void exit(int code);
void abort(void);
