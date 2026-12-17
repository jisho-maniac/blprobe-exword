#include <stddef.h>
int strncmp(const char *a, const char *b, size_t n){
    while (n && *a && *a == *b) { a++; b++; n--; }
    if (n == 0) return 0;
    return (unsigned char)*a - (unsigned char)*b;
}
void *memmove(void *dst, const void *src, size_t n){
    unsigned char *d = dst; const unsigned char *s = src;
    if (d < s) { while (n--) *d++ = *s++; }
    else { d += n; s += n; while (n--) *--d = *--s; }
    return dst;
}
int abs(int x){ return x < 0 ? -x : x; }
long labs(long x){ return x < 0 ? -x : x; }
/* gcc -O3 emits a call to abort() for paths it proves unreachable
 * in this sample; the bundled libc has none. Trap in place. */
void abort(void){ for (;;) { } }
/* logger.c is excluded (it writes files; BLProbe is read-only),
 * but memmgr_print_stats references log_write. Without
 * --gc-sections that reference must resolve. This no-op stub
 * is never called: nothing in BLProbe calls
 * memmgr_print_stats or log_write. */
void log_write(const char *format, ...){ (void)format; }
