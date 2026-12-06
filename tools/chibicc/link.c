// SRC32 linker of relocatable objects, for Foundation programs.
// Copyright (c) 2026 src3453. SPDX-License-Identifier: MIT
//
// An object is what asm writes for a .o output (tools/asm/asm.py,
// Assembler.object_file). A library directory holds crt0.o, the units and a
// file "index" with one line per unit: its file name and the symbols it
// defines. The output is a PROTECTED WAX v2: crt0 and the code of every unit at
// CODE_ORIGIN (R X), then the data of every unit at DATA_ORIGIN (R W).

#include "chibicc.h"

#define STACK_TOP 0x00C00000
#define STACK_SIZE 0x00040000
#define CODE_ORIGIN 0x00800000
#define DATA_ORIGIN 0x00980000

#define OBJECT_HEADER 28
#define DEFINITION_SIZE 8
#define EXTERN_SIZE 4
#define RELOC_SIZE 16
#define RELOC_HI16 1
#define RELOC_LO16 2
#define RELOC_WORD32 3

// An open-addressed map of names to numbers.
typedef struct {
  char **names;
  unsigned *values;
  int capacity;
  int used;
} Symbols;

static unsigned hash(const char *s) {
  unsigned h = 2166136261u;
  for (; *s; s++)
    h = (h ^ (unsigned char)*s) * 16777619u;
  return h;
}

static int slot(Symbols *set, const char *name) {
  unsigned i = hash(name) & (set->capacity - 1);
  while (set->names[i] && strcmp(set->names[i], name))
    i = (i + 1) & (set->capacity - 1);
  return i;
}

static unsigned *find(Symbols *set, const char *name) {
  if (!set->capacity)
    return NULL;
  int i = slot(set, name);
  return set->names[i] ? &set->values[i] : NULL;
}

// Keeps the first value of a name. `name` must outlive the map.
static void add(Symbols *set, char *name, unsigned value) {
  if (set->used * 2 >= set->capacity) {
    Symbols bigger = {0};
    bigger.capacity = set->capacity ? set->capacity * 2 : 1024;
    bigger.names = calloc(bigger.capacity, sizeof(char *));
    bigger.values = calloc(bigger.capacity, sizeof(unsigned));
    for (int i = 0; i < set->capacity; i++) {
      if (!set->names[i])
        continue;
      int j = slot(&bigger, set->names[i]);
      bigger.names[j] = set->names[i];
      bigger.values[j] = set->values[i];
    }
    bigger.used = set->used;
    free(set->names);
    free(set->values);
    *set = bigger;
  }
  int i = slot(set, name);
  if (set->names[i])
    return;
  set->names[i] = name;
  set->values[i] = value;
  set->used++;
}

// The whole file, followed by a NUL.
static char *read_file(const char *path, size_t *size) {
  FILE *f = fopen(path, "rb");
  if (!f)
    error("cannot open %s: %s", path, strerror(errno));
  StrBuf sb = {0};
  char chunk[4096];
  size_t n, total = 0;
  while ((n = fread(chunk, 1, sizeof chunk, f)) != 0) {
    sb_write(&sb, chunk, n);
    total += n;
  }
  if (ferror(f))
    error("cannot read %s", path);
  fclose(f);
  if (size)
    *size = total;
  return sb_take(&sb);
}

// The formats are big-endian; the compiler also runs on little-endian hosts.
static unsigned get32(const unsigned char *p) {
  return (unsigned)p[0] << 24 | (unsigned)p[1] << 16 | (unsigned)p[2] << 8 | p[3];
}

static void put32(unsigned char *p, unsigned v) {
  p[0] = v >> 24;
  p[1] = v >> 16;
  p[2] = v >> 8;
  p[3] = v;
}

typedef struct {
  char *path;
  unsigned code_size, data_size, definition_count, extern_count, reloc_count, name_size;
  unsigned char *image; // code, then data
  unsigned char *definitions, *externs, *relocs;
  char *names;
  unsigned code_address, data_address;
} Object;

typedef struct {
  Object *data;
  int len;
  int capacity;
} Objects;

static char *name_at(Object *object, const unsigned char *field) {
  unsigned offset = get32(field);
  if (offset >= object->name_size)
    error("%s: damaged object", object->path);
  return object->names + offset;
}

