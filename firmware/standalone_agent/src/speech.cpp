#include "speech.h"

#include <algorithm>

namespace vat::speech {
namespace {

bool continuation(unsigned char b) { return (b & 0xC0) == 0x80; }

// Code points that end a sentence, and those that stay with the sentence they follow.
bool ends(const String& c) {
    return c == "。" || c == "！" || c == "？" || c == "!" || c == "?" || c == "…";
}
bool closes(const String& c) {
    return c == "”" || c == "’" || c == "」" || c == "』" || c == "）" || c == ")" || c == "】" || c == "》" ||
           c == "\"" || c == "'";
}
bool soft_break(const String& c) {
    return c == "，" || c == "、" || c == "；" || c == "：" || c == "," || c == ";" || c == ":";
}

// The code points of `text`, one String each.
std::vector<String> points(const String& text) {
    std::vector<String> out;
    String one;
    for (std::size_t i = 0; i < text.length(); ++i) {
        const char b = text[i];
        if (!one.isEmpty() && !continuation(static_cast<unsigned char>(b))) {
            out.push_back(one);
            one = String();
        }
        one += b;
    }
    if (!one.isEmpty()) out.push_back(one);
    return out;
}

void remove_all(String& text, const char* mark) {
    int at;
    const std::size_t n = String(mark).length();
    while ((at = text.indexOf(mark)) >= 0) text.remove(at, n);
}

const char* const kLineMarks[] = {"```", "#", "- ", "* ", "> "};

}  // namespace

std::size_t chars(const String& text) {
    std::size_t n = 0;
    for (std::size_t i = 0; i < text.length(); ++i) n += !continuation(static_cast<unsigned char>(text[i]));
    return n;
}

String head_chars(const String& text, std::size_t count) {
    std::size_t seen = 0;
    for (std::size_t i = 0; i < text.length(); ++i) {
        if (!continuation(static_cast<unsigned char>(text[i])) && seen++ == count) return text.substring(0, i);
    }
    return text;
}

// ---------------------------------------------------------------- Splitter

void Splitter::emit(String text, std::vector<String>& out) {
    remove_all(text, "**");
    remove_all(text, "`");
    text.trim();
    if (!text.isEmpty()) out.push_back(text);
}

// The pending sentence, or as much of it as may go: all of it at a sentence
// end (`final`), else a piece cut at a comma past kSoftMax or anyway past
// kHardMax, never past a '<' (it may start tool-call markup still arriving).
void Splitter::cut(std::vector<String>& out, bool final) {
    if (final) {
        emit(pending_, out);
        pending_ = String();
        return;
    }
    while (chars(pending_) > kSoftMax) {
        const auto p = points(pending_);
        std::size_t lt = p.size();
        for (std::size_t i = 0; i < p.size(); ++i) {
            if (p[i] == "<") {
                lt = i;
                break;
            }
        }
        std::size_t at = 0;  // characters to emit
        for (std::size_t i = std::min(p.size(), kHardMax); i > kMinPiece; --i) {
            if (soft_break(p[i - 1]) && i <= lt) {
                at = i;
                break;
            }
        }
        if (!at && p.size() > kHardMax) at = std::min(kHardMax, lt);
        if (!at) return;  // wait for a comma, the end, or (behind a '<') the markup to show itself
        String piece;
        for (std::size_t i = 0; i < at; ++i) piece += p[i];
        emit(piece, out);
        pending_ = pending_.substring(piece.length());
    }
}

void Splitter::feed(const String& delta, std::vector<String>& out) {
    if (dropped_) return;
    for (const String& c : points(delta)) {
        if (at_line_start_ && c != "\n") {
            // Hold the line's first characters until they show whether they are a mark.
            line_ += c;
            bool prefix = false, whole = false;
            for (const char* mark : kLineMarks) {
                const String m(mark);
                if (m.startsWith(line_)) prefix = true;
                if (line_ == m || (m == "#" && line_.startsWith("#"))) whole = true;
            }
            if (line_.startsWith("#") && (c == "#")) continue;      // ### heading: more marks may follow
            if (prefix && !whole) continue;
            at_line_start_ = false;
            String rest = line_;
            line_ = String();
            if (rest == "```") {
                if (!in_code_) {
                    cut(out, true);
                    out.push_back("（代码，见详细页）");
                }
                in_code_ = !in_code_;
                skip_line_ = true;
                continue;
            }
            if (in_code_) continue;
            if (rest.startsWith("#")) {
                while (rest.startsWith("#")) rest.remove(0, 1);
            } else if (rest == "- " || rest == "* ") {
                rest = "· ";
            } else if (rest == "> ") {
                rest = String();
            }
            for (const String& r : points(rest)) append(r, out);
            if (dropped_) return;
            continue;
        }
        if (c == "\n") {
            ending_ = false;
            at_line_start_ = true;
            line_ = String();
            skip_line_ = false;
            if (!in_code_) cut(out, true);
            continue;
        }
        if (in_code_ || skip_line_) continue;
        append(c, out);
        if (dropped_) return;
    }
}

void Splitter::append(const String& c, std::vector<String>& out) {
    if (ending_ && !ends(c) && !closes(c)) {
        ending_ = false;
        cut(out, true);
    }
    pending_ += c;
    if (ends(c)) ending_ = true;
    const int mark = pending_.indexOf("DSML");
    if (mark >= 0) {  // a tool call written as text: say what came before it, drop the rest
        int open = -1;
        for (int i = mark; i >= 0; --i) {
            if (pending_[i] == '<') {
                open = i;
                break;
            }
        }
        pending_ = pending_.substring(0, open >= 0 ? open : mark);
        cut(out, true);
        dropped_ = true;
        return;
    }
    if (!ending_) cut(out, false);
}

void Splitter::finish(std::vector<String>& out) {
    if (dropped_) return;
    if (!line_.isEmpty() && !in_code_) {
        for (const String& r : points(line_)) append(r, out);
        line_ = String();
    }
    if (!in_code_ && !dropped_) cut(out, true);
    ending_ = false;
    at_line_start_ = true;
}

// ---------------------------------------------------------------- Player

void Player::set_level(int animation) { level_ = std::max(0, std::min(2, animation)); }

uint32_t Player::duration(const Bubble& b) const {
    const uint32_t n = static_cast<uint32_t>(chars(b.text));
    switch (b.phase) {
        case Phase::Typing: return scaled(timing_.per_char_ms * n);
        case Phase::Holding: {
            float scale = 1.0f;
            if (queue_.size() > timing_.backlog) {
                scale = std::max(timing_.min_hold_scale,
                                 static_cast<float>(timing_.backlog) / static_cast<float>(queue_.size()));
            }
            return scaled(static_cast<uint32_t>((timing_.hold_ms + timing_.hold_per_char_ms * n) * scale));
        }
        case Phase::Floating: return scaled(timing_.float_ms);
        case Phase::Popping: return scaled(timing_.pop_ms);
        case Phase::Settling: return scaled(timing_.settle_ms);
    }
    return 0;
}

void Player::start_next(uint32_t now) {
    if (queue_.empty()) return;
    Bubble b;
    b.text = queue_.front();
    queue_.pop_front();
    bubbles_.push_back(b);
    started_.push_back(now);
}

void Player::push(const String& sentence, uint32_t now) {
    if (sentence.isEmpty()) return;
    if (level_ == 0) {
        settled_.push_back(sentence);
        return;
    }
    queue_.push_back(sentence);
    const bool saying = !bubbles_.empty() &&
                        (bubbles_.back().phase == Phase::Typing || bubbles_.back().phase == Phase::Holding);
    if (!saying) start_next(now);
    tick(now);
}

void Player::tick(uint32_t now) {
    for (std::size_t i = 0; i < bubbles_.size();) {
        bool gone = false;
        while (true) {
            Bubble& b = bubbles_[i];  // again each time: start_next() may move the list
            const uint32_t d = duration(b);
            const uint32_t elapsed = now - started_[i];
            if (elapsed < d) {
                b.progress = d ? static_cast<float>(elapsed) / static_cast<float>(d) : 1.0f;
                if (b.phase == Phase::Typing) {
                    const uint32_t per = scaled(timing_.per_char_ms);
                    b.shown = per ? std::min<std::size_t>(chars(b.text), elapsed / per) : chars(b.text);
                }
                break;
            }
            started_[i] += d;
            b.progress = 0;
            if (b.phase == Phase::Typing) {
                b.shown = chars(b.text);
                b.phase = Phase::Holding;
            } else if (b.phase == Phase::Holding) {
                b.phase = Phase::Floating;
                const uint32_t at = started_[i];
                if (i + 1 == bubbles_.size()) {  // the one being said moves off: the next sentence starts
                    start_next(at);
                }
            } else if (b.phase == Phase::Floating) {
                b.phase = Phase::Popping;
            } else if (b.phase == Phase::Popping) {
                b.phase = Phase::Settling;
            } else {
                settled_.push_back(b.text);
                gone = true;
                break;
            }
        }
        if (gone) {
            bubbles_.erase(bubbles_.begin() + i);
            started_.erase(started_.begin() + i);
        } else {
            ++i;
        }
    }
}

void Player::fast_forward() {
    for (const auto& b : bubbles_) settled_.push_back(b.text);
    for (const auto& s : queue_) settled_.push_back(s);
    bubbles_.clear();
    started_.clear();
    queue_.clear();
}

std::vector<String> Player::take_settled() {
    std::vector<String> out;
    out.swap(settled_);
    return out;
}

}  // namespace vat::speech
