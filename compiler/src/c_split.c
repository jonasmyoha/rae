/* The generated C of a dev build in several files, compiled in parallel (docs/split-c-compile-experiment.md).
 *
 * One file uses one core of the C compiler: 106_mobile_ui's dev C took 4.5 s as one file and 1.3 s
 * as 8 on 10 cores. Once the backend has written the program's C, c_split_write writes beside it
 *
 *   <c>.h        everything at file scope that is not a moved function body, in its order: the
 *                includes, types, prototypes, module values (static: every part has its own copy,
 *                and no Rae module value is ever written) and preprocessor lines; a moved body is
 *                replaced there by its prototype
 *   <c>.<k>.c    `#include "<c>.h"` and the bodies of part k
 *
 * and gcc_link_c_to_binary compiles the parts at once and links them. Which bodies stay in the
 * header, as static: one inside a preprocessor conditional, an `inline` one, and a static one
 * written on one line (the rae_text_* / rae_str_<width>_value wrappers the runtime header's
 * macros call, by names its token pasting builds). A moved function stays static unless another
 * part, the header or a runtime header names it; then it, and its prototypes, lose `static`. A
 * runtime header the C includes that defines a function that is not static (runtime_emoji.h, the
 * Apple shims) is included by part 0 only, after the header; the others see the backend's own
 * prototype of what they call.
 *
 * A dev build's parts follow modules: a function's part is a hash of its Rae file, so an edit of
 * one module's body changes one part and the others come from the object cache (c_split_compile).
 * A release build's parts (for ThinLTO) are balanced by size, largest first into the least filled.
 * Inside a part the bodies keep their file order, so the same C gives the same parts. */
#include "c_split.h"
#include "c_backend.h"

#include <dirent.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum { ITEM_PP, ITEM_DECL, ITEM_FUNC } ItemKind;

typedef struct {
  ItemKind kind;
  size_t start;
  size_t end;
  size_t brace;     /* a function's opening brace */
  bool conditional; /* inside #if ... #endif at file scope */
} Item;

typedef struct {
  Item* items;
  size_t count;
  size_t cap;
} Items;

static void items_add(Items* items, Item item) {
  if (items->count == items->cap) {
    items->cap = items->cap ? items->cap * 2 : 4096;
    items->items = realloc(items->items, items->cap * sizeof(Item));
  }
  items->items[items->count++] = item;
}

static bool starts_word(const char* text, size_t length, size_t at, const char* word) {
  size_t n = strlen(word);
  return at + n <= length && memcmp(text + at, word, n) == 0;
}

/* The items at file scope: preprocessor lines, declarations up to `;`, and function definitions up
 * to the brace that closes their body (a `{` after a parenthesis, with no `=` before it) */
static void scan_items(const char* text, size_t length, Items* items) {
  /* (the characters the scanner acts on; a run of others inside an item is skipped at once, which
   * is most of a 20 MB file) */
  static bool special[256];
  static bool special_ready = false;
  if (!special_ready) {
    const char* acts = "#\n \t\r/\"'()[]{}=;";
    for (const char* c = acts; *c; c++) special[(unsigned char)*c] = true;
    special_ready = true;
  }
  size_t i = 0;
  int depth = 0;
  int conditional = 0;
  bool line_start = true, in_item = false, saw_equals = false, saw_parens = false, func_open = false;
  size_t item_start = 0, brace = 0;
  while (i < length) {
    char c = text[i];
    if (line_start && c == '#') {
      size_t end = i;
      while (end < length && text[end] != '\n') {
        if (text[end] == '\\' && end + 1 < length && text[end + 1] == '\n') end++;
        end++;
      }
      if (end < length) end++;
      if (depth == 0 && !in_item) {
        size_t word = i + 1;
        while (word < end && (text[word] == ' ' || text[word] == '\t')) word++;
        bool opens = starts_word(text, length, word, "if");
        bool closes = starts_word(text, length, word, "endif");
        if (closes) conditional--;
        items_add(items, (Item){ ITEM_PP, i, end, 0, conditional > 0 });
        if (opens) conditional++;
      }
      i = end;
      line_start = true;
      continue;
    }
    if (in_item && !special[(unsigned char)c]) {
      i++;
      while (i < length && !special[(unsigned char)text[i]]) i++;
      line_start = false;
      continue;
    }
    if (c == '\n') { line_start = true; i++; continue; }
    if (c == ' ' || c == '\t' || c == '\r') { i++; continue; }
    line_start = false;
    if (c == '/' && i + 1 < length && text[i + 1] == '/') {
      while (i < length && text[i] != '\n') i++;
      continue;
    }
    if (c == '/' && i + 1 < length && text[i + 1] == '*') {
      i += 2;
      while (i + 1 < length && !(text[i] == '*' && text[i + 1] == '/')) i++;
      i += 2;
      continue;
    }
    if (!in_item) {
      in_item = true;
      item_start = i;
      saw_equals = saw_parens = func_open = false;
    }
    if (c == '"' || c == '\'') {
      size_t j = i + 1;
      while (j < length && text[j] != c) {
        if (text[j] == '\\') j++;
        j++;
      }
      i = j + 1;
      continue;
    }
    if (c == '(' || c == '[' || c == '{') {
      if (c == '{' && depth == 0 && saw_parens && !saw_equals) { func_open = true; brace = i; }
      if (c == '(' && depth == 0) saw_parens = true;
      depth++;
    } else if (c == ')' || c == ']' || c == '}') {
      depth--;
      if (c == '}' && depth == 0 && func_open) {
        items_add(items, (Item){ ITEM_FUNC, item_start, i + 1, brace, conditional > 0 });
        in_item = false;
        i++;
        continue;
      }
    } else if (c == '=' && depth == 0) {
      saw_equals = true;
    } else if (c == ';' && depth == 0) {
      items_add(items, (Item){ ITEM_DECL, item_start, i + 1, 0, conditional > 0 });
      in_item = false;
    }
    i++;
  }
}

