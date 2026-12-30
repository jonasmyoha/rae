/* Platform hashes: ONE call each into the operating system's crypto library,
 * which uses the CPU's hash instructions (ARMv8 SHA1 / x86 SHA-NI). On an M1
 * Max that hashes 16 MB with SHA-1 in 7 ms, against 100 ms for the portable
 * Rae code and 77 ms for the same algorithm in plain C, so where the
 * platform has it, it is the one used (AGENTS.md: the faster native
 * implementation wins; Rae is the portable fallback).
 *
 * Platform reason: an OS library call (CommonCrypto on Apple). The choice of
 * path is Rae's: lib/crypto/Sha1.rae declares this binding only under
 * `when hasCommonCrypto` (docs/platform-conditional-code.md), so other
 * platforms never reference it and need no stub. Included by
 * rae_runtime.c. */

#if defined(__APPLE__) && !defined(__wasm__) && !defined(__EMSCRIPTEN__)
#include <CommonCrypto/CommonDigest.h>

/* SHA-1 of `count` bytes of `bytes` from `offset` into the 20 bytes at
 * `digest`: 1, or -1 for an input CommonCrypto cannot take (over 4 GB) */
int64_t rae_ext_Sha1_commonCrypto(uint8_t* bytes, int64_t offset, int64_t count, uint8_t* digest) {
  if (count < 0 || count > (int64_t)UINT32_MAX) return -1;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  CC_SHA1(count > 0 ? bytes + offset : (const void*)"", (CC_LONG)count, digest);
#pragma clang diagnostic pop
  return 1;
}

/* SHA-256 over a message given in pieces (lib/crypto/Sha256.rae's
 * Sha256Stream): begin gives a context, add takes `count` bytes of `bytes`
 * from `offset`, finish writes the 32 bytes at `digest` and frees the
 * context. begin gives 0, and add and finish -1, when the library refuses. */
int64_t rae_ext_Sha256_begin(void) {
  CC_SHA256_CTX* context = malloc(sizeof *context);
  if (context) CC_SHA256_Init(context);
  return (int64_t)(intptr_t)context;
}

int64_t rae_ext_Sha256_add(int64_t context, uint8_t* bytes, int64_t offset, int64_t count) {
  if (count < 0 || count > (int64_t)UINT32_MAX) return -1;
  CC_SHA256_Update((CC_SHA256_CTX*)(intptr_t)context, bytes + offset, (CC_LONG)count);
  return 1;
}

int64_t rae_ext_Sha256_finish(int64_t context, uint8_t* digest) {
  CC_SHA256_Final(digest, (CC_SHA256_CTX*)(intptr_t)context);
  free((void*)(intptr_t)context);
  return 1;
}
#elif defined(_WIN32)
/* The same three over Windows' own CNG (bcrypt.dll, found when first used, so
 * no program links it) */
#include <bcrypt.h>

static struct {
  NTSTATUS (WINAPI *create)(BCRYPT_ALG_HANDLE, BCRYPT_HASH_HANDLE*, PUCHAR, ULONG, PUCHAR, ULONG, ULONG);
  NTSTATUS (WINAPI *add)(BCRYPT_HASH_HANDLE, PUCHAR, ULONG, ULONG);
  NTSTATUS (WINAPI *finish)(BCRYPT_HASH_HANDLE, PUCHAR, ULONG, ULONG);
  NTSTATUS (WINAPI *destroy)(BCRYPT_HASH_HANDLE);
  BCRYPT_ALG_HANDLE sha256;
} g_rae_cng;

static void rae_cng_load(void) {
  HMODULE library = LoadLibraryExW(L"bcrypt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!library) return;
  NTSTATUS (WINAPI *openProvider)(BCRYPT_ALG_HANDLE*, LPCWSTR, LPCWSTR, ULONG);
  *(void**)&openProvider = (void*)GetProcAddress(library, "BCryptOpenAlgorithmProvider");
  *(void**)&g_rae_cng.create = (void*)GetProcAddress(library, "BCryptCreateHash");
  *(void**)&g_rae_cng.add = (void*)GetProcAddress(library, "BCryptHashData");
  *(void**)&g_rae_cng.finish = (void*)GetProcAddress(library, "BCryptFinishHash");
  *(void**)&g_rae_cng.destroy = (void*)GetProcAddress(library, "BCryptDestroyHash");
  if (!openProvider || !g_rae_cng.create || !g_rae_cng.add || !g_rae_cng.finish || !g_rae_cng.destroy) return;
  if (openProvider(&g_rae_cng.sha256, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0) g_rae_cng.sha256 = NULL;
}

int64_t rae_ext_Sha256_begin(void) {
  static pthread_once_t once = PTHREAD_ONCE_INIT;
  pthread_once(&once, rae_cng_load);
  BCRYPT_HASH_HANDLE hash = NULL;
  if (!g_rae_cng.sha256 || g_rae_cng.create(g_rae_cng.sha256, &hash, NULL, 0, NULL, 0, 0) < 0) return 0;
  return (int64_t)(intptr_t)hash;
}

int64_t rae_ext_Sha256_add(int64_t context, uint8_t* bytes, int64_t offset, int64_t count) {
  if (count < 0 || count > (int64_t)UINT32_MAX) return -1;
  return g_rae_cng.add((BCRYPT_HASH_HANDLE)(intptr_t)context, bytes + offset, (ULONG)count, 0) < 0 ? -1 : 1;
}

int64_t rae_ext_Sha256_finish(int64_t context, uint8_t* digest) {
  BCRYPT_HASH_HANDLE hash = (BCRYPT_HASH_HANDLE)(intptr_t)context;
  int64_t answer = g_rae_cng.finish(hash, digest, 32, 0) < 0 ? -1 : 1;
  g_rae_cng.destroy(hash);
  return answer;
}
#endif
