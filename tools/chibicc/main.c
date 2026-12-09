// Driver of the SRC32 chibicc.
//
// On the host it turns one C file into SRC32 assembly, or with -c into an object;
// with --link it links objects with a library directory into a .wax.
// Built with CC_FOUNDATION it is /bin/cc: it takes any number of C, assembly
// and object files and writes a .wax, running /bin/asm for the assembly ones.

#include "chibicc.h"
#ifdef CC_FOUNDATION
#include "cc_system.h"
#endif

StringArray include_paths;
bool opt_fcommon = true;
bool opt_fpic;
bool opt_fpu = true; // --no-fpu: for CPUs without Extension F
char *base_file;

static StringArray opt_include;

static void usage(int status) {
#ifdef CC_FOUNDATION
  fprintf(stderr, "usage: cc [-o OUTPUT] [-c] [-S] [-E] [--no-fpu] [-I DIR] [-D NAME[=VALUE]] [-U NAME] FILE...\n"
                  "FILE is C (.c), assembly from cc -S (.a) or an object (.o). OUTPUT defaults to a.wax.\n");
#else
  fprintf(stderr, "usage: chibicc-src32 [-E|-c] [--no-fpu] [-I DIR] [-D NAME[=VALUE]] [-U NAME]\n"
                  "                     [-include FILE] [--unit NAME] [-o OUTPUT] INPUT.c\n"
                  "       chibicc-src32 --link LIBDIR [-o OUTPUT] OBJECT...\n");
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

typedef enum { TO_ASSEMBLY, TO_OBJECT, TO_PREPROCESSED } Target;

// An object is written at once, after the code generation: an error before that
// must not leave an empty one.
static FILE *unfinished;
static char *unfinished_path;

static void remove_unfinished(void) {
  if (unfinished) {
    fclose(unfinished);
    remove(unfinished_path);
    unfinished = NULL;
  }
}

// Preprocesses and compiles one C file into `output` (NULL or "-": stdout,
// except for an object).
static void compile(char *input, char *output, char *unit, Target target) {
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
  Obj *prog = target == TO_PREPROCESSED ? NULL : parse(tok);
  if (output && (target == TO_OBJECT || strcmp(output, "-"))) {
    out = fopen(output, "wb");
    if (!out)
      error("cannot open output file: %s: %s", output, strerror(errno));
    if (target == TO_OBJECT) {
      unfinished = out;
      unfinished_path = output;
      atexit(remove_unfinished);
    }
  }

  if (target == TO_PREPROCESSED)
    print_tokens(tok, out);
  else
    codegen(prog, out, target == TO_OBJECT);
  unfinished = NULL;

  if (out != stdout && fclose(out))
    error("cannot write output: %s", strerror(errno));
}

#ifdef CC_FOUNDATION
static StringArray *pending_removal;

static void remove_pending(void) {
  for (int i = 0; pending_removal && i < pending_removal->len; i++)
    remove(pending_removal->data[i]);
  pending_removal = NULL;
}
#endif

// `path` without its directory, with the extension replaced.
static char *replace_extension(const char *path, const char *extension) {
  const char *name = strrchr(path, '/');
  name = name ? name + 1 : path;
  const char *dot = strrchr(name, '.');
  return format("%.*s%s", (dot ? (int)(dot - name) : (int)strlen(name)), name, extension);
}

#ifdef CC_FOUNDATION
// Turns every input into an object (.a with /bin/asm) and links them into
// `target`. The temporary files are next to `target`: /tmp is a small RAM disk.
static int build_program(char *libdir, StringArray *inputs, StringArray *options, char *unit,
                         char *target) {
  StringArray objects = {0};
  StringArray temporaries = {0};
  int sources = 0;
  for (int i = 0; i < inputs->len; i++)
    sources += has_suffix(inputs->data[i], ".c");

  // An error in a compilation or in the link exits: remove the temporary files
  // then, too.
  pending_removal = &temporaries;
  atexit(remove_pending);

  int status = 0;
  for (int i = 0; i < inputs->len && !status; i++) {
    char *input = inputs->data[i];
    if (has_suffix(input, ".o")) {
      strarray_push(&objects, input);
      continue;
    }
    char *object = format("%s.%d.o", target, i);
    strarray_push(&objects, object);
    strarray_push(&temporaries, object);
    if (!has_suffix(input, ".c")) {
      char *command[] = {"asm", input, "-o", object};
      status = cc_run("/bin/asm.wax", command, 4) != 0;
      continue;
    }
    char *name = format("%d_%s", i, default_unit(input));
    if (sources == 1) {
      compile(input, object, unit ? unit : name, TO_OBJECT);
    } else {
      // The compiler keeps one translation unit's state: compile each file
      // in a process of its own.
      StringArray command = {0};
      strarray_push(&command, "cc");
      for (int k = 0; k < options->len; k++)
        strarray_push(&command, options->data[k]);
      strarray_push(&command, "-c");
      strarray_push(&command, "--unit");
      strarray_push(&command, name);
      strarray_push(&command, "-o");
      strarray_push(&command, object);
      strarray_push(&command, input);
      status = cc_run("/bin/cc.wax", command.data, command.len) != 0;
    }
  }

  if (!status)
    link_program(libdir, objects.data, objects.len, target);
  remove_pending();
  return status;
}
#endif

int main(int argc, char **argv) {
  StringArray inputs = {0};
  StringArray options = {0}; // the options every compilation takes
  char *output = NULL;
  char *unit = NULL;
  char *libdir = NULL;
  bool preprocess_only = false;
  bool assembly_only = false;
  bool object_only = false;

  init_macros();
  define_macro("__SRC32_FPU__", "1");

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
    } else if (!strcmp(arg, "-c")) {
      object_only = true;
    } else if (!strcmp(arg, "--fpu")) {
      opt_fpu = true;
      define_macro("__SRC32_FPU__", "1");
      shared = true;
    } else if (!strcmp(arg, "--no-fpu")) {
      opt_fpu = false;
      undef_macro("__SRC32_FPU__");
      shared = true;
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

#ifdef CC_FOUNDATION
  bool single = preprocess_only || assembly_only || object_only;
#else
  bool single = preprocess_only || assembly_only || object_only || !libdir;
#endif
  if (single) {
    if (inputs.len != 1)
      usage(1);
    // -E wins over -S, and -S over -c.
    Target kind = preprocess_only ? TO_PREPROCESSED
                  : object_only && !assembly_only ? TO_OBJECT
                                                  : TO_ASSEMBLY;
    char *target = output;
    if (!target && kind == TO_OBJECT)
      target = replace_extension(inputs.data[0], ".o");
#ifdef CC_FOUNDATION
    if (!target && assembly_only)
      target = replace_extension(inputs.data[0], ".a");
#endif
    compile(inputs.data[0], target, unit, kind);
    return 0;
  }

#ifdef CC_FOUNDATION
  return build_program(libdir, &inputs, &options, unit, output ? output : "a.wax");
#else
  // The host does not assemble: it links objects.
  for (int i = 0; i < inputs.len; i++)
    if (!has_suffix(inputs.data[i], ".o"))
      error("--link takes object files: %s", inputs.data[i]);
  link_program(libdir, inputs.data, inputs.len, output ? output : "a.wax");
  return 0;
#endif
}