static bool is_ident(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* The name before the first top-level `(` of [start, end): a function's name */
static bool function_name(const char* text, size_t start, size_t end, size_t* name_start, size_t* name_length) {
  for (size_t i = start; i < end; i++) {
    if (text[i] != '(') continue;
    size_t k = i;
    while (k > start && (text[k - 1] == ' ' || text[k - 1] == '\t')) k--;
    size_t e = k;
    while (k > start && is_ident(text[k - 1])) k--;
    if (k == e) return false;
    *name_start = k;
    *name_length = e - k;
    return true;
  }
  return false;
}

/* Where the word `static` is in [start, end), before the name; (size_t)-1 when not */
static size_t static_at(const char* text, size_t start, size_t end) {
  for (size_t i = start; i + 6 <= end; i++) {
    if (text[i] == '(') break;
    if (memcmp(text + i, "static", 6) == 0 && (i == start || !is_ident(text[i - 1]))
        && (i + 6 == end || !is_ident(text[i + 6]))) return i;
  }
  return (size_t)-1;
}

static bool has_word(const char* text, size_t start, size_t end, const char* word) {
  size_t n = strlen(word);
  for (size_t i = start; i + n <= end; i++) {
    if (memcmp(text + i, word, n) == 0 && (i == start || !is_ident(text[i - 1]))
        && (i + n == end || !is_ident(text[i + n]))) return true;
  }
  return false;
}

/* ---- a set of names (slices of the text), each with a value ---- */

typedef struct {
  const char* data;
  size_t length;
  int value;
} NameSlot;

typedef struct {
  NameSlot* slots;
  size_t cap;
  size_t count;
} NameSet;

static uint64_t name_hash(const char* data, size_t length) {
  uint64_t h = 0xcbf29ce484222325ULL;
  for (size_t i = 0; i < length; i++) { h ^= (unsigned char)data[i]; h *= 1099511628211ULL; }
  return h;
}

static NameSlot* name_slot(NameSet* set, const char* data, size_t length) {
  size_t mask = set->cap - 1;
  for (size_t i = (size_t)name_hash(data, length) & mask;; i = (i + 1) & mask) {
    NameSlot* slot = &set->slots[i];
    if (!slot->data || (slot->length == length && memcmp(slot->data, data, length) == 0)) return slot;
  }
}

static void name_put(NameSet* set, const char* data, size_t length, int value) {
  if ((set->count + 1) * 2 > set->cap) {
    NameSet grown = { calloc(set->cap ? set->cap * 2 : 4096, sizeof(NameSlot)), set->cap ? set->cap * 2 : 4096, 0 };
    for (size_t i = 0; i < set->cap; i++) {
      if (set->slots[i].data) {
        *name_slot(&grown, set->slots[i].data, set->slots[i].length) = set->slots[i];
        grown.count++;
      }
    }
    free(set->slots);
    *set = grown;
  }
  NameSlot* slot = name_slot(set, data, length);
  if (!slot->data) set->count++;
  *slot = (NameSlot){ data, length, value };
}

static NameSlot* name_get(NameSet* set, const char* data, size_t length) {
  if (!set->cap) return NULL;
  NameSlot* slot = name_slot(set, data, length);
  return slot->data ? slot : NULL;
}

/* The names of `typedef struct X X;` in the C: the types a function can take or return by value
 * as an aggregate */
static void struct_names(const char* text, const Items* items, NameSet* names) {
  for (size_t k = 0; k < items->count; k++) {
    const Item* item = &items->items[k];
    if (item->kind != ITEM_DECL || !starts_word(text, item->end, item->start, "typedef struct ")) continue;
    size_t end = item->end - 1; /* the ; */
    size_t e = end;
    while (e > item->start && !is_ident(text[e - 1])) e--;
    size_t s = e;
    while (s > item->start && is_ident(text[s - 1])) s--;
    if (e > s) name_put(names, text + s, e - s, 0);
  }
}

/* Whether the head [start, brace) of a function returns or takes a struct by value. ThinLTO cannot
 * inline such a function into another file once two structs there have the same shape
 * (rae_Float4 and rae_Quat, four floats): importing it gives it the first struct type of that
 * shape in the importing file, the calls keep their own, and a call whose type differs from its
 * callee's is treated as indirect (found with lld -save-temps, LLVM 22). */
static bool head_has_struct_by_value(const char* text, size_t start, size_t brace, NameSet* structs) {
  /* each comma- or paren-separated piece of the head: a struct name not followed by `*` */
  size_t i = start;
  while (i < brace) {
    if (!is_ident(text[i])) { i++; continue; }
    size_t s = i;
    while (i < brace && is_ident(text[i])) i++;
    if (!name_get(structs, text + s, i - s)) continue;
    size_t j = i;
    while (j < brace && (text[j] == ' ' || text[j] == '\t')) j++;
    if (j < brace && text[j] != '*' && text[j] != ')' && text[j] != ',') return true;
  }
  return false;
}

/* ---- the split ---- */

typedef struct {
  size_t item;      /* index in items */
  size_t line_item; /* the #line just before it, or (size_t)-1 */
  size_t name_start, name_length;
  size_t size;
  size_t group_size; /* the size of its group, kept on the group's first member */
  int part;
  bool external;
  bool reachable;  /* named from what is emitted: an unreached body is left out, as one file does */
  size_t* callees; /* the moved functions its body names */
  size_t callee_count, callee_cap;
} Moved;

static char* read_all(const char* path, size_t* length) {
  FILE* file = fopen(path, "rb");
  if (!file) return NULL;
  fseek(file, 0, SEEK_END);
  long size = ftell(file);
  fseek(file, 0, SEEK_SET);
  char* text = malloc((size_t)size + 1);
  size_t got = fread(text, 1, (size_t)size, file);
  fclose(file);
  text[got] = '\0';
  *length = got;
  return text;
}

/* The first letters and the lengths of the moved functions' names (set before the scans) */
static bool g_name_first[256];
static size_t g_name_min = 1, g_name_max = (size_t)-1;

/* Calls `found(index, data)` for each name in [start, end) that is a moved function */
static void each_moved_name(const char* text, size_t start, size_t end, NameSet* moved_names,
                            void (*found)(size_t index, void* data), void* data) {
  size_t i = start;
  while (i < end) {
    if (!is_ident(text[i]) || (text[i] >= '0' && text[i] <= '9')) {
      if (text[i] == '"' || text[i] == '\'') {
        char quote = text[i];
        i++;
        while (i < end && text[i] != quote) { if (text[i] == '\\') i++; i++; }
      }
      i++;
      continue;
    }
    size_t s = i;
    while (i < end && is_ident(text[i])) i++;
    /* (only an identifier that could be a moved function's name is looked up) */
    if (!g_name_first[(unsigned char)text[s]] || i - s < g_name_min || i - s > g_name_max) continue;
    NameSlot* slot = name_get(moved_names, text + s, i - s);
    if (slot) found((size_t)slot->value, data);
  }
}

typedef struct {
  Moved* moved;
  size_t* queue;
  size_t queued;
  size_t from; /* the body being read, for its callee list */
} Reach;

static void reach_root(size_t index, void* data) {
  Reach* reach = data;
  Moved* m = &reach->moved[index];
  m->external = true;
  if (!m->reachable) { m->reachable = true; reach->queue[reach->queued++] = index; }
}

static void reach_callee(size_t index, void* data) {
  Reach* reach = data;
  Moved* from = &reach->moved[reach->from];
  if (from->callee_count == from->callee_cap) {
    from->callee_cap = from->callee_cap ? from->callee_cap * 2 : 8;
    from->callees = realloc(from->callees, from->callee_cap * sizeof(size_t));
  }
  from->callees[from->callee_count++] = index;
  Moved* m = &reach->moved[index];
  if (!m->reachable) { m->reachable = true; reach->queue[reach->queued++] = index; }
}

/* The macros of `text` whose definition says `static` or `inline` (`RAE_F4_INLINE`), into `macros` */
static void static_macros(const char* text, const Items* items, NameSet* macros) {
  for (size_t k = 0; k < items->count; k++) {
    const Item* item = &items->items[k];
    if (item->kind != ITEM_PP) continue;
    size_t i = item->start + 1;
    while (i < item->end && (text[i] == ' ' || text[i] == '\t')) i++;
    if (!starts_word(text, item->end, i, "define")) continue;
    i += 6;
    while (i < item->end && (text[i] == ' ' || text[i] == '\t')) i++;
    size_t name = i;
    while (i < item->end && is_ident(text[i])) i++;
    if (i > name && (has_word(text, i, item->end, "static") || has_word(text, i, item->end, "inline")))
      name_put(macros, text + name, i - name, 0);
  }
}

/* Whether the head [start, end) makes a function static or inline, also through such a macro */
static bool head_is_local(const char* text, size_t start, size_t end, NameSet* macros) {
  if (has_word(text, start, end, "static") || has_word(text, start, end, "inline")) return true;
  size_t i = start;
  while (i < end) {
    if (!is_ident(text[i])) { i++; continue; }
    size_t s = i;
    while (i < end && is_ident(text[i])) i++;
    if (name_get(macros, text + s, i - s)) return true;
  }
  return false;
}

/* Whether the runtime header `path` defines a function that is not static or inline; `macros`
 * holds rae_runtime.h's static/inline macros, and the header's own are added */
static bool header_defines_global_function(const char* path, NameSet* macros) {
  size_t length = 0;
  char* text = read_all(path, &length);
  if (!text) return false;
  Items items = {0};
  scan_items(text, length, &items);
  NameSet own = {0};
  static_macros(text, &items, &own);
  bool found = false;
  for (size_t k = 0; k < items.count && !found; k++) {
    const Item* item = &items.items[k];
    if (item->kind != ITEM_FUNC) continue;
    if (!head_is_local(text, item->start, item->brace, macros) && !head_is_local(text, item->start, item->brace, &own))
      found = true;
  }
  free(own.slots);
  free(items.items);
  free(text);
  return found;
}

static void write_range(FILE* out, const char* text, size_t start, size_t end) {
  fwrite(text + start, 1, end - start, out);
}

/* A body or prototype without its `static` (it is called from another part) */
static void write_without_static(FILE* out, const char* text, size_t start, size_t end) {
  size_t at = static_at(text, start, end);
  if (at == (size_t)-1) { write_range(out, text, start, end); return; }
  write_range(out, text, start, at);
  size_t after = at + 6;
  while (after < end && (text[after] == ' ' || text[after] == '\t')) after++;
  write_range(out, text, after, end);
}

static int compare_by_size(const void* a, const void* b) {
  const Moved* x = *(const Moved* const*)a;
  const Moved* y = *(const Moved* const*)b;
  if (x->group_size != y->group_size) return x->group_size > y->group_size ? -1 : 1;
  return x->item < y->item ? -1 : (x->item > y->item ? 1 : 0);
}

int c_split_write(const char* c_path, const char* runtime_dir, int parts, bool for_lto,
                  char paths[][PATH_MAX]) {
  /* (for ThinLTO: a static function this small that takes or returns a struct by value stays in the
   * header, see head_has_struct_by_value) */
  size_t by_value_bytes = for_lto ? 4000 : 0;
  size_t length = 0;
  /* (the text the emit just wrote, from memory; else the file) */
  const char* emitted = c_output_text(c_path, &length);
  char* owned = emitted ? NULL : read_all(c_path, &length);
  const char* text = emitted ? emitted : owned;
  if (!text) return 0;
  Items items = {0};
  scan_items(text, length, &items);

  /* the bodies that move, and the includes that part 0 alone takes */
  Moved* moved = calloc(items.count + 1, sizeof(Moved));
  size_t moved_count = 0;
  bool* first_only = calloc(items.count + 1, sizeof(bool));
  bool* in_part = calloc(items.count + 1, sizeof(bool)); /* an item written in a part, not the header */
  size_t* moved_of = calloc(items.count + 1, sizeof(size_t));
  NameSet moved_names = {0};
  size_t total = 0;
  NameSet structs = {0};
  if (by_value_bytes) struct_names(text, &items, &structs);
  /* (the static/inline macros of rae_runtime.h, which every runtime header can use) */
  NameSet runtime_macros = {0};
  char* runtime_text = NULL;
  {
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/rae_runtime.h", runtime_dir);
    size_t runtime_length = 0;
    runtime_text = read_all(path, &runtime_length);
    if (runtime_text) {
      Items runtime_items = {0};
      scan_items(runtime_text, runtime_length, &runtime_items);
      static_macros(runtime_text, &runtime_items, &runtime_macros);
      free(runtime_items.items);
    }
  }
  for (size_t k = 0; k < items.count; k++) {
    const Item* item = &items.items[k];
    moved_of[k] = (size_t)-1;
    if (item->kind == ITEM_PP) {
      const char* line = text + item->start;
      if (strncmp(line, "#include \"", 10) == 0 && strncmp(line, "#include \"rae_runtime.h\"", 24) != 0) {
        const char* close = memchr(line + 10, '"', item->end - item->start - 10);
        if (close) {
          char path[PATH_MAX];
          snprintf(path, sizeof path, "%s/%.*s", runtime_dir, (int)(close - line - 10), line + 10);
          if (header_defines_global_function(path, &runtime_macros)) first_only[k] = true;
        }
      }
      continue;
    }
    if (item->kind != ITEM_FUNC || item->conditional) continue;
    if (has_word(text, item->start, item->brace, "inline")) continue;
    size_t name_start, name_length;
    if (!function_name(text, item->start, item->brace, &name_start, &name_length)) continue;
    bool is_static = static_at(text, item->start, item->brace) != (size_t)-1;
    if (is_static && !memchr(text + item->start, '\n', item->end - item->start)) continue;
    /* (for ThinLTO: a small static function with a struct by value is compiled in every part) */
    if (is_static && item->end - item->start < by_value_bytes
        && head_has_struct_by_value(text, item->start, item->brace, &structs)) continue;
    Moved* m = &moved[moved_count];
    m->item = k;
    m->line_item = (size_t)-1;
    /* (its Rae line goes with it; the C file's own `#line N "<c>"` does not: it names this build's
     * file, a new one on every rae run, and its number moves with every edit above it) */
    if (k > 0 && items.items[k - 1].kind == ITEM_PP && strncmp(text + items.items[k - 1].start, "#line ", 6) == 0) {
      const Item* line = &items.items[k - 1];
      const char* end = text + line->end;
      while (end > text + line->start && (end[-1] == '\n' || end[-1] == ' ')) end--;
      if (end - text - line->start > 5 && memcmp(end - 5, ".rae\"", 5) == 0) {
        m->line_item = k - 1;
        in_part[k - 1] = true;
      }
    }
    m->name_start = name_start;
    m->name_length = name_length;
    m->size = item->end - item->start;
    m->external = !is_static;
    total += m->size;
    in_part[k] = true;
    moved_of[k] = moved_count;
    name_put(&moved_names, text + name_start, name_length, (int)moved_count);
    moved_count++;
  }
  (void)total;

  memset(g_name_first, 0, sizeof g_name_first);
  g_name_min = (size_t)-1;
  g_name_max = 0;
  for (size_t i = 0; i < moved_count; i++) {
    g_name_first[(unsigned char)text[moved[i].name_start]] = true;
    if (moved[i].name_length < g_name_min) g_name_min = moved[i].name_length;
    if (moved[i].name_length > g_name_max) g_name_max = moved[i].name_length;
  }

  /* what is reached: from the functions that are not static, from what stays in the header and from
   * the runtime headers (their macros call generated functions), through every body reached */
  Reach reach = { moved, malloc((moved_count + 1) * sizeof(size_t)), 0, 0 };
  for (size_t i = 0; i < moved_count; i++) {
    if (moved[i].external) { moved[i].reachable = true; reach.queue[reach.queued++] = i; }
  }
  for (size_t k = 0; k < items.count; k++) {
    if (in_part[k] || items.items[k].kind == ITEM_PP) continue;
    const Item* item = &items.items[k];
    size_t name_start, name_length;
    if (item->kind == ITEM_DECL && function_name(text, item->start, item->end, &name_start, &name_length)
        && name_get(&moved_names, text + name_start, name_length)) continue; /* its own prototype */
    each_moved_name(text, item->start, item->end, &moved_names, reach_root, &reach);
  }
  DIR* dir = opendir(runtime_dir);
  if (dir) {
    struct dirent* entry;
    while ((entry = readdir(dir)) != NULL) {
      size_t n = strlen(entry->d_name);
      if (n < 3 || strcmp(entry->d_name + n - 2, ".h") != 0) continue;
      char path[PATH_MAX];
      snprintf(path, sizeof path, "%s/%s", runtime_dir, entry->d_name);
      size_t header_length = 0;
      char* header = read_all(path, &header_length);
      if (!header) continue;
      each_moved_name(header, 0, header_length, &moved_names, reach_root, &reach);
      free(header);
    }
    closedir(dir);
  }
  for (size_t at = 0; at < reach.queued; at++) {
    reach.from = reach.queue[at];
    const Item* item = &items.items[moved[reach.from].item];
    each_moved_name(text, item->brace, item->end, &moved_names, reach_callee, &reach);
  }

  /* For ThinLTO, a function only one other function calls goes into that one's part: in one file
   * the C compiler inlines such a static function into its one caller whatever its size, and in
   * another part, called from outside, it would not (solveSphericalJoint into solveJoint: 136's
   * joint_grid scene was 31 % slower without this). Groups of such functions are kept together. */
  size_t* group = malloc((moved_count + 1) * sizeof(size_t));
  for (size_t i = 0; i < moved_count; i++) group[i] = i;
  if (for_lto) {
    size_t* callers = calloc(moved_count + 1, sizeof(size_t));
    size_t* only_caller = calloc(moved_count + 1, sizeof(size_t));
    size_t* seen_from = malloc((moved_count + 1) * sizeof(size_t));
    for (size_t i = 0; i < moved_count; i++) seen_from[i] = (size_t)-1;
    for (size_t i = 0; i < moved_count; i++) {
      for (size_t c = 0; c < moved[i].callee_count; c++) {
        size_t callee = moved[i].callees[c];
        if (callee == i || seen_from[callee] == i) continue;
        seen_from[callee] = i;
        callers[callee]++;
        only_caller[callee] = i;
      }
    }
    for (size_t i = 0; i < moved_count; i++) {
      if (!moved[i].reachable || moved[i].external || callers[i] != 1) continue;
      /* (union: the root of this one's group joins the root of its caller's) */
      size_t a_root = i, b_root = only_caller[i];
      while (group[a_root] != a_root) a_root = group[a_root];
      while (group[b_root] != b_root) b_root = group[b_root];
      if (a_root != b_root) group[a_root] = b_root;
    }
    free(callers);
    free(only_caller);
    free(seen_from);
  }
  for (size_t i = 0; i < moved_count; i++) {
    size_t root = i;
    while (group[root] != root) root = group[root];
    group[i] = root;
    if (root != i) moved[root].group_size += moved[i].size;
  }
  for (size_t i = 0; i < moved_count; i++) moved[i].group_size += group[i] == i ? moved[i].size : 0;

  /* the parts: the groups, largest first, into the least filled */
  Moved** order = malloc((moved_count + 1) * sizeof(Moved*));
  size_t reached = 0;
  for (size_t i = 0; i < moved_count; i++) if (moved[i].reachable && group[i] == i) order[reached++] = &moved[i];
  size_t* filled = calloc((size_t)parts, sizeof(size_t));
  qsort(order, reached, sizeof(Moved*), compare_by_size);
  if (for_lto) {
    /* (a release build: the groups balanced by size, largest first into the least filled. Choosing
     * parts by a hash, as dev builds do, made the first build 30 % slower at -O2, and after an edit
     * the ThinLTO link, which runs again for every part that imports from the changed one, was
     * most of the rebuild anyway) */
    for (size_t i = 0; i < reached; i++) {
      int least = 0;
      for (int p = 1; p < parts; p++) if (filled[p] < filled[least]) least = p;
      order[i]->part = least;
      filled[least] += order[i]->group_size;
    }
  } else {
    /* A dev build's part is chosen by a hash of the Rae file of the #line before the function (of
     * its name, for code the compiler makes up), so the same function goes to the same part from
     * build to build and a module's functions stay together: an edit of one module's body changes
     * one part, and the others come from the object cache (c_split_compile) */
    for (size_t i = 0; i < reached; i++) {
      const Moved* m = order[i];
      const char* key = text + m->name_start;
      size_t key_length = m->name_length;
      if (m->line_item != (size_t)-1) {
        const Item* line = &items.items[m->line_item];
        const char* quote = memchr(text + line->start, '"', line->end - line->start);
        const char* close = quote ? memchr(quote + 1, '"', (size_t)(text + line->end - quote - 1)) : NULL;
        if (close) { key = quote + 1; key_length = (size_t)(close - quote - 1); }
      }
      order[i]->part = (int)(name_hash(key, key_length) % (uint64_t)parts);
      filled[order[i]->part] += m->group_size;
    }
  }
  for (size_t i = 0; i < moved_count; i++) moved[i].part = moved[group[i]].part;
  /* a function another part calls is not static */
  for (size_t i = 0; i < moved_count; i++) {
    for (size_t c = 0; c < moved[i].callee_count; c++) {
      Moved* callee = &moved[moved[i].callees[c]];
      if (callee->part != moved[i].part) callee->external = true;
    }
  }

  /* the header */
  char header_path[PATH_MAX];
  snprintf(header_path, sizeof header_path, "%s.h", c_path);
  const char* header_name = strrchr(header_path, '/');
  header_name = header_name ? header_name + 1 : header_path;
  FILE* out = fopen(header_path, "wb");
  bool ok = out != NULL;
  if (out) setvbuf(out, NULL, _IOFBF, 1 << 20);
  if (out) {
    fprintf(out, "#ifndef RAE_SPLIT_HEADER\n#define RAE_SPLIT_HEADER\n");
    for (size_t k = 0; k < items.count; k++) {
      const Item* item = &items.items[k];
      if (first_only[k]) continue;
      if (in_part[k] && item->kind == ITEM_PP) continue; /* (a moved body's #line goes with it) */
      /* (the C file's own `#line N "<c>"`: its numbers move with every edit, and the header's lines
       * are the header's) */
      if (item->kind == ITEM_PP && strncmp(text + item->start, "#line ", 6) == 0) {
        const char* end = text + item->end;
        while (end > text + item->start && (end[-1] == '\n' || end[-1] == ' ')) end--;
        if (!(end - text - item->start > 5 && memcmp(end - 5, ".rae\"", 5) == 0)) continue;
      }
      if (moved_of[k] != (size_t)-1) {
        const Moved* m = &moved[moved_of[k]];
        if (m->external) write_without_static(out, text, item->start, item->brace);
        else write_range(out, text, item->start, item->brace);
        fputs(";\n", out);
        continue;
      }
      size_t name_start, name_length;
      NameSlot* slot = NULL;
      if (item->kind == ITEM_DECL && function_name(text, item->start, item->end, &name_start, &name_length))
        slot = name_get(&moved_names, text + name_start, name_length);
      if (slot && moved[slot->value].external) write_without_static(out, text, item->start, item->end);
      else write_range(out, text, item->start, item->end);
      if (item->kind != ITEM_PP) fputc('\n', out);
    }
    fprintf(out, "#endif\n");
    ok = fclose(out) == 0;
  }

  /* the parts, each body in file order */
  for (int p = 0; p < parts && ok; p++) {
    snprintf(paths[p], PATH_MAX, "%s.%d.c", c_path, p);
    FILE* part = fopen(paths[p], "wb");
    if (!part) { ok = false; break; }
    setvbuf(part, NULL, _IOFBF, 1 << 20);
    fprintf(part, "#include \"%s\"\n", header_name);
    if (p == 0) {
      for (size_t k = 0; k < items.count; k++) {
        if (first_only[k]) write_range(part, text, items.items[k].start, items.items[k].end);
      }
    }
    for (size_t i = 0; i < moved_count; i++) {
      const Moved* m = &moved[i];
      if (m->part != p || !m->reachable) continue;
      const Item* item = &items.items[m->item];
      if (m->line_item != (size_t)-1) {
        const Item* line = &items.items[m->line_item];
        write_range(part, text, line->start, line->end);
      }
      if (m->external) write_without_static(part, text, item->start, item->end);
      else write_range(part, text, item->start, item->end);
      fputc('\n', part);
    }
    ok = fclose(part) == 0;
  }

  for (size_t i = 0; i < moved_count; i++) free(moved[i].callees);
  free(reach.queue);
  free(group);
  free(order);
  free(filled);
  free(moved);
  free(moved_of);
  free(first_only);
  free(in_part);
  free(moved_names.slots);
  free(runtime_macros.slots);
  free(structs.slots);
  free(runtime_text);
  free(items.items);
  free(owned);
  return ok ? parts : 0;
}

int c_split_parts_for(const char* c_path, bool dev, bool thin_lto) {
  if (!dev && !thin_lto) return 1;
  long min_bytes = 2000000;
  const char* min_env = getenv("RAE_C_SPLIT_MIN_BYTES");
  if (min_env && *min_env) min_bytes = atol(min_env);
  struct stat st;
  if (stat(c_path, &st) != 0 || st.st_size < min_bytes) return 1;
  long cores = sysconf(_SC_NPROCESSORS_ONLN);
  int parts = cores > 8 ? 8 : (cores < 1 ? 1 : (int)cores);
  const char* parts_env = getenv("RAE_C_PARTS");
  if (parts_env && *parts_env) parts = atoi(parts_env);
  if (parts > C_SPLIT_MAX_PARTS) parts = C_SPLIT_MAX_PARTS;
  return parts < 1 ? 1 : parts;
}

bool c_split_run_all(const char* const* commands, int count) {
  pid_t pids[C_SPLIT_MAX_PARTS + 1];
  bool ok = true;
  for (int k = 0; k < count; k++) {
#ifdef _WIN32
    pids[k] = rae_win_spawn_shell(commands[k]);
#else
    pids[k] = fork();
    if (pids[k] == 0) {
      execl("/bin/sh", "sh", "-c", commands[k], (char*)NULL);
      _exit(127);
    }
#endif
    if (pids[k] < 0) ok = false;
  }
  for (int k = 0; k < count; k++) {
    if (pids[k] <= 0) continue;
    int status = 0;
    while (waitpid(pids[k], &status, 0) < 0) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) ok = false;
  }
  return ok;
}