// Reads the object at `path` and records what it defines.
static void push(Objects *objects, char *path, Symbols *defined) {
  if (objects->len == objects->capacity) {
    objects->capacity = objects->capacity * 2 + 16;
    objects->data = realloc(objects->data, objects->capacity * sizeof(Object));
  }
  Object *object = &objects->data[objects->len++];
  memset(object, 0, sizeof *object);
  object->path = path;

  size_t size;
  unsigned char *p = (unsigned char *)read_file(path, &size);
  if (size < OBJECT_HEADER || memcmp(p, "S32O", 4))
    error("%s: not an object", path);
  object->code_size = get32(p + 4);
  object->data_size = get32(p + 8);
  object->definition_count = get32(p + 12);
  object->extern_count = get32(p + 16);
  object->reloc_count = get32(p + 20);
  object->name_size = get32(p + 24);
  if (object->code_size > size || object->data_size > size || object->definition_count > size ||
      object->extern_count > size || object->reloc_count > size ||
      OBJECT_HEADER + (unsigned long long)object->code_size + object->data_size +
              (unsigned long long)object->definition_count * DEFINITION_SIZE +
              (unsigned long long)object->extern_count * EXTERN_SIZE +
              (unsigned long long)object->reloc_count * RELOC_SIZE + object->name_size !=
          size ||
      (object->name_size && p[size - 1]))
    error("%s: damaged object", path);
  object->image = p + OBJECT_HEADER;
  object->definitions = object->image + object->code_size + object->data_size;
  object->externs = object->definitions + object->definition_count * DEFINITION_SIZE;
  object->relocs = object->externs + object->extern_count * EXTERN_SIZE;
  object->names = (char *)object->relocs + object->reloc_count * RELOC_SIZE;

  // The value of a definition is the number of the object here; its address
  // is known after the layout.
  for (unsigned i = 0; i < object->definition_count; i++) {
    char *name = name_at(object, object->definitions + i * DEFINITION_SIZE);
    if (find(defined, name))
      error("duplicate symbol: %s", name + 1);
    add(defined, name, objects->len - 1);
  }
}

// The address of the byte `offset` of an object's image.
static unsigned address_of(Object *object, unsigned offset) {
  if (offset < object->code_size)
    return object->code_address + offset;
  return object->data_address + (offset - object->code_size);
}

static void relocate(Object *object, Symbols *addresses) {
  unsigned size = object->code_size + object->data_size;
  for (unsigned i = 0; i < object->reloc_count; i++) {
    const unsigned char *r = object->relocs + i * RELOC_SIZE;
    unsigned offset = get32(r), info = get32(r + 4), value = get32(r + 8);
    unsigned type = info & 0xff, index = info >> 8;
    if (offset > size || size - offset < 4 || index > object->extern_count)
      error("%s: damaged object", object->path);
    if (index)
      value = *find(addresses, name_at(object, object->externs + (index - 1) * EXTERN_SIZE));
    else
      value = address_of(object, value);
    value += get32(r + 12);

    unsigned char *field = object->image + offset;
    if (type == RELOC_WORD32) {
      put32(field, value);
    } else if (type == RELOC_HI16 || type == RELOC_LO16) {
      // The immediate is the low half of the instruction.
      if (type == RELOC_HI16)
        value >>= 16;
      field[2] = value >> 8;
      field[3] = value;
    } else {
      error("%s: unknown relocation", object->path);
    }
  }
}

static void write_bytes(FILE *out, const void *p, size_t n) {
  if (n && fwrite(p, 1, n, out) != n)
    error("cannot write output: %s", strerror(errno));
}

