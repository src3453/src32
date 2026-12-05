// Driver of the SRC32 chibicc.
//
// On the host it turns one C file into SRC32 assembly; with --link it also
// links that with a library directory into one program for the assembler.
// Built with CC_FOUNDATION it is /bin/cc: it takes any number of C and
// assembly files and writes a .wax, running /bin/asm for the last step.

#include "chibicc.h"
#ifdef CC_FOUNDATION
#include "cc_system.h"
#endif

StringArray include_paths;
bool opt_fcommon = true;
bool opt_fpic;
char *base_file;

static StringArray opt_include;

static void usage(int status) {
#ifdef CC_FOUNDATION
  fprintf(stderr, "usage: cc [-o OUTPUT] [-S] [-E] [-I DIR] [-D NAME[=VALUE]] [-U NAME] FILE...\n"
                  "FILE is C (.c) or assembly from cc -S (.a). OUTPUT defaults to a.wax.\n");
#else
  fprintf(stderr, "usage: chibicc-src32 [-E] [-I DIR] [-D NAME[=VALUE]] [-U NAME]\n"
                  "                     [-include FILE] [--unit NAME] [--link LIBDIR]\n"
                  "                     [-o OUTPUT] INPUT.c [INPUT.a...]\n");
#endif
  exit(status);
}

bool file_exists(char *path) {
  struct stat st;
  return !stat(path, &st);
}

static void define(char *str) {
  char *eq = strchr(str, '=');
  if (eq)
    define_macro(cc_strndup(str, eq - str), eq + 1);
  else
    define_macro(str, "1");
}

static void print_tokens(Token *tok, FILE *out) {
  int line = 1;
  for (; tok->kind != TK_EOF; tok = tok->next) {
    if (line > 1 && tok->at_bol)
      fprintf(out, "\n");
    if (tok->has_space && !tok->at_bol)
      fprintf(out, " ");
    fprintf(out, "%.*s", tok->len, tok->loc);
    line++;
  }
  fprintf(out, "\n");
}

static Token *must_tokenize_file(char *path) {
  Token *tok = tokenize_file(path);
  if (!tok)
    error("%s: %s", path, strerror(errno));
  return tok;
}

static Token *append_tokens(Token *tok1, Token *tok2) {
  if (!tok1 || tok1->kind == TK_EOF)
    return tok2;
  Token *t = tok1;
  while (t->next->kind != TK_EOF)
    t = t->next;
  t->next = tok2;
  return tok1;
}

// A label-safe name derived from the input file name.
static char *default_unit(char *path) {
  char *name = path;
  for (char *p = path; *p; p++)
    if (*p == '/' || *p == '\\')
      name = p + 1;
  StrBuf sb = {0};
  for (char *p = name; *p && *p != '.'; p++)
    sb_putc(&sb, isalnum((unsigned char)*p) ? *p : '_');
  return sb_take(&sb);
}

static bool has_suffix(const char *path, const char *suffix) {
  size_t n = strlen(path), m = strlen(suffix);
  return n > m && !strcmp(path + n - m, suffix);
}

// Preprocesses and compiles one C file into `output` (NULL or "-": stdout).
static void compile(char *input, char *output, char *unit, bool preprocess_only) {
  base_file = input;
  unit_name = unit ? unit : default_unit(input);

  Token *tok = NULL;
  for (int i = 0; i < opt_include.len; i++) {
    char *incl = opt_include.data[i];
    char *path = file_exists(incl) ? incl : search_include_paths(incl);
    if (!path)
      error("-include: %s: not found", incl);
    tok = append_tokens(tok, must_tokenize_file(path));
  }
  tok = append_tokens(tok, must_tokenize_file(input));
  tok = preprocess(tok);

  FILE *out = stdout;
  Obj *prog = preprocess_only ? NULL : parse(tok);
  if (output && strcmp(output, "-")) {
    out = fopen(output, "wb");
    if (!out)
      error("cannot open output file: %s: %s", output, strerror(errno));
  }

  if (preprocess_only)
    print_tokens(tok, out);
  else
    codegen(prog, out);

  if (out != stdout && fclose(out))
    error("cannot write output: %s", strerror(errno));
}

static void link_to(char *libdir, char **units, int count, char *output) {
  FILE *out = fopen(output, "wb");
  if (!out)
    error("cannot open output file: %s: %s", output, strerror(errno));
  link_program(libdir, units, count, out);
  if (fclose(out))
    error("cannot write output: %s", strerror(errno));
}

// `path` without its directory, with the extension replaced.
static char *replace_extension(const char *path, const char *extension) {
  const char *name = strrchr(path, '/');
  name = name ? name + 1 : path;
  const char *dot = strrchr(name, '.');
  return format("%.*s%s", (int)(dot ? dot - name : (ptrdiff_t)strlen(name)), name, extension);
}