void c_split_debug_info(const char* binary) {
#if defined(__APPLE__)
  pid_t pid = fork();
  if (pid == 0) {
    int quiet = open("/dev/null", 1);
    if (quiet >= 0) { dup2(quiet, 1); dup2(quiet, 2); }
    execl("/usr/bin/dsymutil", "dsymutil", binary, (char*)NULL);
    _exit(127);
  }
  if (pid > 0) {
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {}
  }
#else
  (void)binary;
#endif
}

void c_split_remove(const char* c_path, int parts) {
  char path[PATH_MAX + 16];
  snprintf(path, sizeof path, "%s.h", c_path);
  unlink(path);
  for (int k = 0; k < parts; k++) {
    snprintf(path, sizeof path, "%s.%d.c", c_path, k);
    unlink(path);
    snprintf(path, sizeof path, "%s.%d.c.o", c_path, k);
    unlink(path);
  }
}

/* ---- the parts' object cache ----
 *
 * A rebuild after an edit of one module's body has the same header and the same other parts, so
 * their objects are taken from $XDG_CACHE_HOME/rae/parts/<key>.o (default ~/.cache/rae/parts). The
 * key hashes (FNV-1a, two 64-bit hashes) the compile flags, the bytes of every file in the runtime
 * folder, the header and the part: a different flag, runtime or text is another key. What other
 * headers a part includes (SDL, wgpu, Box3D) is not in the key, as for the runtime cache: delete
 * the folder after changing one of them. The least recently used objects go when it holds more
 * than 600. RAE_C_PART_CACHE=off compiles every part. */

