#include "ui_mascot.h"

#include <algorithm>
#include <cstring>

#include "sprite_sheet.h"
#include "storage.h"

namespace vat::ui::mascot {
namespace {

constexpr char kPath[] = "/vat/assets/mascot.bin";
constexpr int kRoles = 10;
constexpr int kMaxColors = 64;
constexpr std::size_t kFrameBytes = kSize * kSize;
constexpr uint16_t kMinFrameMs = 100;          // whatever the file says
constexpr unsigned long kErrorShownMs = 10000;  // then back to idle
constexpr unsigned long kRetryMs = 30000;       // look for the file again

// Each role (State's order) and the actions that can play it, best first:
// the art's names (assets/mascot/animation.json), then the five of the
// first mascot files, then idle.
const char* const kRoleActions[kRoles][4] = {
    {"idle"},
    {"listen", "recognize", "idle"},
    {"think", "understand", "idle"},
    {"laptop", "execute", "think", "idle"},
    {"worried", "error", "idle"},
    {"talk", "idle"},
    {"sign_wait", "think", "idle"},
    {"happy", "idle"},
    {"thumbs_up", "happy", "idle"},
    {"shrug", "idle"},
};
const char* const kRoleNames[kRoles] = {"idle",  "recognize", "understand", "execute", "error",
                                        "talk",  "wait",      "happy",      "approve", "decline"};
int role_action[kRoles] = {};  // the file's action for each role

bool ready = false;
std::size_t opened_size = 0;  // the file's size when opened: another size means it was replaced
unsigned long last_try = 0;
bool tried = false;
SpriteSheet sheet;
lgfx::rgb565_t palette[kMaxColors];
uint8_t pixels[kFrameBytes];  // static: nothing on the heap while a request is in flight
bool have_frame = false;
uint16_t backdrop[kSize];  // page colour behind each mascot row

State requested = State::Idle;
State shown = State::Idle;
bool once = false;  // `shown` is a reaction: back to `requested` after one round
int frame = 0;
unsigned long frame_since = 0;
unsigned long error_since = 0;

int action_of(State state) { return role_action[static_cast<int>(state)]; }

void show(State state) {
    shown = state;
    frame = 0;
    frame_since = millis();
}

void open_file() {
    ready = false;
    opened_size = storage::size(kPath);
    if (!sheet.open(kPath)) return;
    for (int r = 0; r < kRoles; ++r) {
        role_action[r] = 0;  // the file's first action when it has none of the names
        for (const char* name : kRoleActions[r]) {
            const int found = name ? sheet.find(name) : -1;
            if (found >= 0) {
                role_action[r] = found;
                break;
            }
        }
    }
    for (int c = 0; c < kMaxColors; ++c) palette[c] = lgfx::rgb565_t(sheet.color(c));
    reset_backdrop(kBg);  // transparent pixels show the page behind (set per row by the page)
    ready = true;
    show(requested);
}

}  // namespace

bool enabled() {
    if (!ready && (!tried || millis() - last_try > kRetryMs)) {
        tried = true;
        last_try = millis();
        if (storage::ready()) open_file();
    }
    return ready;
}

void request(State state) {
    if (state == requested) return;
    requested = state;
    if (state == State::Error) error_since = millis();
    if (!once) show(state);  // a reaction playing finishes first
}

void react(State state) {
    once = true;
    show(state);
}

bool due() {
    if (!ready) return false;
    const unsigned long now = millis();
    if (shown == State::Error && now - error_since > kErrorShownMs) {
        show(State::Idle);
        return true;
    }
    const int s = action_of(shown);
    if (now - frame_since < std::max(sheet.duration(s, frame), kMinFrameMs)) return false;
    if (frame + 1 >= sheet.frames(s) && (once || !sheet.loops(s))) {  // played once: back to the lasting role
        once = false;
        show(requested == shown && !sheet.loops(s) ? State::Idle : requested);
        return true;
    }
    frame = (frame + 1) % sheet.frames(s);
    frame_since = now;
    return true;
}

bool load() {
    if (!ready) return false;
    // Replaced while running (uploaded, unzipped onto the card): read its header
    // again, or its frames would be read at the old file's offsets.
    if (storage::size(kPath) != opened_size) {
        have_frame = false;
        open_file();
        if (!ready) return false;
    }
    // card busy: keep showing the last frame
    have_frame = sheet.read_frame(action_of(shown), frame, pixels) || have_frame;
    return have_frame;
}

void push(Gfx& g) {
    for (int y = 0; y < kSize; ++y) {  // one row at a time: index 0 becomes what is behind that row
        if (!have_frame) {
            g.fillRect(kLeft, kTop + y, kSize, 1, backdrop[y]);
            continue;
        }
        palette[0] = lgfx::rgb565_t(backdrop[y]);
        g.pushImage(kLeft, kTop + y, kSize, 1, pixels + y * kSize, lgfx::color_depth_t::palette_8bit, palette);
    }
}

void reset_backdrop(uint16_t color) {
    for (auto& c : backdrop) c = color;
}

void set_backdrop(int screen_y, int height, uint16_t color) {
    for (int y = std::max(screen_y, kTop); y < std::min(screen_y + height, kTop + kSize); ++y) backdrop[y - kTop] = color;
}

const char* describe() {
    if (!ready) return "off";
    return kRoleNames[static_cast<int>(shown)];
}

}  // namespace vat::ui::mascot
