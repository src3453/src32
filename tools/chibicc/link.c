// SRC32 linker of assembly units, for Foundation programs.
// Copyright (c) 2026 src3453. SPDX-License-Identifier: MIT
//
// A library directory holds crt0.a, the units and a file "index" with one line
// per unit: its file name and the symbols it defines. The output is the program
// the assembler turns into a PROTECTED WAX v2: crt0 and the code of every unit
// at 0x800000 (R X), then the data of every unit at DATA_ORIGIN (R W).

#include "chibicc.h"

#define STACK_TOP 0x00C00000
#define STACK_SIZE 0x00040000
#define CODE_ORIGIN 0x00800000
#define DATA_ORIGIN 0x00980000

// An open-addressed set of names; the value is a unit number or -1.
typedef struct {
  char **names;
  int *values;
  int capacity;
  int used;
} Symbols;

static unsigned hash(const char *s, int n) {
  unsigned h = 2166136261u;
  for (int i = 0; i < n; i++)
    h = (h ^ (unsigned char)s[i]) * 16777619u;
  return h;
}

static int slot(Symbols *set, const char *name, int n) {
  unsigned i = hash(name, n) & (set->capacity - 1);
  while (set->names[i] && (strncmp(set->names[i], name, n) || set->names[i][n]))
    i = (i + 1) & (set->capacity - 1);
  return i;
}

static int *find(Symbols *set, const char *name, int n) {
  if (!set->capacity)
    return NULL;
  int i = slot(set, name, n);
  return set->names[i] ? &set->values[i] : NULL;
}

static void add(Symbols *set, const char *name, int n, int value) {
  if (set->used * 2 >= set->capacity) {
    Symbols bigger = {0};
    bigger.capacity = set->capacity ? set->capacity * 2 : 1024;
    bigger.names = calloc(bigger.capacity, sizeof(char *));
    bigger.values = calloc(bigger.capacity, sizeof(int));
    for (int i = 0; i < set->capacity; i++) {
      if (!set->names[i])
        continue;
      int j = slot(&bigger, set->names[i], (int)strlen(set->names[i]));
      bigger.names[j] = set->names[i];
      bigger.values[j] = set->values[i];
    }
    bigger.used = set->used;
    free(set->names);
    free(set->values);
    *set = bigger;
  }
  int i = slot(set, name, n);
  if (set->names[i])
    return;
  set->names[i] = cc_strndup(name, n);
  set->values[i] = value;
  set->used++;
}

static char *read_text(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f)
    error("cannot open %s: %s", path, strerror(errno));
  StrBuf sb = {0};
  char chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof chunk, f)) != 0)
    sb_write(&sb, chunk, n);
  if (ferror(f))
    error("cannot read %s", path);
  fclose(f);
  return sb_take(&sb);
}

static bool is_name_char(int c) {
  return isalnum(c) || c == '_';
}

typedef struct {
  char **paths;
  char **texts;
  int len;
  int capacity;
} Units;

static void push(Units *units, char *path) {
  if (units->len == units->capacity) {
    units->capacity = units->capacity * 2 + 16;
    units->paths = realloc(units->paths, units->capacity * sizeof(char *));
    units->texts = realloc(units->texts, units->capacity * sizeof(char *));
  }
  units->paths[units->len] = path;
  units->texts[units->len] = read_text(path);
  units->len++;
}

// Records the global symbols a unit defines: names starting a line with "_".
static void definitions(Symbols *defined, const char *text) {
  for (const char *p = text; p; p = strchr(p, '\n'), p = p ? p + 1 : NULL) {
    if (*p != '_')
      continue;
    const char *end = p;
    while (is_name_char((unsigned char)*end))
      end++;
    if (*end != ':')
      continue;
    if (find(defined, p, (int)(end - p)))
      error("duplicate symbol: %.*s", (int)(end - p), p + 1);
    add(defined, p, (int)(end - p), 0);
  }
}

// The code before the marker, or the data after it.
static void write_part(FILE *out, const char *text, bool data) {
  const char *mark = strstr(text, "; @data\n");
  if (!data) {
    size_t n = mark ? (size_t)(mark - text) : strlen(text);
    fwrite(text, 1, n, out);
  } else if (mark) {
    fputs(mark + 8, out);
  }
}

void link_program(char *libdir, char **paths, int count, FILE *out) {
  // index: "unit.a symbol symbol ..."
  Symbols providers = {0};
  StringArray names = {0};
  char *index = read_text(format("%s/index", libdir));
  for (char *line = index; *line;) {
    char *end = strchr(line, '\n');
    if (!end)
      end = line + strlen(line);
    char *p = line;
    int unit = -1;
    while (p < end) {
      char *word = p;
      while (p < end && *p != ' ' && *p != '\r')
        p++;
      if (p > word) {
        if (unit < 0) {
          unit = names.len;
          strarray_push(&names, cc_strndup(word, p - word));
        } else {
          add(&providers, word, (int)(p - word), unit);
        }
      }
      if (p < end)
        p++;
    }
    line = *end ? end + 1 : end;
  }

  Units units = {0};
  for (int i = 0; i < count; i++)
    push(&units, paths[i]);
  push(&units, format("%s/crt0.a", libdir));

  Symbols defined = {0};
  for (int i = 0; i < units.len; i++)
    definitions(&defined, units.texts[i]);

  // Pull in the library units that define what is referenced; the units added
  // here are scanned too.
  bool *taken = calloc(names.len + 1, sizeof(bool));
  for (int i = 0; i < units.len; i++) {
    for (char *p = units.texts[i]; *p;) {
      if (*p == ';') {
        while (*p && *p != '\n')
          p++;
        continue;
      }
      if (!is_name_char((unsigned char)*p) && *p != '.') {
        p++;
        continue;
      }
      char *word = p;
      while (is_name_char((unsigned char)*p) || *p == '.')
        p++;
      int n = (int)(p - word);
      if (*word != '_' || find(&defined, word, n))
        continue;
      int *provider = find(&providers, word, n);
      if (!provider)
        error("undefined symbol: %.*s", n - 1, word + 1);
      if (!taken[*provider]) {
        taken[*provider] = true;
        push(&units, format("%s/%s", libdir, names.data[*provider]));
        definitions(&defined, units.texts[units.len - 1]);
      }
    }
  }

  fprintf(out, ".PROTECTED 0x%08X, 0x%08X\n.PERM rx\n.ORG 0x%08X\n", STACK_TOP, STACK_SIZE, CODE_ORIGIN);
  // crt0 comes first: the entry is the first byte of the image.
  int crt0 = count;
  write_part(out, units.texts[crt0], false);
  for (int i = 0; i < units.len; i++)
    if (i != crt0)
      write_part(out, units.texts[i], false);
  fprintf(out, ".PERM rw\n.ORG 0x%08X\n", DATA_ORIGIN);
  for (int i = 0; i < units.len; i++)
    write_part(out, units.texts[i], true);
}