static uint64_t fnv_bytes(uint64_t hash, const void* data, size_t length) {
  const unsigned char* bytes = data;
  for (size_t i = 0; i < length; i++) { hash ^= bytes[i]; hash *= 1099511628211ULL; }
  return hash;
}

/* The hashes of every file directly in `dir`, by name order */
static void hash_folder(const char* dir, uint64_t* first, uint64_t* second) {
  DIR* folder = opendir(dir);
  if (!folder) return;
  char* names[1024];
  size_t count = 0;
  struct dirent* entry;
  while ((entry = readdir(folder)) != NULL && count < 1024) {
    if (entry->d_name[0] != '.') names[count++] = strdup(entry->d_name);
  }
  closedir(folder);
  for (size_t i = 1; i < count; i++) {
    for (size_t j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
      char* swap = names[j]; names[j] = names[j - 1]; names[j - 1] = swap;
    }
  }
  for (size_t i = 0; i < count; i++) {
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", dir, names[i]);
    size_t length = 0;
    char* text = read_all(path, &length);
    *first = fnv_bytes(*first, names[i], strlen(names[i]) + 1);
    *second = fnv_bytes(*second, names[i], strlen(names[i]) + 1);
    if (text) {
      *first = fnv_bytes(*first, text, length);
      *second = fnv_bytes(*second ^ 0x5bd1e995, text, length);
      free(text);
    }
    free(names[i]);
  }
}

