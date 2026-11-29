/* dir_listing — a folder's entries read once per build (dir_listing.c) */
#ifndef RAE_DIR_LISTING_H
#define RAE_DIR_LISTING_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
  char* name;
  unsigned char type;  /* the dirent d_type: DT_DIR, DT_REG, or another one that is stat'ed */
} DirListingEntry;

typedef struct {
  char* path;
  DirListingEntry* entries;
  size_t count;
  bool opened;  /* false: the folder could not be opened (no entries) */
} DirListing;

/* The entries of `dir`, in the order readdir gave them; read the first time it is asked for */
const DirListing* dir_listing_get(const char* dir);
/* Whether the entry `name` of `listing` is a folder (want_dir) or a regular file, as stat says */
bool dir_listing_entry_is(const DirListing* listing, const DirListingEntry* entry, bool want_dir);
/* Forget every listing (a new build reads the folders again) */
void dir_listing_reset(void);

#endif
