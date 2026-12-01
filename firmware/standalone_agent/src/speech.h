#pragma once

// The Agent page's speech: the model's streamed words become sentences
// (Splitter), and the sentences play one bubble at a time (Player): typed out,
// held, floated up, popped, settled into the history.  Sentences that come
// faster than they play wait in a queue.
//
// Portable (time is passed in, nothing is drawn): tests/host covers both.
#include <Arduino.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <vector>

namespace vat::speech {

// Characters (UTF-8 code points) in `text`, and its first `chars` of them.
std::size_t chars(const String& text);
String head_chars(const String& text, std::size_t chars);

class Splitter {
public:
    static constexpr std::size_t kSoftMax = 40;  // past this, cut at a comma
    static constexpr std::size_t kHardMax = 48;  // past this, cut anyway
    static constexpr std::size_t kMinPiece = 12; // a comma cut leaves at least this much

    // Streamed text in; complete sentences out (appended to `out`).
    void feed(const String& delta, std::vector<String>& out);
    // The stream ended: what is left, as sentences.
    void finish(std::vector<String>& out);
    // A tool call written as text (DSML markup) was seen: it and the rest are dropped.
    bool dropped() const { return dropped_; }

private:
    void append(const String& c, std::vector<String>& out);
    void emit(String text, std::vector<String>& out);
    void cut(std::vector<String>& out, bool final);

    String pending_;      // the sentence being said
    String line_;         // the current line's start, until it shows whether it is a fence or a list item
    bool at_line_start_ = true;
    bool skip_line_ = false;  // the rest of a fence line (```lua)
    bool in_code_ = false;
    bool ending_ = false;     // the sentence's end mark came; closing quotes may still follow
    bool dropped_ = false;
};

// How long each part of a bubble takes ("动画" on); Player halves them for
// "减弱" and skips the bubbles for "关".
struct Timing {
    uint32_t per_char_ms = 40;
    uint32_t hold_ms = 800;
    uint32_t hold_per_char_ms = 100;
    uint32_t float_ms = 250;
    uint32_t pop_ms = 150;
    uint32_t settle_ms = 150;
    std::size_t backlog = 3;     // more waiting than this: the hold shrinks
    float min_hold_scale = 0.25f;
};

enum class Phase : uint8_t { Typing, Holding, Floating, Popping, Settling };

struct Bubble {
    String text;
    Phase phase = Phase::Typing;
    std::size_t shown = 0;   // characters typed so far
    float progress = 0;      // 0..1 through the current phase
};

class Player {
public:
    explicit Player(Timing timing = Timing()) : timing_(timing) {}

    void set_level(int animation);  // ui.animation: 2 on, 1 reduced, 0 off
    void push(const String& sentence, uint32_t now);
    void tick(uint32_t now);
    void fast_forward();            // everything still to play goes to the history now

    // On screen: the bubbles leaving (floating, popping, settling) and the one
    // being said, oldest first; usually two.
    const std::vector<Bubble>& bubbles() const { return bubbles_; }
    // Sentences that reached the history since the last call, in order.
    std::vector<String> take_settled();
    bool idle() const { return bubbles_.empty() && queue_.empty(); }
    std::size_t waiting() const { return queue_.size(); }

private:
    uint32_t scaled(uint32_t ms) const { return level_ == 1 ? ms / 2 : ms; }
    uint32_t duration(const Bubble& b) const;
    void start_next(uint32_t now);

    Timing timing_;
    int level_ = 2;
    std::deque<String> queue_;
    std::vector<Bubble> bubbles_;
    std::vector<uint32_t> started_;  // when each bubble entered its phase
    std::vector<String> settled_;
};

}  // namespace vat::speech