static bool copy_file(const char* from, const char* to) {
  size_t length = 0;
  char* data = read_all(from, &length);
  if (!data) return false;
  char temporary[PATH_MAX + 32];
  snprintf(temporary, sizeof temporary, "%s.%d.tmp", to, (int)getpid());
  FILE* out = fopen(temporary, "wb");
  bool ok = out && fwrite(data, 1, length, out) == length;
  if (out) ok = fclose(out) == 0 && ok;
  free(data);
  if (ok) ok = rename(temporary, to) == 0;
  if (!ok) unlink(temporary);
  return ok;
}

static void cache_folder(char* out, size_t cap) {
  const char* xdg = getenv("XDG_CACHE_HOME");
  if (xdg && xdg[0]) snprintf(out, cap, "%s/rae/parts", xdg);
  else {
    const char* home = getenv("HOME");
    snprintf(out, cap, "%s/.cache/rae/parts", home ? home : ".");
  }
}

static void make_folders(const char* path) {
  char partial[PATH_MAX];
  snprintf(partial, sizeof partial, "%s", path);
  for (char* p = partial + 1; *p; p++) {
    if (*p != '/') continue;
    *p = '\0';
    mkdir(partial, 0755);
    *p = '/';
  }
  mkdir(partial, 0755);
}

