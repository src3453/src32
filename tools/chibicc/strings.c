#include "chibicc.h"

void strarray_push(StringArray *arr, char *s) {
  if (!arr->data) {
    arr->data = calloc(8, sizeof(char *));
    arr->capacity = 8;
  }

  if (arr->capacity == arr->len) {
    arr->data = realloc(arr->data, sizeof(char *) * arr->capacity * 2);
    arr->capacity *= 2;
    for (int i = arr->len; i < arr->capacity; i++)
      arr->data[i] = NULL;
  }

  arr->data[arr->len++] = s;
}

static void sb_reserve(StrBuf *sb, size_t more) {
  if (sb->len + more + 1 <= sb->capacity)
    return;
  size_t capacity = sb->capacity ? sb->capacity : 64;
  while (capacity < sb->len + more + 1)
    capacity *= 2;
  sb->data = realloc(sb->data, capacity);
  if (!sb->data) {
    fprintf(stderr, "out of memory\n");
    exit(1);
  }
  sb->capacity = capacity;
}

void sb_write(StrBuf *sb, const char *p, size_t n) {
  sb_reserve(sb, n);
  memcpy(sb->data + sb->len, p, n);
  sb->len += n;
  sb->data[sb->len] = '\0';
}

void sb_putc(StrBuf *sb, int c) {
  char ch = c;
  sb_write(sb, &ch, 1);
}

static void sb_vprintf(StrBuf *sb, const char *fmt, va_list ap) {
  va_list copy;
  va_copy(copy, ap);
  int n = vsnprintf(NULL, 0, fmt, copy);
  va_end(copy);
  sb_reserve(sb, n);
  vsnprintf(sb->data + sb->len, n + 1, fmt, ap);
  sb->len += n;
}

void sb_printf(StrBuf *sb, const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  sb_vprintf(sb, fmt, ap);
  va_end(ap);
}

// Returns the string (never NULL) and resets the buffer.
char *sb_take(StrBuf *sb) {
  sb_reserve(sb, 0);
  sb->data[sb->len] = '\0';
  char *data = sb->data;
  *sb = (StrBuf){0};
  return data;
}

char *cc_strndup(const char *p, size_t n) {
  size_t len = 0;
  while (len < n && p[len])
    len++;
  char *s = calloc(1, len + 1);
  memcpy(s, p, len);
  return s;
}

int cc_strncasecmp(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    int x = tolower((unsigned char)a[i]);
    int y = tolower((unsigned char)b[i]);
    if (x != y || !x)
      return x - y;
  }
  return 0;
}

// Takes a printf-style format string and returns a formatted string.
char *format(char *fmt, ...) {
  StrBuf sb = {0};
  va_list ap;
  va_start(ap, fmt);
  sb_vprintf(&sb, fmt, ap);
  va_end(ap);
  return sb_take(&sb);
}
