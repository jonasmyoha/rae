/* dir_listing — a folder's entries read once per build.
 *
 * Every import is checked against the spelling on disk (import_case.c) and every module folder
 * lookup asks whether a name is spelled exactly so (module_folder.c), and each opened and read
 * the folder again: on 136_walker_character about a fifth of the compiler's samples were in
 * opendir and readdir of the same few folders. A listing is kept per folder path for the build,
 * in readdir's order, so a scan of it gives the same answer as the readdir loop it replaces.
 * module_graph_build starts each build with dir_listing_reset. */
#include "dir_listing.h"

#include <dirent.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef struct {
  DirListing* slots;  /* open addressing by path; a NULL path is empty */
  size_t cap;
  size_t count;
} DirListings;

static DirListings g_listings;

static uint64_t path_hash(const char* path) {
  uint64_t hash = 0xcbf29ce484222325ULL;
  for (const unsigned char* c = (const unsigned char*)path; *c; c++) {
    hash ^= *c;
    hash *= 1099511628211ULL;
  }
  return hash;
}

static void listing_free(DirListing* listing) {
  for (size_t i = 0; i < listing->count; i++) free(listing->entries[i].name);
  free(listing->entries);
  free(listing->path);
  memset(listing, 0, sizeof *listing);
}

void dir_listing_reset(void) {
  for (size_t i = 0; i < g_listings.cap; i++) {
    if (g_listings.slots[i].path) listing_free(&g_listings.slots[i]);
  }
  free(g_listings.slots);
  memset(&g_listings, 0, sizeof g_listings);
}

static DirListing* slot_for(DirListing* slots, size_t cap, const char* path) {
  size_t mask = cap - 1;
  for (size_t i = (size_t)path_hash(path) & mask;; i = (i + 1) & mask) {
    if (!slots[i].path || strcmp(slots[i].path, path) == 0) return &slots[i];
  }
}

static void grow(void) {
  size_t cap = g_listings.cap ? g_listings.cap * 2 : 256;
  DirListing* slots = calloc(cap, sizeof *slots);
  for (size_t i = 0; i < g_listings.cap; i++) {
    if (g_listings.slots[i].path) *slot_for(slots, cap, g_listings.slots[i].path) = g_listings.slots[i];
  }
  free(g_listings.slots);
  g_listings.slots = slots;
  g_listings.cap = cap;
}

const DirListing* dir_listing_get(const char* dir) {
  if ((g_listings.count + 1) * 2 > g_listings.cap) grow();
  DirListing* listing = slot_for(g_listings.slots, g_listings.cap, dir);
  if (listing->path) return listing;
  listing->path = strdup(dir);
  g_listings.count++;
  DIR* handle = opendir(dir);
  if (!handle) return listing;
  listing->opened = true;
  size_t cap = 0;
  struct dirent* entry;
  while ((entry = readdir(handle)) != NULL) {
    if (listing->count == cap) {
      cap = cap ? cap * 2 : 32;
      listing->entries = realloc(listing->entries, cap * sizeof *listing->entries);
    }
    listing->entries[listing->count].name = strdup(entry->d_name);
#ifdef _WIN32
    listing->entries[listing->count].type = DT_UNKNOWN;  /* MinGW's dirent has no d_type */
#else
    listing->entries[listing->count].type = entry->d_type;
#endif
    listing->count++;
  }
  closedir(handle);
  return listing;
}

bool dir_listing_entry_is(const DirListing* listing, const DirListingEntry* entry, bool want_dir) {
  if (entry->type == DT_DIR) return want_dir;
  if (entry->type == DT_REG) return !want_dir;
  /* a link or an unknown type: what it points at */
  char full[PATH_MAX];
  snprintf(full, sizeof full, "%s/%s", listing->path, entry->name);
  struct stat st;
  if (stat(full, &st) != 0) return false;
  return want_dir ? S_ISDIR(st.st_mode) : S_ISREG(st.st_mode);
}
