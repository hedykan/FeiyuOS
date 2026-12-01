#include "sprite_sheet.h"

#include <algorithm>
#include <cstring>

#include "storage.h"

namespace vat::ui {
namespace {

// Layout (little-endian), written by tools/pack_mascot.py.  Versions 1 and 2:
//     0  "VATM", version, frame size 32, state count, colour count
//     8  frames per state [8]
//    16  frame durations in ms, uint16 [8 states][8 frames]
//   144  palette, uint16 RGB565 [64]
//   272  frames, state by state, one palette index per pixel, rows top-down
// Version 2 puts int8 dx, dy per frame [8 states][8 frames] at 272 and the
// frames at 400.  Version 3:
//     0  "VATM", 3, frame size 32, action count, colour count
//     8  palette, uint16 RGB565 [64]
//   136  per action, 28 bytes: name (16, NUL-padded), frame count, flags
//        (bit 0: loop), durations in 10 ms [8], 2 spare
//        then the frames, action by action
constexpr std::size_t kHeaderBytes = 272;
constexpr std::size_t kHeaderV2Bytes = 400;
constexpr std::size_t kV3Head = 136;
constexpr std::size_t kV3Record = 28;
constexpr std::size_t kFrameBytes = SpriteSheet::kSize * SpriteSheet::kSize;
const char* const kV1Names[] = {"idle", "recognize", "understand", "execute", "error"};
const char* const kV2Names[] = {"enter_left", "enter_right", "enter_top", "enter_bottom", "wait"};

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

uint32_t name_hash(const char* s, std::size_t n) {  // FNV-1a
    uint32_t h = 2166136261u;
    for (std::size_t i = 0; i < n && s[i]; ++i) h = (h ^ static_cast<uint8_t>(s[i])) * 16777619u;
    return h;
}

}  // namespace

bool SpriteSheet::open(const char* path) {
    states_ = 0;
    fs::File file = storage::fs().open(path, FILE_READ);
    if (!file) return false;
    const std::size_t size = file.size();
    uint8_t h[kHeaderV2Bytes];
    const std::size_t got = file.read(h, 8);
    if (got < 8 || std::memcmp(h, "VATM", 4) != 0 || h[5] != kSize || h[6] == 0 || h[7] == 0 || h[7] > 64) {
        file.close();
        return false;
    }
    const int version = h[4];
    const int count = h[6];
    std::size_t total = 0;
    if (version == 3) {
        if (count > kMaxStates || file.read(h + 8, kV3Head - 8) != kV3Head - 8) {
            file.close();
            return false;
        }
        for (int c = 0; c < 64; ++c) palette_[c] = le16(h + 8 + c * 2);
        for (int s = 0; s < count; ++s) {
            uint8_t r[kV3Record];
            if (file.read(r, sizeof r) != sizeof r || r[16] == 0 || r[16] > kMaxFrames) {
                file.close();
                return false;
            }
            names_[s] = name_hash(reinterpret_cast<const char*>(r), 16);
            counts_[s] = r[16];
            loops_[s] = r[17] & 1;
            for (int f = 0; f < kMaxFrames; ++f) ticks_[s][f] = r[18 + f];
            first_[s] = total;
            total += counts_[s];
        }
        header_ = kV3Head + count * kV3Record;
    } else if (version == 1 || version == 2) {
        header_ = version == 2 ? kHeaderV2Bytes : kHeaderBytes;
        if (count > 5 || file.read(h + 8, header_ - 8) != header_ - 8) {
            file.close();
            return false;
        }
        for (int s = 0; s < count; ++s) {
            counts_[s] = h[8 + s];
            if (counts_[s] == 0 || counts_[s] > kMaxFrames) {
                file.close();
                return false;
            }
            const char* name = (version == 2 ? kV2Names : kV1Names)[s];
            names_[s] = name_hash(name, strlen(name));
            loops_[s] = true;
            first_[s] = total;
            total += counts_[s];
            for (int f = 0; f < kMaxFrames; ++f) {
                ticks_[s][f] = std::min<int>(255, le16(h + 16 + (s * kMaxFrames + f) * 2) / 10);
                for (int axis = 0; axis < 2; ++axis) {
                    offsets_[s][f][axis] =
                        version == 2 ? static_cast<int8_t>(h[kHeaderBytes + (s * kMaxFrames + f) * 2 + axis]) : 0;
                }
            }
        }
        for (int c = 0; c < 64; ++c) palette_[c] = le16(h + 144 + c * 2);
    } else {
        file.close();
        return false;
    }
    file.close();
    if (size < header_ + total * kFrameBytes) return false;
    path_ = path;
    states_ = count;
    return true;
}

int SpriteSheet::find(const char* name) const {
    const uint32_t h = name_hash(name, strlen(name));
    for (int s = 0; s < states_; ++s) {
        if (names_[s] == h) return s;
    }
    return -1;
}

uint16_t SpriteSheet::duration(int state, int frame) const {
    if (state < 0 || state >= states_ || frame < 0 || frame >= counts_[state]) return 100;
    return std::max<uint16_t>(ticks_[state][frame] * 10, 60);
}

void SpriteSheet::offset(int state, int frame, int& dx, int& dy) const {
    dx = dy = 0;
    if (state < 0 || state >= std::min(states_, kMaxOffsetStates) || frame < 0 || frame >= counts_[state]) return;
    dx = offsets_[state][frame][0];
    dy = offsets_[state][frame][1];
}

bool SpriteSheet::read_state(int state, uint8_t* out, std::size_t capacity) const {
    if (state < 0 || state >= states_) return false;
    const std::size_t bytes = counts_[state] * kFrameBytes;
    if (bytes > capacity) return false;
    fs::File file = storage::fs().open(path_, FILE_READ);
    if (!file) return false;
    const bool ok = file.seek(header_ + first_[state] * kFrameBytes) && file.read(out, bytes) == bytes;
    file.close();
    return ok;
}

bool SpriteSheet::read_frame(int state, int frame, uint8_t* out) const {
    if (state < 0 || state >= states_ || frame < 0 || frame >= counts_[state]) return false;
    fs::File file = storage::fs().open(path_, FILE_READ);
    if (!file) return false;
    const bool ok = file.seek(header_ + (first_[state] + frame) * kFrameBytes) && file.read(out, kFrameBytes) == kFrameBytes;
    file.close();
    return ok;
}

void SpriteSheet::draw(lgfx::LGFXBase& g, const uint8_t* frame, int x, int y, int scale, uint16_t bg) const {
    for (int r = 0; r < kSize; ++r) {
        const uint8_t* row = frame + r * kSize;
        for (int c = 0; c < kSize;) {  // runs of one colour as one rectangle
            const uint8_t index = row[c];
            int run = 1;
            while (c + run < kSize && row[c + run] == index) ++run;
            g.fillRect(x + c * scale, y + r * scale, run * scale, scale, index ? palette_[index] : bg);
            c += run;
        }
    }
}

}  // namespace vat::ui
