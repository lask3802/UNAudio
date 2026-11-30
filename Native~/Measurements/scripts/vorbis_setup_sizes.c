/* What the setup header of an Ogg Vorbis file makes the vendored stb_vorbis allocate: the bytes
 * counted against UNAUDIO_SETUP_BYTES (codebooks, floors, residues, mappings and the decoder's
 * own buffers; not the comment header). Used by vorbis_setup_sizes.sh.
 *   cc -O2 -DNDEBUG -w -I<Native~/ThirdParty> vorbis_setup_sizes.c -lm -o sizes
 *   ./sizes <file.ogg>...      one line per file that opens, then a summary */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_VORBIS_NO_STDIO
#define STB_VORBIS_MAX_CHANNELS 8
#include "stb_vorbis.c"

int main(int argc, char** argv) {
    int a, opened = 0, failed = 0;
    unsigned largest = 0, largestBook = 0, mostEntries = 0;
    const char* largestFile = "";
    crc32_init();
    for (a = 1; a < argc; ++a) {
        FILE* fp = fopen(argv[a], "rb");
        long n;
        unsigned char* d;
        int err = 0, i;
        unsigned used, entries = 0, book = 0;
        stb_vorbis* v;
        if (!fp) return 2;
        fseek(fp, 0, SEEK_END);
        n = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        d = (unsigned char*)malloc((size_t)n);
        if (fread(d, 1, (size_t)n, fp) != (size_t)n) return 2;
        fclose(fp);
        v = stb_vorbis_open_memory(d, (int)n, &err, NULL);
        if (!v) {
            ++failed;
            free(d);
            continue;
        }
        ++opened;
        used = UNAUDIO_SETUP_BYTES - v->unaudio_setup_left;
        for (i = 0; i < v->codebook_count; ++i) {
            entries += (unsigned)v->codebooks[i].entries;
            if ((unsigned)v->codebooks[i].entries > book) book = (unsigned)v->codebooks[i].entries;
        }
        printf("file=%s channels=%d blocksize=%d codebooks=%d entries=%u largest_codebook=%u setup_bytes=%u\n",
               strrchr(argv[a], '/') ? strrchr(argv[a], '/') + 1 : argv[a], v->channels, v->blocksize_1,
               v->codebook_count, entries, book, used);
        if (used > largest) {
            largest = used;
            largestFile = argv[a];
        }
        if (book > largestBook) largestBook = book;
        if (entries > mostEntries) mostEntries = entries;
        stb_vorbis_close(v);
        free(d);
    }
    printf("summary opened=%d not_opened=%d largest_codebook_entries=%u most_entries_in_one_stream=%u "
           "largest_setup_bytes=%u limit_bytes=%d limit_over_largest=%.1f largest_in=%s\n",
           opened, failed, largestBook, mostEntries, largest, UNAUDIO_SETUP_BYTES,
           largest ? (double)UNAUDIO_SETUP_BYTES / largest : 0.0,
           strrchr(largestFile, '/') ? strrchr(largestFile, '/') + 1 : largestFile);
    return 0;
}
