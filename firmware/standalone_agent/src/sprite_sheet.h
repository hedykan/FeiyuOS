#pragma once

#include <M5GFX.h>

#include <cstdint>
#include <vector>

// A packed animation file (tools/pack_mascot.py, "VATM"): states of up to 8
// frames, 32×32 pixels, one palette of up to 64 colours (index 0 transparent).
//   version 1: the corner mascot's five states in a fixed order
//   version 2: the boot screen's five states, each frame with an offset
//   version 3: up to 32 named actions (find() by name), each looping or played once
// The boot screen reads the states it needs into RAM once so its drawing task
// never touches the card; the Agent page's mascot reads one frame at a time.
namespace vat::ui {

class SpriteSheet {
public:
    static constexpr int kSize = 32;
    static constexpr int kMaxStates = 32;
    static constexpr int kMaxFrames = 8;
    static constexpr int kMaxOffsetStates = 8;  // version 2 only

    // Reads the header of `path`; false when missing or not a valid file.
    bool open(const char* path);
    int states() const { return states_; }
    // The state called `name` (version 3; the fixed names of versions 1 and 2), or -1.
    int find(const char* name) const;
    int frames(int state) const { return state >= 0 && state < states_ ? counts_[state] : 0; }
    bool loops(int state) const { return state >= 0 && state < states_ ? loops_[state] : true; }
    uint16_t duration(int state, int frame) const;
    // Where `frame` sits relative to where the state ends, in art pixels
    // (version 2; 0, 0 otherwise).
    void offset(int state, int frame, int& dx, int& dy) const;
    // All frames of `state`, kSize×kSize palette indices each, into `out`
    // (at most `capacity` bytes); false when they do not fit or cannot be read.
    bool read_state(int state, uint8_t* out, std::size_t capacity) const;
    // One frame of `state` (kSize×kSize indices) into `out`: the mascot reads
    // a frame at a time to keep its RAM small.
    bool read_frame(int state, int frame, uint8_t* out) const;
    uint16_t color(int index) const { return index >= 0 && index < 64 ? palette_[index] : 0; }
    // One frame (from read_state's buffer) `scale` times larger at (x, y);
    // transparent pixels are painted `bg` (so a redraw needs no clearing).
    void draw(lgfx::LGFXBase& g, const uint8_t* frame, int x, int y, int scale, uint16_t bg) const;

private:
    String path_;
    int states_ = 0;
    uint8_t counts_[kMaxStates] = {};
    bool loops_[kMaxStates] = {};
    uint8_t ticks_[kMaxStates][kMaxFrames] = {};  // frame durations in 10 ms
    uint32_t names_[kMaxStates] = {};             // hashes of the names (find)
    int8_t offsets_[kMaxOffsetStates][kMaxFrames][2] = {};
    uint16_t first_[kMaxStates] = {};             // index of each state's first frame
    std::size_t header_ = 0;
    uint16_t palette_[64] = {};
};

}  // namespace vat::ui
