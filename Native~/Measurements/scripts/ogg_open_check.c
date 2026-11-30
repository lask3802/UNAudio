/* Opens an Ogg Vorbis file with the vendored stb_vorbis and reports how that went.
 *   cc -O2 -DNDEBUG -w -I<dir holding stb_vorbis.c> ogg_open_check.c -lm -o check
 *   ./check <file.ogg>
 * A crash shows as the shell's exit status (139 SIGSEGV, 134 SIGABRT). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_MAX_CHANNELS 8
#include "stb_vorbis.c"

int main(int argc, char** argv) {
    FILE* fp = fopen(argv[1], "rb");
    long n, peak = 0;
    unsigned char* d;
    int err = 0;
    stb_vorbis* v;
    struct timespec t0, t1;
    char line[256];
    FILE* st;
    (void)argc;
    if (!fp) return 2;
    fseek(fp, 0, SEEK_END);
    n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    d = (unsigned char*)malloc((size_t)n);
    if (fread(d, 1, (size_t)n, fp) != (size_t)n) return 2;
    fclose(fp);
    crc32_init();
    clock_gettime(CLOCK_MONOTONIC, &t0);
    v = stb_vorbis_open_memory(d, (int)n, &err, NULL);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    st = fopen("/proc/self/status", "r");
    while (st && fgets(line, sizeof line, st))
        if (!strncmp(line, "VmHWM:", 6)) peak = atol(line + 6);
    if (st) fclose(st);
    printf("opened=%d error=%d open_ms=%.1f peak_rss_kb=%ld\n", v != NULL, err,
           (t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6, peak);
    if (v) stb_vorbis_close(v);
    free(d);
    return 0;
}
