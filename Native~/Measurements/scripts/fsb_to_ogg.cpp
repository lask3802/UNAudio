// Writes the Ogg Vorbis stream UNAudio rebuilds from an FSB5 Vorbis bank (banks of other
// codecs are skipped). Used by codebook_sizes.sh.
//   g++ -std=gnu++17 -O2 -INative~/Source -INative~/Include fsb_to_ogg.cpp build/libunaudio_core.a -lasound -ldl -lpthread -o fsb_to_ogg
//   ./fsb_to_ogg <out dir> <bank.fsb>...
#include "Decode/Fsb.h"

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    int written = 0;
    for (int a = 2; a < argc; ++a) {
        std::vector<uint8_t> in, out;
        if (FILE* f = std::fopen(argv[a], "rb")) {
            std::fseek(f, 0, SEEK_END);
            const long n = std::ftell(f);
            std::fseek(f, 0, SEEK_SET);
            in.resize(n > 0 ? size_t(n) : 0);
            if (!in.empty() && std::fread(in.data(), 1, in.size(), f) != in.size()) in.clear();
            std::fclose(f);
        }
        if (in.empty() || una::ConvertFsb5(in.data(), in.size(), out) != 1 || out.size() < 4 || out[0] != 'O') continue;
        std::string name = argv[a];
        name = name.substr(name.find_last_of('/') + 1);
        const std::string path = std::string(argv[1]) + "/" + name + ".ogg";
        if (FILE* f = std::fopen(path.c_str(), "wb")) {
            std::fwrite(out.data(), 1, out.size(), f);
            std::fclose(f);
            ++written;
        }
    }
    std::printf("%d\n", written);
    return 0;
}