// A PROTECTED WAX v2 (doc/spec_WAX.md), as tools/wax/wax.py packs it.
static void write_wax(FILE *out, Objects *objects, int first, unsigned code_size, unsigned data_size) {
  unsigned char header[64 + 2 * 16] = "WAX";
  int blocks = data_size ? 2 : 1;
  unsigned code_offset = 64 + blocks * 16;
  unsigned data_offset = code_offset + code_size; // both are multiples of 4
  header[5] = 2;  // version
  header[7] = 1;  // type: executable
  header[9] = 1;  // architecture: SRC32
  header[11] = 2; // flags: PROTECTED
  // header size, base, entry offset, block table, count, entry size, debug,
  // file size, stack top and size
  unsigned fields[] = {64, CODE_ORIGIN, 0, 64, (unsigned)blocks, 16, 0, 0,
                       data_offset + data_size, STACK_TOP, STACK_SIZE};
  for (int i = 0; i < 11; i++)
    put32(header + 12 + i * 4, fields[i]);
  unsigned table[] = {CODE_ORIGIN, code_offset, code_size, 5, DATA_ORIGIN, data_offset, data_size, 3};
  for (int i = 0; i < blocks * 4; i++)
    put32(header + 64 + i * 4, table[i]);
  write_bytes(out, header, code_offset);

  // The objects in layout order: crt0 (`first`), then the others.
  for (int pass = 0; pass < 2; pass++) {
    for (int i = -1; i < objects->len; i++) {
      if (i == first)
        continue;
      Object *object = &objects->data[i < 0 ? first : i];
      if (pass == 0)
        write_bytes(out, object->image, object->code_size);
      else
        write_bytes(out, object->image + object->code_size, object->data_size);
    }
  }
}

void link_program(char *libdir, char **paths, int count, char *output) {
  // index: "unit.o symbol symbol ..."
  Symbols providers = {0};
  StringArray units = {0};
  char *index = read_file(format("%s/index", libdir), NULL);
  for (char *line = index; *line;) {
    char *end = strchr(line, '\n');
    char *next = end ? end + 1 : line + strlen(line);
    if (end)
      *end = 0;
    int unit = -1;
    for (char *word = line; *word;) {
      char *p = word;
      while (*p && *p != ' ' && *p != '\r')
        p++;
      char *after = *p ? p + 1 : p;
      *p = 0;
      if (*word) {
        if (unit < 0) {
          unit = units.len;
          strarray_push(&units, word);
        } else {
          add(&providers, word, unit);
        }
      }
      word = after;
    }
    line = next;
  }

  Objects objects = {0};
  Symbols defined = {0};
  for (int i = 0; i < count; i++)
    push(&objects, paths[i], &defined);
  int crt0 = objects.len;
  push(&objects, format("%s/crt0.o", libdir), &defined);

  // Pull in the library units that define what is referenced; the units added
  // here are scanned too.
  bool *taken = calloc(units.len + 1, sizeof(bool));
  for (int i = 0; i < objects.len; i++) {
    for (unsigned k = 0; k < objects.data[i].extern_count; k++) {
      // push() moves the array.
      Object *object = &objects.data[i];
      char *name = name_at(object, object->externs + k * EXTERN_SIZE);
      if (find(&defined, name))
        continue;
      unsigned *provider = find(&providers, name);
      if (!provider)
        error("undefined symbol: %s", name + 1);
      if (!taken[*provider]) {
        taken[*provider] = true;
        push(&objects, format("%s/%s", libdir, units.data[*provider]), &defined);
      }
      if (!find(&defined, name))
        error("%s/index is out of date: %s", libdir, name + 1);
    }
  }

  unsigned code = CODE_ORIGIN, data = DATA_ORIGIN;
  for (int i = -1; i < objects.len; i++) {
    if (i == crt0)
      continue;
    Object *object = &objects.data[i < 0 ? crt0 : i];
    object->code_address = code;
    object->data_address = data;
    code += object->code_size;
    data += object->data_size;
    if (code > DATA_ORIGIN || data > STACK_TOP - STACK_SIZE)
      error("the program is too large");
  }

  Symbols addresses = {0};
  for (int i = 0; i < objects.len; i++) {
    Object *object = &objects.data[i];
    for (unsigned k = 0; k < object->definition_count; k++) {
      const unsigned char *d = object->definitions + k * DEFINITION_SIZE;
      add(&addresses, name_at(object, d), address_of(object, get32(d + 4)));
    }
  }
  for (int i = 0; i < objects.len; i++)
    relocate(&objects.data[i], &addresses);

  // Opened only now, so that a failed link leaves no output.
  FILE *out = fopen(output, "wb");
  if (!out)
    error("cannot open output file: %s: %s", output, strerror(errno));
  write_wax(out, &objects, crt0, code - CODE_ORIGIN, data - DATA_ORIGIN);
  if (fclose(out))
    error("cannot write output: %s", strerror(errno));
}