int main(int argc, char **argv) {
  StringArray inputs = {0};
  StringArray options = {0}; // the options every compilation takes
  char *output = NULL;
  char *unit = NULL;
  char *libdir = NULL;
  bool preprocess_only = false;
  bool assembly_only = false;

  init_macros();

  for (int i = 1; i < argc; i++) {
    char *arg = argv[i];
    int first = i;
    bool shared = false;
    if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
      usage(0);
    } else if (!strcmp(arg, "-E")) {
      preprocess_only = true;
    } else if (!strcmp(arg, "-S")) {
      assembly_only = true;
    } else if (!strncmp(arg, "-o", 2) && (arg[2] || i + 1 < argc)) {
      output = arg[2] ? arg + 2 : argv[++i];
    } else if (!strncmp(arg, "-I", 2) && (arg[2] || i + 1 < argc)) {
      strarray_push(&include_paths, arg[2] ? arg + 2 : argv[++i]);
      shared = true;
    } else if (!strncmp(arg, "-D", 2) && (arg[2] || i + 1 < argc)) {
      define(arg[2] ? arg + 2 : argv[++i]);
      shared = true;
    } else if (!strncmp(arg, "-U", 2) && (arg[2] || i + 1 < argc)) {
      undef_macro(arg[2] ? arg + 2 : argv[++i]);
      shared = true;
    } else if (!strcmp(arg, "-include") && i + 1 < argc) {
      strarray_push(&opt_include, argv[++i]);
      shared = true;
    } else if (!strcmp(arg, "--unit") && i + 1 < argc) {
      unit = argv[++i];
    } else if (!strcmp(arg, "--link") && i + 1 < argc) {
      libdir = argv[++i];
    } else if (arg[0] == '-' && arg[1]) {
      fprintf(stderr, "unknown argument: %s\n", arg);
      usage(1);
    } else {
      strarray_push(&inputs, arg);
    }
    if (shared)
      for (int k = first; k <= i; k++)
        strarray_push(&options, argv[k]);
  }
  if (!inputs.len)
    usage(1);

#ifdef CC_FOUNDATION
  // The headers of the program come before those of the library.
  strarray_push(&include_paths, CC_SDK "/include");
  libdir = libdir ? libdir : CC_SDK "/lib";
#endif

  if (preprocess_only || assembly_only
#ifndef CC_FOUNDATION
      || !libdir
#endif
  ) {
    if (inputs.len != 1)
      usage(1);
    char *target = output;
#ifdef CC_FOUNDATION
    if (!target && assembly_only)
      target = replace_extension(inputs.data[0], ".a");
#endif
    compile(inputs.data[0], target, unit, preprocess_only);
    return 0;
  }

  // Compile every C file, then link.
  StringArray units = {0};
  StringArray temporaries = {0};
  int sources = 0;
  for (int i = 0; i < inputs.len; i++)
    sources += has_suffix(inputs.data[i], ".c");

#ifdef CC_FOUNDATION
  char *target = output ? output : "a.wax";
  char *linked = format("%s.link.a", target);
#else
  char *target = output ? output : "a.out.a";
  char *linked = target;
#endif

  for (int i = 0; i < inputs.len; i++) {
    char *input = inputs.data[i];
    if (!has_suffix(input, ".c")) {
      strarray_push(&units, input);
      continue;
    }
    char *compiled = format("%s.%d.a", target, i);
    char *name = format("%d_%s", i, default_unit(input));
    if (sources == 1) {
      compile(input, compiled, unit ? unit : name, false);
    } else {
#ifdef CC_FOUNDATION
      // The compiler keeps one translation unit's state: compile each file in
      // a process of its own.
      StringArray command = {0};
      strarray_push(&command, "cc");
      for (int k = 0; k < options.len; k++)
        strarray_push(&command, options.data[k]);
      strarray_push(&command, "-S");
      strarray_push(&command, "--unit");
      strarray_push(&command, name);
      strarray_push(&command, "-o");
      strarray_push(&command, compiled);
      strarray_push(&command, input);
      if (cc_run("/bin/cc.wax", command.data, command.len))
        exit(1);
#else
      error("only one C file per run; link the others as .a files");
#endif
    }
    strarray_push(&units, compiled);
    strarray_push(&temporaries, compiled);
  }

  link_to(libdir, units.data, units.len, linked);
  for (int i = 0; i < temporaries.len; i++)
    remove(temporaries.data[i]);

#ifdef CC_FOUNDATION
  char *command[] = {"asm", linked, "-o", target};
  int status = cc_run("/bin/asm.wax", command, 4);
  remove(linked);
  return status ? 1 : 0;
#else
  return 0;
#endif
}