/* Keeps the 400 most recently used objects once there are more than 600 */
/* Keeps the 4 most recently used precompiled headers (about 14 MB each on 106) */
static void prune_pch(const char* dir) {
  DIR* folder = opendir(dir);
  if (!folder) return;
  char names[64][64];
  time_t used[64];
  size_t count = 0;
  struct dirent* entry;
  while ((entry = readdir(folder)) != NULL && count < 64) {
    size_t n = strlen(entry->d_name);
    if (n < 5 || n >= 64 || strcmp(entry->d_name + n - 4, ".pch") != 0) continue;
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", dir, entry->d_name);
    struct stat st;
    if (stat(path, &st) != 0) continue;
    snprintf(names[count], sizeof names[count], "%s", entry->d_name);
    used[count++] = st.st_mtime;
  }
  closedir(folder);
  while (count > 4) {
    size_t oldest = 0;
    for (size_t i = 1; i < count; i++) if (used[i] < used[oldest]) oldest = i;
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", dir, names[oldest]);
    unlink(path);
    size_t n = strlen(path);
    if (n > 4) { path[n - 4] = '\0'; strcat(path, ".h"); unlink(path); }
    used[oldest] = used[count - 1];
    memcpy(names[oldest], names[count - 1], sizeof names[oldest]);
    count--;
  }
}

