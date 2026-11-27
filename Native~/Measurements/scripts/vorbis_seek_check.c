/* Opens an Ogg Vorbis file with the vendored stb_vorbis, seeks once and reads.
 *   cc -O<level> -DNDEBUG -w -I<repo>/Native~/ThirdParty vorbis_seek_check.c -lm -o check
 *   ./check <file.ogg> <target frame>
 * Exits 3 if the seek has not returned after 10 seconds. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_MAX_CHANNELS 8
#include "stb_vorbis.c"

static void on_alarm(int s) {
    static const char m[] = "TIMEOUT: seek did not return\n";
    (void)s;
    if (write(2, m, sizeof(m) - 1)) {}
    _exit(3);
}

int main(int argc, char** argv) {
    FILE* fp = fopen(argv[1], "rb");
    long n;
    unsigned char* d;
    int err = 0, ok, got;
    stb_vorbis* v;
    unsigned len, target;
    static float buf[2][4096];
    float* p[2] = {buf[0], buf[1]};
    if (!fp) return 2;
    fseek(fp, 0, SEEK_END);
    n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    d = (unsigned char*)malloc((size_t)n);
    if (fread(d, 1, (size_t)n, fp) != (size_t)n) return 2;
    fclose(fp);
    crc32_init();
    v = stb_vorbis_open_memory(d, (int)n, &err, NULL);
    if (!v) { printf("open failed %d\n", err); return 1; }
    len = stb_vorbis_stream_length_in_samples(v);
    target = argc > 2 ? (unsigned)strtoul(argv[2], 0, 0) : len / 2;
    signal(SIGALRM, on_alarm);
    alarm(10);
    ok = stb_vorbis_seek(v, target);
    got = stb_vorbis_get_samples_float(v, 2, p, 4096);
    printf("length=%u seek(%u)=%d error=%d read=%d\n", len, target, ok, stb_vorbis_get_error(v), got);
    return 0;
}
