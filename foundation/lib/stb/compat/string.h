#ifndef FOUNDATION_STB_STRING_H
#define FOUNDATION_STB_STRING_H
#include_next <string.h>
int strcmp(const char *left, const char *right);
int strncmp(const char *left, const char *right, size_t count);
#endif