static void prune_cache(const char* dir) {
  prune_pch(dir);
  DIR* folder = opendir(dir);
  if (!folder) return;
  typedef struct { char name[64]; time_t used; } Entry;
  Entry* entries = NULL;
  size_t count = 0, cap = 0;
  struct dirent* entry;
  while ((entry = readdir(folder)) != NULL) {
    size_t n = strlen(entry->d_name);
    if (n < 3 || n >= 64 || strcmp(entry->d_name + n - 2, ".o") != 0) continue;
    char path[PATH_MAX];
    snprintf(path, sizeof path, "%s/%s", dir, entry->d_name);
    struct stat st;
    if (stat(path, &st) != 0) continue;
    if (count == cap) { cap = cap ? cap * 2 : 256; entries = realloc(entries, cap * sizeof(Entry)); }
    snprintf(entries[count].name, sizeof entries[count].name, "%s", entry->d_name);
    entries[count].used = st.st_mtime;
    count++;
  }
  closedir(folder);
  if (count > 600) {
    for (size_t i = 1; i < count; i++) {
      for (size_t j = i; j > 0 && entries[j - 1].used < entries[j].used; j--) {
        Entry swap = entries[j]; entries[j] = entries[j - 1]; entries[j - 1] = swap;
      }
    }
    for (size_t i = 400; i < count; i++) {
      char path[PATH_MAX];
      snprintf(path, sizeof path, "%s/%s", dir, entries[i].name);
      unlink(path);
    }
  }
  free(entries);
}

