/* fnc-nx (2026-11-28): Xbox LZX (XMemCompress frames already stripped) for tools/fnc_extract_shaders.py.
 *
 * A shared library over libmspack's lzxd (sdk/thirdparty/libmspack), the same decoder the SDK uses for the XEX:
 *
 *   int fnc_lzx_decode(const unsigned char *in, size_t in_len, unsigned char *out, size_t out_len, int window_bits);
 *
 * returns 0 on success (libmspack's MSPACK_ERR_* otherwise). Built by fnc_extract_shaders.py with the host clang:
 *   clang -O2 -shared -I<libmspack>/mspack -o lzxdec.dll lzxdec.c <libmspack>/mspack/lzxd.c
 */
#include <stdlib.h>
#include <string.h>

#include <sys/types.h>

#include "mspack.h"  // before lzx.h: it defines off_t's users
#include "lzx.h"

#if defined(_WIN32)
#define FNC_EXPORT __declspec(dllexport)
#else
#define FNC_EXPORT __attribute__((visibility("default")))
#endif

struct mem_file {
  unsigned char *buf;
  size_t len, pos;
};

static int mem_read(struct mspack_file *file, void *buffer, int bytes) {
  struct mem_file *m = (struct mem_file *)file;
  size_t n = m->len - m->pos;
  if ((size_t)bytes < n) n = (size_t)bytes;
  memcpy(buffer, m->buf + m->pos, n);
  m->pos += n;
  return (int)n;
}

static int mem_write(struct mspack_file *file, void *buffer, int bytes) {
  struct mem_file *m = (struct mem_file *)file;
  size_t n = m->len - m->pos;
  if ((size_t)bytes < n) n = (size_t)bytes;
  memcpy(m->buf + m->pos, buffer, n);
  m->pos += n;
  return (int)n;
}

static void *mem_alloc(struct mspack_system *self, size_t bytes) {
  (void)self;
  return malloc(bytes);
}

static void mem_free(void *ptr) { free(ptr); }

static void mem_copy(void *src, void *dest, size_t bytes) { memmove(dest, src, bytes); }

FNC_EXPORT int fnc_lzx_decode(const unsigned char *in, size_t in_len, unsigned char *out, size_t out_len,
                              int window_bits) {
  struct mspack_system sys;
  memset(&sys, 0, sizeof(sys));
  sys.read = mem_read;
  sys.write = mem_write;
  sys.alloc = mem_alloc;
  sys.free = mem_free;
  sys.copy = mem_copy;
  struct mem_file src = {(unsigned char *)in, in_len, 0};
  struct mem_file dst = {out, out_len, 0};
  struct lzxd_stream *lzx = lzxd_init(&sys, (struct mspack_file *)&src, (struct mspack_file *)&dst, window_bits, 0,
                                      0x8000, (off_t)out_len, 0);
  if (!lzx) return MSPACK_ERR_NOMEMORY;
  int result = lzxd_decompress(lzx, (off_t)out_len);
  lzxd_free(lzx);
  return result;
}
