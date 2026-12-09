/* Allocation sites: where a program's allocations come from (lib/Profile, RAE_PROFILE_ALLOC_SITES;
 * docs/profiling.md). While on, every Nth allocation Rae counts (a String body, a Buffer or List
 * storage, a resize: the same ones rae_ext_rae_mem_alloc_total counts) keeps its call stack in a
 * fixed table; at the end the stacks are grouped, counted, named by dladdr and written to a file,
 * the most frequent first. Sampling, so it costs a stack walk for one allocation in N and nothing
 * when off. Platform reason: backtrace and dladdr (Apple, glibc); elsewhere it says it is not
 * available. */

#if (defined(__APPLE__) || (defined(__linux__) && defined(__GLIBC__))) && !defined(__EMSCRIPTEN__)
#define RAE_ALLOC_SITES_AVAILABLE 1
#include <dlfcn.h>
#include <execinfo.h>
#endif

#define RAE_ALLOC_SITES_DEPTH 24
#define RAE_ALLOC_SITES_MAX 65536

typedef struct {
  void* pc[RAE_ALLOC_SITES_DEPTH];
  int32_t depth;
  int32_t kind; /* 0 a String, 1 a Buffer, 2 a Buffer resized */
} RaeAllocSample;

static RaeAllocSample* g_alloc_samples = NULL;
static _Atomic int64_t g_alloc_sites_every = 0; /* 0: off */
static _Atomic int64_t g_alloc_sites_seen = 0;
static _Atomic int64_t g_alloc_sites_next = 0;
static __thread int t_alloc_sites_inside = 0;

static void rae_alloc_site_take(int kind, int64_t every) {
#ifdef RAE_ALLOC_SITES_AVAILABLE
  if (t_alloc_sites_inside) return;
  int64_t seen = atomic_fetch_add_explicit(&g_alloc_sites_seen, 1, memory_order_relaxed);
  if (seen % every != 0) return;
  int64_t index = atomic_fetch_add_explicit(&g_alloc_sites_next, 1, memory_order_relaxed);
  if (index >= RAE_ALLOC_SITES_MAX) return;
  t_alloc_sites_inside = 1;
  RaeAllocSample* sample = &g_alloc_samples[index];
  sample->depth = (int32_t)backtrace(sample->pc, RAE_ALLOC_SITES_DEPTH);
  sample->kind = kind;
  t_alloc_sites_inside = 0;
#else
  (void)kind;
  (void)every;
#endif
}

/* One allocation Rae counts: sampled while the sites are on (one relaxed load when off) */
static inline void rae_alloc_site_note(int kind) {
  int64_t every = atomic_load_explicit(&g_alloc_sites_every, memory_order_relaxed);
  if (every > 0) rae_alloc_site_take(kind, every);
}

/* Begin keeping the stacks of one allocation in `every`; false where it is not available */
rae_Bool rae_ext_rae_alloc_sites_begin(int64_t every) {
#ifdef RAE_ALLOC_SITES_AVAILABLE
  if (every <= 0) every = 1;
  atomic_store(&g_alloc_sites_every, 0);
  /* The table is made once and kept: a thread that read `every` just before an end may still
   * write its sample after it */
  if (!g_alloc_samples) {
    g_alloc_samples = (RaeAllocSample*)calloc(RAE_ALLOC_SITES_MAX, sizeof(RaeAllocSample));
    if (!g_alloc_samples) return 0;
  }
  atomic_store(&g_alloc_sites_seen, 0);
  atomic_store(&g_alloc_sites_next, 0);
  atomic_store(&g_alloc_sites_every, every);
  return 1;
#else
  (void)every;
  return 0;
#endif
}

#ifdef RAE_ALLOC_SITES_AVAILABLE
static int rae_alloc_sample_compare(const void* a, const void* b) {
  const RaeAllocSample* x = (const RaeAllocSample*)a;
  const RaeAllocSample* y = (const RaeAllocSample*)b;
  if (x->kind != y->kind) return x->kind < y->kind ? -1 : 1;
  if (x->depth != y->depth) return x->depth < y->depth ? -1 : 1;
  return memcmp(x->pc, y->pc, sizeof(void*) * (size_t)x->depth);
}

typedef struct {
  int64_t first;
  int64_t count;
} RaeAllocGroup;

static int rae_alloc_group_compare(const void* a, const void* b) {
  const RaeAllocGroup* x = (const RaeAllocGroup*)a;
  const RaeAllocGroup* y = (const RaeAllocGroup*)b;
  return x->count > y->count ? -1 : (x->count < y->count ? 1 : 0);
}
#endif

/* Stop keeping stacks and write them to `path`, grouped, the most frequent first: a header line
 * "# N allocations seen, M kept, one in E", then per stack "count|kind|caller;its caller;..."
 * (the allocator's own frames left out). The count of a stack times E estimates its
 * allocations. False when it was not on or the file cannot be written. */
rae_Bool rae_ext_rae_alloc_sites_end(rae_String path) {
#ifdef RAE_ALLOC_SITES_AVAILABLE
  int64_t every = atomic_exchange(&g_alloc_sites_every, 0);
  if (every <= 0 || !g_alloc_samples || !path.data) return 0;
  t_alloc_sites_inside = 1;
  int64_t kept = atomic_load(&g_alloc_sites_next);
  if (kept > RAE_ALLOC_SITES_MAX) kept = RAE_ALLOC_SITES_MAX;
  int64_t seen = atomic_load(&g_alloc_sites_seen);
  qsort(g_alloc_samples, (size_t)kept, sizeof(RaeAllocSample), rae_alloc_sample_compare);
  RaeAllocGroup* groups = (RaeAllocGroup*)calloc((size_t)(kept > 0 ? kept : 1), sizeof(RaeAllocGroup));
  FILE* file = fopen((const char*)path.data, "w");
  if (!groups || !file) {
    free(groups);
    if (file) fclose(file);
    t_alloc_sites_inside = 0;
    return 0;
  }
  int64_t groupCount = 0;
  for (int64_t i = 0; i < kept; i++) {
    if (groupCount > 0 &&
        rae_alloc_sample_compare(&g_alloc_samples[groups[groupCount - 1].first], &g_alloc_samples[i]) == 0) {
      groups[groupCount - 1].count++;
    } else {
      groups[groupCount].first = i;
      groups[groupCount].count = 1;
      groupCount++;
    }
  }
  qsort(groups, (size_t)groupCount, sizeof(RaeAllocGroup), rae_alloc_group_compare);
  static const char* kinds[] = {"String", "Buffer", "Buffer resize"};
  fprintf(file, "# %lld allocations seen, %lld kept, one in %lld; %lld stacks\n", (long long)seen,
          (long long)kept, (long long)every, (long long)groupCount);
  for (int64_t g = 0; g < groupCount; g++) {
    const RaeAllocSample* sample = &g_alloc_samples[groups[g].first];
    fprintf(file, "%lld|%s|", (long long)groups[g].count, kinds[sample->kind < 3 ? sample->kind : 0]);
    for (int32_t k = 1; k < sample->depth; k++) {
      Dl_info info;
      if (dladdr(sample->pc[k], &info) && info.dli_sname) {
        /* the sampler's own frames, where they were not inlined */
        if (strncmp(info.dli_sname, "rae_alloc_site", 14) == 0) continue;
        fprintf(file, "%s;", info.dli_sname);
      } else {
        fprintf(file, "%p;", sample->pc[k]);
      }
    }
    fputc('\n', file);
  }
  fclose(file);
  free(groups);
  t_alloc_sites_inside = 0;
  return 1;
#else
  (void)path;
  return 0;
#endif
}