int c_split_compile(const char* const* commands, const char* flags, const char* c_path, const char* runtime_dir,
                    int parts, bool pch_flags, char paths[][PATH_MAX], char objects[][PATH_MAX]) {
  uint64_t pch_first = 0, pch_second = 0;
  for (int k = 0; k < parts; k++) snprintf(objects[k], PATH_MAX, "%s.o", paths[k]);
  const char* setting = getenv("RAE_C_PART_CACHE");
  bool cache = !(setting && strcmp(setting, "off") == 0);
  char dir[PATH_MAX];
  cache_folder(dir, sizeof dir);
  char keys[C_SPLIT_MAX_PARTS][PATH_MAX];
  const char* missing[C_SPLIT_MAX_PARTS];
  int missing_parts[C_SPLIT_MAX_PARTS];
  int missing_count = 0, hits = 0;
  if (cache) {
    make_folders(dir);
    uint64_t base_first = 0xcbf29ce484222325ULL, base_second = 0x84222325cbf29ce4ULL;
    base_first = fnv_bytes(base_first, flags, strlen(flags));
    base_second = fnv_bytes(base_second, flags, strlen(flags));
    hash_folder(runtime_dir, &base_first, &base_second);
    char header_path[PATH_MAX + 4];
    snprintf(header_path, sizeof header_path, "%s.h", c_path);
    size_t header_length = 0;
    char* header = read_all(header_path, &header_length);
    if (header) {
      base_first = fnv_bytes(base_first, header, header_length);
      base_second = fnv_bytes(base_second ^ 0x27d4eb2d, header, header_length);
      free(header);
    }
    pch_first = base_first ^ 0x70636821ULL;
    pch_second = base_second ^ 0x21686370ULL;
    for (int k = 0; k < parts; k++) {
      size_t length = 0;
      char* part = read_all(paths[k], &length);
      uint64_t first = base_first, second = base_second;
      if (part) {
        first = fnv_bytes(first, part, length);
        second = fnv_bytes(second ^ 0x165667b1, part, length);
        free(part);
      }
      snprintf(keys[k], sizeof keys[k], "%s/%016llx%016llx.o", dir, (unsigned long long)first, (unsigned long long)second);
      /* (a hit is linked from the cache itself: the binary's debug map then names an object that
       * stays, so a debugger finds the debug information without a .dSYM) */
      if (access(keys[k], F_OK) == 0) {
        utimes(keys[k], NULL);
        snprintf(objects[k], PATH_MAX, "%s", keys[k]);
        hits++;
        continue;
      }
      missing_parts[missing_count] = k;
      missing[missing_count++] = commands[k];
    }
  } else {
    for (int k = 0; k < parts; k++) { missing_parts[missing_count] = k; missing[missing_count++] = commands[k]; }
  }
  /* A precompiled header, for dev builds with clang (pch_flags): every part reads the same header,
   * 0.33 s of a part's 0.5 s on 106, and a body edit leaves it as it was. It is kept beside the
   * objects, keyed by the same flags, runtime and header; when it is not there it is made as one
   * more job beside the parts, for the builds after this one. A part made with it is the same
   * code. Its validation is off: the header's path is a new temporary folder on every rae run, and
   * the key already holds the header's text. */
  char pch_path[PATH_MAX + 8] = "";
  char pch_command[PATH_MAX * 7] = "";
  static char with_pch[C_SPLIT_MAX_PARTS][PATH_MAX * 7];
  const char* jobs[C_SPLIT_MAX_PARTS + 1];
  int job_count = 0;
  bool make_pch = false;
  if (cache && pch_flags && missing_count > 0) {
    snprintf(pch_path, sizeof pch_path, "%s/%016llx%016llx.pch", dir, (unsigned long long)pch_first,
             (unsigned long long)pch_second);
    bool have_pch = access(pch_path, F_OK) == 0;
    for (int i = 0; i < missing_count; i++) {
      const char* cmd = missing[i];
      const char* files_at = strstr(cmd, " -c ");
      if (have_pch && files_at) {
        snprintf(with_pch[i], sizeof with_pch[i], "%.*s -include-pch %s -Xclang -fno-validate-pch%s",
                 (int)(files_at - cmd), cmd, pch_path, files_at);
        jobs[job_count++] = with_pch[i];
      } else {
        jobs[job_count++] = cmd;
      }
    }
    if (!have_pch) {
      /* (the compile flags only: a link argument, -lX, -L, -framework X, -Wl, or an archive, makes
       * clang see a second input and refuse -o) */
      static char compile_flags[PATH_MAX * 6];
      compile_flags[0] = '\0';
      size_t used = 0;
      char copy[PATH_MAX * 6];
      snprintf(copy, sizeof copy, "%s", flags);
      bool skip_next = false;
      for (char* word = strtok(copy, " "); word; word = strtok(NULL, " ")) {
        if (skip_next) { skip_next = false; continue; }
        size_t n = strlen(word);
        if (strcmp(word, "-framework") == 0) { skip_next = true; continue; }
        if (strncmp(word, "-l", 2) == 0 || strncmp(word, "-L", 2) == 0 || strncmp(word, "-Wl,", 4) == 0) continue;
        if (n > 2 && (strcmp(word + n - 2, ".a") == 0 || strcmp(word + n - 2, ".o") == 0)) continue;
        used += (size_t)snprintf(compile_flags + used, sizeof compile_flags - used, "%s%s", used ? " " : "", word);
      }
      flags = compile_flags;
      /* (made from a copy of the header kept beside it: clang reads the files a precompiled header
       * was made from, and this build's header is in a temporary folder that goes) */
      char header_path[PATH_MAX + 4], kept_header[PATH_MAX + 16];
      snprintf(header_path, sizeof header_path, "%s.h", c_path);
      snprintf(kept_header, sizeof kept_header, "%.*s.h", (int)(strlen(pch_path) - 4), pch_path);
      if (copy_file(header_path, kept_header)) {
        snprintf(pch_command, sizeof pch_command,
                 "(%s -x c-header %s -o %s.%d.tmp 2>/dev/null && mv %s.%d.tmp %s) || rm -f %s.%d.tmp; true",
                 flags, kept_header, pch_path, (int)getpid(), pch_path, (int)getpid(), pch_path, pch_path, (int)getpid());
      } else {
        snprintf(pch_command, sizeof pch_command, "true");
      }
      jobs[job_count++] = pch_command;
      make_pch = true;
    } else {
      utimes(pch_path, NULL);
    }
  } else {
    for (int i = 0; i < missing_count; i++) jobs[job_count++] = missing[i];
  }
  /* (the header's own job always succeeds: the parts do not need it) */
  (void)make_pch;
  if (!c_split_run_all(jobs, job_count)) return -1;
  if (cache) {
    for (int i = 0; i < missing_count; i++) {
      char object[PATH_MAX + 4];
      snprintf(object, sizeof object, "%s.o", paths[missing_parts[i]]);
      if (copy_file(object, keys[missing_parts[i]]))
        snprintf(objects[missing_parts[i]], PATH_MAX, "%s", keys[missing_parts[i]]);
    }
    prune_cache(dir);
  }
  return hits;
}
