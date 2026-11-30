#include "Clip.h"

#include <cstdlib>

namespace una {

Clip::~Clip() {
    std::free(pcm);
    pcm = nullptr;
}

int64_t Clip::Span(int64_t frame, int64_t max, bool& decoded) const {
    const int64_t head = decodedFrames.load(std::memory_order_acquire);
    int64_t end = frame < head ? head : frame;
    decoded = true;
    if (end - frame >= max) return max;
    if (aheadBlocks.load(std::memory_order_acquire) == 0) {
        if (end > frame) return end - frame;
        decoded = false;
        return max;
    }
    // Blocks decoded ahead start on block boundaries, and never in a block the decode in order
    // has begun; so past `end` only whole blocks count.
    int64_t b = end / kDecodeBlock;
    if (end > frame && end % kDecodeBlock != 0) return end - frame;
    if (end > frame || AheadBit(b)) {
        while (b < blockCount && AheadBit(b)) {
            end = (b + 1) * kDecodeBlock;
            if (end - frame >= max) return max;
            ++b;
        }
        return (end < totalFrames ? end : totalFrames) - frame;
    }
    decoded = false;
    do {
        end = (b + 1) * kDecodeBlock;
        if (end - frame >= max) return max;
        ++b;
    } while (b < blockCount && !AheadBit(b));
    return end - frame;
}

void Clip::FreeSource() {
    std::vector<uint8_t>().swap(owned);
    src = nullptr;
    srcSize = 0;
}

} // namespace una
