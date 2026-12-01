#include <new>
#include "events.h"
#include "cjk_font.h"
#include "ui.h"

#include <M5Cardputer.h>

#include <algorithm>
#include <functional>
#include <math.h>

#include "agent.h"
#include "speech.h"
#include "common.h"
#include "config.h"
#include "console.h"
#include "net.h"
#include "ops_local.h"
#include "ops_tui.h"
#include "ops_hw.h"
#include "ops_timer.h"
#include "ops_wifi.h"
#include "prog_runtime.h"
#include "registry.h"
#include "storage.h"
#include "settings_page.h"
#include "ui_compose.h"
#include "ui_kit.h"
#include "ui_mascot.h"
#include "ui_overlay.h"
#include "ui_recorder.h"
#include "ui_status.h"
#include "worker.h"

namespace vat::ui {
namespace {


constexpr uint32_t kScreenTimeouts[] = {0, 30, 60, 180, 300};
constexpr unsigned long kTerminalRefreshMs = 5000;

enum class View : uint8_t { List, Detail, Help };
enum class VoiceMode : uint8_t { Agent, Text };

Page current_page = Page::Agent;
Page previous_page = Page::Agent;  // where closing the graphics page returns to
bool input_from_graphics = false;   // a program asked for a line while its picture was up
View view = View::List;
// The program page: the list (programs and local apps) or the console.
struct ProgramItem {
    String name;
    String about;
    bool app = false;  // a local app (ui://apps/名字): opens on the graphics page
    time_t used = 0;   // last run / saved / changed: the list is newest first
};
int delete_pending = -1;   // the item Del asked about (Y deletes it), -1: none
// The list is kept while the page is up (reading every program's header from
// the card takes a moment) and re-read only when something changed (programs,
// a run, or a minute went by); leaving the page frees it (program_leave).
bool program_items_loaded = false;
bool program_items_stale = true;
uint32_t program_items_at = 0;
uint32_t program_items_gen = 0;
uint32_t program_items_run = 0;
std::vector<ProgramItem> program_items;
bool program_list = true;  // false: the console (a run, or the last one's output)
int program_cursor = 0;
int output_scroll = 0;     // display rows up from the newest
uint32_t console_drawn = UINT32_MAX;
uint32_t console_second = 0;
CursorSlide program_bar;
CursorSlide program_scroll;
CursorSlide help_bar;
CursorSlide help_list_scroll;
CursorSlide timeline_scroll;  // the timeline's first row × kLine
VoiceMode voice_mode = VoiceMode::Agent;
int cursor = -1;  // index into the timeline; -1 follows the newest entry
int detail_scroll = 0;
uint32_t detail_id = 0;
std::vector<std::pair<String, uint16_t>> detail_lines;
int help_page = 0;
int help_cursor = 0;     // row on pages 2 and 3
bool help_detail = false;  // the row's full help is open
int help_scroll = 0;
bool screen_on = true;
unsigned long last_activity = 0;
uint32_t drawn_version = UINT32_MAX;
unsigned long last_draw = 0;
unsigned long last_terminal_refresh = 0;
bool mascot_live = false;  // the corner mascot is on screen and animating

// ---------------------------------------------------------------- pages
// A page is a row of this table (docs/V075_PLAN.zh-CN.md G4): the dispatcher
// handles the global keys (settings, Esc, Fn+Space/H/W/A, Opt+, /., help) and
// hands the rest to the page; switching, the Btn0 round, drawing and the web
// screen model all read the table.  A new page is a new row.
struct PageSpec {
    Page id;
    const char* name;    // top bar
    const char* web_id;  // /api/status screen.page
    bool (*can_enter)();           // nullptr: always
    void (*enter)(Page from);      // after it became the current page
    void (*leave)();               // before another page becomes current
    void (*render)(bool force);
    // Takes every key while it is in a mode (a secret being typed, a picture
    // up); true when it took this one.
    bool (*modal)(const Keyboard_Class::KeysState& state, const Model& model, bool esc);
    void (*fn_key)(const Keyboard_Class::KeysState& state, const Model& model, bool busy);  // Fn+ other than the global ones
    void (*key)(const Keyboard_Class::KeysState& state, const Model& model, bool busy, bool esc);
    void (*paint)(Gfx& g, const Model& model);  // the list view's body, for the shared renderer
    String (*header)(const Model& model);      // web screen model
    String (*body)(const Model& model);
};

void render(bool force = false);
void render_views(bool force);
bool graphics_open();
void program_enter(Page from);
void program_leave();
void terminal_enter(Page from);
void graphics_enter(Page from);
void graphics_leave();
void program_render(bool force);
void graphics_render(bool force);
bool agent_modal(const Keyboard_Class::KeysState& state, const Model& model, bool esc);
bool graphics_modal(const Keyboard_Class::KeysState& state, const Model& model, bool esc);
void agent_fn(const Keyboard_Class::KeysState& state, const Model& model, bool busy);
void terminal_fn(const Keyboard_Class::KeysState& state, const Model& model, bool busy);
void agent_key(const Keyboard_Class::KeysState& state, const Model& model, bool busy, bool esc);
void terminal_key(const Keyboard_Class::KeysState& state, const Model& model, bool busy, bool esc);
void program_page_key(const Keyboard_Class::KeysState& state, const Model& model, bool busy, bool esc);
void agent_paint(Gfx& g, const Model& model);
void terminal_paint(Gfx& g, const Model& model);
String plain_header(const Model& model);
String terminal_header(const Model& model);
String program_header(const Model& model);
String agent_body(const Model& model);
String terminal_body(const Model& model);
String program_body(const Model& model);

const PageSpec kPages[] = {  // in the Btn0 order
    {Page::Agent, "Agent", "agent", nullptr, nullptr, nullptr, render_views, agent_modal, agent_fn, agent_key,
     agent_paint, plain_header, agent_body},
    {Page::Terminal, "SSH", "ssh", nullptr, terminal_enter, nullptr, render_views, nullptr, terminal_fn, terminal_key,
     terminal_paint, terminal_header, terminal_body},
    {Page::Program, "程序", "program", nullptr, program_enter, program_leave, program_render, nullptr, nullptr,
     program_page_key, nullptr, program_header, program_body},
    {Page::Graphics, "图形", "graphics", graphics_open, graphics_enter, graphics_leave, graphics_render, graphics_modal,
     nullptr, nullptr, nullptr, plain_header, nullptr},
};

const PageSpec& page_of(Page id) {
    for (const auto& page : kPages) {
        if (page.id == id) return page;
    }
    return kPages[0];
}

// Masked input for secrets requested by a paused step.
String secret_buffer;
bool secret_reveal = false;

// Setup page (Wi-Fi from the keyboard).


// ---------------------------------------------------------------- text helpers

// ---------------------------------------------------------------- primitives

void icon(Gfx& g, int x, int y, Status status, bool selected) {
    const uint16_t bg = selected ? kSurface : kBg;
    switch (status) {
        case Status::Done:
            g.drawLine(x, y + 4, x + 3, y + 7, kAccent);
            g.drawLine(x + 3, y + 7, x + 8, y + 1, kAccent);
            g.drawLine(x, y + 5, x + 3, y + 8, kAccent);
            g.drawLine(x + 3, y + 8, x + 8, y + 2, kAccent);
            break;
        case Status::Failed:
            g.drawLine(x, y + 1, x + 7, y + 8, kDanger);
            g.drawLine(x + 7, y + 1, x, y + 8, kDanger);
            g.drawLine(x + 1, y + 1, x + 8, y + 8, kDanger);
            g.drawLine(x + 8, y + 1, x + 1, y + 8, kDanger);
            break;
        case Status::Confirm:
        case Status::Secret:
            g.fillCircle(x + 4, y + 5, 4, kWarn);
            g.setTextColor(bg, kWarn);
            g.setFont(&fonts::Font0);
            g.drawString(status == Status::Confirm ? "?" : "*", x + 2, y + 2);
            g.setFont(&cjk::cn12);
            break;
        case Status::Cancelled:
            g.drawFastHLine(x + 1, y + 5, 7, kMuted);
            break;
        case Status::Text:
            g.drawRect(x, y + 1, 9, 9, kMuted);
            break;
        case Status::Running: {
            const int phase = (millis() / 150) % 8;
            for (int i = 0; i < 8; ++i) {
                const float a = i * 0.785f;
                const int px = x + 4 + static_cast<int>(3.5f * cosf(a));
                const int py = y + 5 + static_cast<int>(3.5f * sinf(a));
                g.drawPixel(px, py, i == phase ? kAccent : kMuted);
            }
            break;
        }
    }
}

const char* page_name(Page page) { return page_of(page).name; }

void top_bar(Gfx& screen, const Model& model) {
    // Through the strip: the bar is also redrawn on its own when a status item
    // changes (the minute, the battery), without flashing.
    band(screen, 0, kBarHeight, kSurface, [&](Gfx& g, int top) {
        const char* name = page_name(current_page);
        g.setTextColor(kText, kSurface);
        g.drawString(name, kPad, top + 2);
        int left = kPad + g.textWidth(name) + 10;
        if (current_page == Page::Agent) {
            // The host is the SSH page's business; here the chosen status items.
            if (model.busy) {
                const String secs = String((millis() - model.stage_started_ms) / 1000) + "s";
                g.setTextColor(kAccent, kSurface);
                g.drawString(secs, left, top + 2);
                left += g.textWidth(secs) + 6;
            }
            status::draw(g, top, kWidth - kPad, left, kSurface);
            return;
        }
        if (current_page == Page::Program) {
            const console::Head h = console::head();
            if (h.name.isEmpty() || program_list) return;
            String right;
            uint16_t color = kMuted;
            if (h.running) {
                right = String((millis() - h.started) / 1000) + "s";
                color = kAccent;
            } else {
                right = h.status;
                color = h.failed ? kDanger : kMuted;
            }
            right = fit(g, right, 90);
            g.setTextColor(color, kSurface);
            g.drawRightString(right, kWidth - kPad, top + 2);
            g.setTextColor(kText, kSurface);
            g.drawString(fit(g, h.name, kWidth - kPad - g.textWidth(right) - 8 - left), left, top + 2);
            return;
        }
        int right = kWidth - kPad - 12;
        wifi_bars(g, right, top + 3);
        right -= 6;
        String where = model.terminal_title;
        const bool online = where != "未连接";
        g.fillCircle(right - 3, top + 7, 3, online ? kAccent : kMuted);
        right -= 10;
        g.setTextColor(online ? kText : kMuted, kSurface);
        where = fit(g, where, std::min(90, right - left));
        g.drawString(where, right - g.textWidth(where), top + 2);
    });
}

// ---------------------------------------------------------------- Agent timeline

// 识别 · 理解 · 执行 · 总结: done = filled accent dot, current = blinking
// ring, pending = muted ring.  Drawn, not glyphs, so no font gaps.
// The only thing that moves while a task runs is the dot inside the current
// stage's ring.  Its position is kept so animation frames redraw just that
// dot: redrawing the whole screen for it (no off-screen buffer) flickered
// about three times a second.
struct StageDot {
    bool valid = false;
    int x = 0;
    int y = 0;
    uint16_t bg = 0;
} stage_dot;

void draw_stage(Gfx& g, int x, int y, const Entry& entry, uint16_t bg) {
    const String stage = entry.stage;
    int phase = 1;
    if (stage.startsWith("STT")) phase = 0;
    else if (stage.startsWith("RUN") || stage.startsWith("STEP")) phase = 2;
    else if (stage.startsWith("SUMMARY")) phase = 3;
    const char* names[] = {"识别", "理解", "执行", "总结"};
    for (int i = 0; i < 4; ++i) {
        const int cy = y + 6;
        if (i < phase) g.fillCircle(x + 3, cy, 3, kAccent);
        else if (i == phase) {
            g.drawCircle(x + 3, cy, 3, kAccent);
            if ((millis() / 400) % 2) g.fillCircle(x + 3, cy, 1, kAccent);
            stage_dot = {true, x + 3, cy, bg};
        } else g.drawCircle(x + 3, cy, 3, kMuted);
        x += 9;
        String label = names[i];
        if (i == 2 && entry.step > 1) label += String(entry.step);
        g.setTextColor(i <= phase ? kText : kMuted, bg);
        g.drawString(label, x, y);
        x += g.textWidth(label) + 8;
    }
}

// ---------------------------------------------------------------- speech
// The model's words as bubbles: the streamed text (said_take) is cut into
// sentences; each is typed out in a bubble beside the mascot, held, floated
// up, popped, and settled into its entry's reply box.  Sentences that come
// faster than they play wait their turn (speech::Player).

speech::Splitter splitter;
speech::Player player;
uint32_t speech_id = 0;        // the entry whose words these are
std::vector<String> spoken;    // its sentences already in its reply box
bool speech_open = false;      // its stream may still bring words
unsigned long speech_frame = 0;

void speech_settle() {
    for (auto& s : player.take_settled()) spoken.push_back(s);
}

// Everything still to say goes into the reply box now (Enter to speak, Esc, a new task).
void speech_fast_forward() {
    player.fast_forward();
    speech_settle();
}

// Every loop: new words in, bubbles on.
void speech_pump() {
    uint32_t id = 0;
    const String text = said_take(id);
    if (id && id != speech_id) {  // a new task: the one before has finished talking
        speech_fast_forward();
        splitter = speech::Splitter();
        spoken.clear();
        speech_id = id;
        speech_open = true;
    }
    std::vector<String> out;
    if (!text.isEmpty()) splitter.feed(text, out);
    if (speech_open && text.isEmpty() && !entry_speaking(speech_id)) {  // its stream is over
        splitter.finish(out);
        speech_open = false;
    }
    player.set_level(config::get().animation);
    const uint32_t now = millis();
    for (const auto& s : out) player.push(s, now);
    player.tick(now);
    speech_settle();
}

bool speech_animating() { return !player.idle(); }

// `to` over `from` by t (0..255), in RGB565.
uint16_t blend(uint16_t from, uint16_t to, uint8_t t) {
    const auto mix = [t](int a, int b) { return a + (b - a) * t / 255; };
    const int r = mix(from >> 11, to >> 11), gr = mix((from >> 5) & 0x3F, (to >> 5) & 0x3F), b = mix(from & 0x1F, to & 0x1F);
    return static_cast<uint16_t>((r << 11) | (gr << 5) | b);
}

constexpr int kBubbleBottom = kHeight - 4;  // bubbles rise from here, over the rows, beside the mascot
constexpr int kBoxInset = 8;      // reply text inside its box

// The right edge every reply box and every said line keeps: one column for
// all rows, as far from the right as the boxes are from the left.  The mascot
// is drawn over the rows; they do not make way for her.
int column_right() { return kWidth - kPad - 2; }  // the same margin as the left (kPad + 2)

struct Row {
    String text;
    uint16_t color;
    int entry;          // timeline index this row belongs to
    bool head;          // first row of the entry (time, what was said, icon)
    int indent;
    bool box = false;   // a line of the entry's reply box
    uint8_t fade = 255; // the line settling in: 0 (background) .. 255 (its colour)
};

std::vector<Row> timeline_rows(Gfx& g, const Model& model, int selected) {
    std::vector<Row> rows;
    const int said_w = column_right() - kPad - 44 - 14;
    const int inner = column_right() - kPad - 2 - kBoxInset * 2;
    const int count = model.timeline.size();
    for (int i = 0; i < count; ++i) {
        const Entry& e = model.timeline[i];
        rows.push_back({fit(g, e.text, said_w), kText, i, true, 0});
        const bool is_last = i == count - 1;
        const bool waiting = is_last && (e.status == Status::Confirm || e.status == Status::Secret);
        if (e.status == Status::Confirm && is_last && !model.pending.empty()) {
            const auto& p = model.pending.front();
            const String host = p.summary.indexOf("ssh://") >= 0
                                    ? p.summary.substring(p.summary.indexOf("ssh://") + 6)
                                    : String("本机");
            String host_name = host;
            const int cut = host_name.indexOf(' ');
            if (cut > 0) host_name = host_name.substring(0, cut);
            const int slash = host_name.indexOf('/');
            if (slash > 0) host_name = host_name.substring(0, slash);
            rows.push_back({"需要确认 · " + host_name + (p.step ? "  步骤 " + String(p.step) : String()), kWarn, i,
                            false, kBoxInset});
            String command = p.summary;
            const int dollar = command.indexOf("$ ");
            if (dollar >= 0) command = command.substring(dollar);
            for (const auto& line : wrap(g, command, inner, 2)) rows.push_back({line, kText, i, false, kBoxInset});
            rows.push_back({"Y 执行   N 取消   A 后续都执行", kMuted, i, false, kBoxInset});
        } else if (e.status == Status::Secret && is_last) {
            rows.push_back({"需要输入密码", kWarn, i, false, kBoxInset});
            rows.push_back({fit(g, e.summary, inner), kMuted, i, false, kBoxInset});
        }
        // The reply box: the words said so far for the entry speaking, else its reply in short.
        std::vector<Row> box;
        const uint16_t color = e.status == Status::Failed ? kDanger : e.status == Status::Cancelled ? kMuted : kText;
        if (e.id == speech_id && (!spoken.empty() || !player.idle())) {
            // What she has said so far, as one paragraph like every other box;
            // the sentence settling in fades in on its own line below it.
            String said;
            for (const auto& sentence : spoken) {
                const char end = said.isEmpty() ? ' ' : said[said.length() - 1];
                if (end != ' ' && static_cast<unsigned char>(end) < 0x80 && static_cast<unsigned char>(sentence[0]) < 0x80) said += " ";
                said += sentence;
            }
            const bool talking = !player.idle() || speech_open;
            const int lines = talking ? 0 : i == selected && cursor >= 0 ? 6 : 4;  // done: in short, like the others
            if (!said.isEmpty()) {
                for (const auto& line : wrap(g, said, inner, lines)) box.push_back({line, kText, i, false, kBoxInset, true});
            }
            for (const auto& b : player.bubbles()) {
                if (b.phase != speech::Phase::Settling) continue;
                const uint8_t fade = static_cast<uint8_t>(std::min(255.0f, b.progress * 255.0f));
                for (const auto& line : wrap(g, b.text, inner)) box.push_back({line, kText, i, false, kBoxInset, true, fade});
            }
            // Done talking and it failed: why, under what was said.
            if (!talking && e.status == Status::Failed && !e.summary.isEmpty()) {
                for (const auto& line : wrap(g, e.summary, inner, 2)) box.push_back({line, kDanger, i, false, kBoxInset, true});
            }
            if (talking && box.size() > 6) box.erase(box.begin(), box.end() - 6);  // the newest lines while she talks
        } else if (!waiting && e.status != Status::Running && !e.summary.isEmpty()) {
            const int lines = i == selected && cursor >= 0 ? 6 : is_last ? 4 : 1;
            for (const auto& line : wrap(g, e.summary, inner, lines)) box.push_back({line, color, i, false, kBoxInset, true});
        }
        rows.insert(rows.end(), box.begin(), box.end());
    }
    return rows;
}

// The selected entry's highlight: its top and bottom edges slide on their own,
// so it changes height as it moves to an entry of more or fewer rows.
CursorSlide timeline_top;
CursorSlide timeline_bottom;
bool timeline_sliding() { return timeline_top.sliding() || timeline_bottom.sliding() || timeline_scroll.sliding(); }

// One bubble in the stage, by its phase: typed out (the full text's line
// breaks, so it does not reflow), held, floating up, popping into dots.
void draw_bubble(Gfx& g, const speech::Bubble& b, int right) {
    const int left = kPad;
    const int w = right - left;
    const auto lines = wrap(g, b.text, w - 12, 4);
    const int h = static_cast<int>(lines.size()) * kLine + 6;
    const int bottom = kBubbleBottom;
    const float p = b.progress;
    if (b.phase == speech::Phase::Popping) {
        const float cx = left + w / 2.0f, cy = bottom - 20 - h / 2.0f;
        for (int k = 0; k < 8; ++k) {
            const float a = k * 0.785398f;
            const int x = static_cast<int>(cx + cosf(a) * (w / 2.0f + 10 * p));
            const int y = static_cast<int>(cy + sinf(a) * (h / 2.0f + 8 * p));
            g.fillRect(x - 1, y - 1, 2, 2, p < 0.5f ? kText : kMuted);
        }
        return;
    }
    const int dy = b.phase == speech::Phase::Floating ? -static_cast<int>(20 * (1 - (1 - p) * (1 - p))) : 0;
    const int top = bottom - h + dy;
    g.fillRoundRect(left, top, w, h, 5, kSurface);
    if (b.phase != speech::Phase::Floating) {  // the tail, towards the mascot
        g.fillTriangle(right - 1, bottom - 14, right - 1, bottom - 6, right + 4, bottom - 10, kSurface);
    }
    g.setTextColor(kText, kSurface);
    std::size_t left_chars = b.phase == speech::Phase::Typing ? b.shown : SIZE_MAX;
    for (std::size_t i = 0; i < lines.size() && left_chars; ++i) {
        const std::size_t n = speech::chars(lines[i]);
        g.drawString(left_chars < n ? speech::head_chars(lines[i], left_chars) : lines[i], left + 6, top + 3 + i * kLine);
        left_chars -= std::min(left_chars, n);
    }
}

// The bottom strip: the bubbles being said; else what the task is doing
// (a quiet system bubble); else the hint, the draft or a notice.
void draw_stage_strip(Gfx& g, const Model& model, bool mascot_on) {
    const int right = mascot_on ? mascot::kLeft - 6 : kWidth - kPad;
    bool said = false;
    for (const auto& b : player.bubbles()) {
        if (b.phase == speech::Phase::Settling) continue;
        draw_bubble(g, b, right);
        said = true;
    }
    if (said) return;
    const Entry* last = model.timeline.empty() ? nullptr : &model.timeline.back();
    const int span = mascot_on ? mascot::kLeft - 2 : kWidth;
    if (last && (last->status == Status::Running || last->status == Status::Confirm || last->status == Status::Secret)) {
        const int h = kLine + 6;
        const int top = kBubbleBottom - h;
        g.fillRoundRect(kPad, top, right - kPad, h, 5, kBg);  // over the rows: its own background
        g.drawRoundRect(kPad, top, right - kPad, h, 5, kSurface);
        if (last->status == Status::Running) {
            draw_stage(g, kPad + 6, top + 3, *last, kBg);
        } else {
            g.setTextColor(kWarn, kBg);
            g.drawString(last->status == Status::Confirm ? "等你按 Y / N" : "等你输入密码", kPad + 6, top + 3);
        }
        return;
    }
    if (!model.notice.isEmpty()) {
        footer(g, {model.notice, model.notice_error ? kDanger : kMuted, Align::Center}, span);
    } else if (!model.agent_draft.isEmpty()) {
        // The newest segment is at the end: Left keeps the end in view.
        footer(g, {"草稿：" + model.agent_draft, kText, Align::Left, "Enter 发送"}, span);
    } else {
        footer(g, {voice_mode == VoiceMode::Agent ? "按住 Enter 说话" : "按住 Enter 说话（只转写）", kMuted, Align::Center},
               span);
    }
}

// Where the bubble being said (or the hint bubble while she thinks or waits)
// begins: the rows make room for it, like a chat scrolling up.  kHeight - kLine
// (the hint line) when there is none.  A bubble floating away does not count.
int speech_top(Gfx& g, const Model& model, bool mascot_on) {
    const int w = (mascot_on ? mascot::kLeft - 6 : kWidth - kPad) - kPad;
    int top = kHeight - kLine;
    bool said = false;
    for (const auto& b : player.bubbles()) {
        if (b.phase != speech::Phase::Typing && b.phase != speech::Phase::Holding) continue;
        said = true;
        top = std::min<int>(top, kBubbleBottom - static_cast<int>(wrap(g, b.text, w - 12, 4).size()) * kLine - 6);
    }
    const Entry* last = model.timeline.empty() ? nullptr : &model.timeline.back();
    if (!said && last && (last->status == Status::Running || last->status == Status::Confirm || last->status == Status::Secret)) {
        top = std::min(top, kBubbleBottom - kLine - 6);
    }
    return top - 2;
}

void draw_timeline(Gfx& g, const Model& model, bool mascot_on) {
    g.setFont(&cjk::cn12);
    const int count = model.timeline.size();
    const int selected = cursor < 0 || cursor >= count ? count - 1 : cursor;
    static compose::PerUpdate<std::vector<Row>> layout;  // laid out once for all the bands
    const auto& rows = layout.get(g, [&] { return timeline_rows(g, model, selected); });
    const int top = kBarHeight + 2;
    const int region_top = top - 1;
    // Down to the hint line, or above the bubble being said.
    const int visible = std::max(1, (speech_top(g, model, mascot_on) - region_top) / kLine);
    const int region_bottom = region_top + visible * kLine;

    // Keep the selected entry's block in view (bottom-anchored like a chat).
    int last_row = rows.size() - 1;
    for (int r = rows.size() - 1; r >= 0; --r) {
        if (rows[r].entry == selected) {
            last_row = r;
            break;
        }
    }
    int first = std::max(0, last_row - visible + 1);
    if (cursor >= 0) {
        int head = 0;
        for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
            if (rows[r].entry == selected && rows[r].head) head = r;
        }
        first = std::min(first, head);
    }
    const int scroll_px = timeline_scroll.follow(first * kLine, 0);  // the rows slide to `first`

    // The highlight [bar_top, bar_bottom): the selected entry's rows, sliding there.
    int bar_top = -1;
    int bar_bottom = -1;
    if (cursor >= 0) {
        int head = -1;
        int tail = -1;
        for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
            if (rows[r].entry != selected) continue;
            if (head < 0) head = r;
            tail = r;
        }
        if (head >= 0) {
            // In the timeline's own coordinates, so a scroll does not make it jump.
            bar_top = timeline_top.follow(top - 1 + head * kLine, 0) - scroll_px;
            bar_bottom = timeline_bottom.follow(top - 1 + (tail + 1) * kLine, 0) - scroll_px;
        }
    } else {
        timeline_top.reset();
        timeline_bottom.reset();
    }

    g.fillRect(0, kBarHeight, kWidth, top - 1 - kBarHeight, kBg);
    if (mascot_on) mascot::reset_backdrop(kBg);
    compose::clip(g, 0, region_top, kWidth, region_bottom - region_top);  // rows half out while sliding
    const int said_w = column_right() - kPad - 44 - 14;
    for (int r = std::max(0, scroll_px / kLine); r < static_cast<int>(rows.size()); ++r) {
        const Row& row = rows[r];
        const int y = top + r * kLine - scroll_px;
        if (y - 1 >= region_bottom) break;
        if (!compose::visible(g, y - 1, kLine)) continue;
        const Entry& e = model.timeline[row.entry];
        const bool sel = row.entry == selected && cursor >= 0;
        const bool attention = row.entry == count - 1 &&
                               (e.status == Status::Confirm || e.status == Status::Secret);
        // The part of this row under the (maybe sliding) highlight.
        const int hl_top = std::max(bar_top, y - 1);
        const int hl_bottom = std::min(bar_bottom, y - 1 + kLine);
        const bool lit = hl_top < hl_bottom;
        const uint16_t bg = lit && hl_top == y - 1 && hl_bottom == y - 1 + kLine ? kSurface : kBg;
        const int right = column_right() + 2;  // every row ends at the same column
        g.fillRect(0, y - 1, kWidth, kLine, bg);  // each row clears itself
        if (lit && bg != kSurface) g.fillRect(0, hl_top, kWidth, hl_bottom - hl_top, kSurface);
        if (attention) g.fillRect(0, y - 1, 2, kLine, kWarn);
        else if (lit) g.fillRect(0, hl_top, 2, hl_bottom - hl_top, kAccent);
        const bool partly = lit && bg != kSurface;  // text over two colours: transparent
        const auto text_color = [&](uint16_t fg) {
            if (partly) g.setTextColor(fg);
            else g.setTextColor(fg, bg);
        };
        if (row.head) {  // the time on the left, what was said on the right (it is the user's line)
            text_color(kMuted);
            g.drawString(e.time, kPad, y);
            text_color(e.status == Status::Cancelled ? kMuted : sel ? kAccent : kText);
            const String said = fit(g, row.text, said_w);
            g.drawString(said, right - 16 - g.textWidth(said), y);
            icon(g, right - 12, y + 1, e.status, sel);
        } else {
            text_color(row.fade == 255 ? row.color : blend(bg, row.color, row.fade));
            g.drawString(row.text, kPad + row.indent, y);
        }
    }
    // Each entry's reply box: a rounded outline around its lines.
    for (int r = 0; r < static_cast<int>(rows.size()); ++r) {
        if (!rows[r].box || (r > 0 && rows[r - 1].box && rows[r - 1].entry == rows[r].entry)) continue;
        int end = r;
        while (end + 1 < static_cast<int>(rows.size()) && rows[end + 1].box && rows[end + 1].entry == rows[r].entry) ++end;
        // Cut by the top or bottom of the rows: the outline closes at the cut, so a box is never left open.
        const int y_top = std::max(top - 1 + r * kLine - scroll_px, region_top);
        const int y_bottom = std::min(top - 1 + (end + 1) * kLine - scroll_px, region_bottom);
        if (y_bottom - y_top < 6) continue;
        const bool sel = rows[r].entry == selected && cursor >= 0;
        g.drawRoundRect(kPad + 2, y_top, column_right() - kPad - 2, y_bottom - y_top, 4, sel ? kAccent : kSurface);
    }
    compose::unclip(g);

    // Clear what the rows did not cover, down to the hint line (the mascot's corner is drawn last).
    const int rows_end = std::clamp(top - 1 + static_cast<int>(rows.size()) * kLine - scroll_px, region_top, region_bottom);
    g.fillRect(0, rows_end, kWidth, kHeight - kLine - rows_end, kBg);
    if (count == 0) {
        g.setTextColor(kMuted, kBg);
        g.drawCentreString("还没有对话", kWidth / 2, 46);
    }
    draw_stage_strip(g, model, mascot_on);
    if (mascot_on) mascot::push(g);
}

// ---------------------------------------------------------------- secret input

void draw_secret(Gfx& g, const Model& model) {
    const int top = 50;
    g.fillRect(0, top - 4, kWidth, kHeight - top + 4, kBg);
    g.drawFastHLine(0, top - 4, kWidth, kSurface);
    g.setFont(&cjk::cn12);
    g.setTextColor(kAccent, kBg);
    g.drawString("输入密码", kPad, top);
    g.setTextColor(kMuted, kBg);
    const String prompt = model.pending.empty() ? String() : model.pending.front().secret_prompt;
    g.drawString(fit(g, prompt, kWidth - kPad * 2), kPad, top + kLine);
    const int box = top + kLine * 2 + 2;
    g.fillRoundRect(kPad, box, kWidth - kPad * 2, kLine + 4, 3, kSurface);
    int x = kPad * 2;
    if (secret_reveal) {
        g.setTextColor(kText, kSurface);
        const String shown = fit(g, secret_buffer, kWidth - kPad * 5);
        g.drawString(shown, x, box + 2);
        x += g.textWidth(shown) + 2;
    } else {
        for (std::size_t i = 0; i < secret_buffer.length() && x < kWidth - kPad * 3; ++i) {
            if ((static_cast<unsigned char>(secret_buffer[i]) & 0xC0) == 0x80) continue;
            g.fillCircle(x + 3, box + 8, 3, kText);
            x += 9;
        }
    }
    if ((millis() / 500) % 2) g.fillRect(x + 1, box + 3, 2, kLine - 2, kAccent);
    g.setTextColor(kMuted, kBg);
    g.drawString("Enter 确认  ` 取消  Fn+S 显示", kPad, box + kLine + 8);
    g.drawString("仅本机使用，不发给语音或 AI", kPad, box + kLine * 2 + 8);
}

// ---------------------------------------------------------------- detail

int detail_visible() { return (kHeight - kBarHeight - 2 - kLine) / kLine; }
uint32_t detail_live = 0;  // live_version() the detail was built at

// One step of live_steps / a record's "live": its kind letter, then the text.
void add_live_step(const String& step, const std::function<void(const String&, uint16_t, int)>& add) {
    const char kind = step.isEmpty() ? 'R' : step[0];
    const String text = step.substring(1);
    if (kind == 'T' || kind == 'C') detail_lines.push_back({"", kBg});  // a round, a call: a gap above
    switch (kind) {
        case 'T': return add("想：" + text, kMuted, 6);
        case 'S': return add(text, kText, 4);
        case 'C': return add(text, kAccent, 2);
        case 'W':
        case 'X': return add(text, kWarn, 3);
        default: return add(text, kMuted, 8);
    }
}

// `follow`: rebuilt while open (a running entry's steps arrive): the scroll
// stays where it was, or at the end when it was there.
void build_detail(const Model& model, int index, bool follow = false) {
    const int old_scroll = detail_scroll;
    const bool at_end = old_scroll >= std::max(0, static_cast<int>(detail_lines.size()) - detail_visible());
    detail_lines.clear();
    detail_scroll = 0;
    detail_live = live_version();
    if (index < 0 || index >= static_cast<int>(model.timeline.size())) return;
    const Entry& e = model.timeline[index];
    detail_id = e.id;
    auto& g = M5Cardputer.Display;  // measure only
    g.setFont(&cjk::cn12);
    const int w = kWidth - kPad * 2;
    auto add = [&](const String& text, uint16_t color, int max_lines) {
        for (const auto& line : wrap(g, text, w, max_lines)) detail_lines.push_back({line, color});
    };
    add(e.text, kMuted, 3);
    detail_lines.push_back({"", kBg});
    // RAM keeps a 300-byte preview; a longer reply is in its own file.
    String reply = entry_reply(e.id);
    if (reply.isEmpty()) reply = e.summary;
    add(reply.isEmpty() ? String("（进行中）") : reply, e.status == Status::Failed ? kDanger : kText, 60);
    // Steps as they happened: in memory while the entry runs or waits, then in its record.
    std::vector<String> live = live_steps(e.id);
    cJSON* record = live.empty() && e.status != Status::Running ? cJSON_Parse(entry_detail(e.id).c_str()) : nullptr;
    const cJSON* saved = nullptr;
    const cJSON* saved_steps = record ? cJSON_GetObjectItemCaseSensitive(record, "live") : nullptr;
    cJSON_ArrayForEach(saved, saved_steps) {
        if (cJSON_IsString(saved)) live.push_back(saved->valuestring);
    }
    for (const auto& line : live) add_live_step(line, add);
    const cJSON* step = nullptr;
    cJSON* steps = record && live.empty() ? cJSON_GetObjectItemCaseSensitive(record, "steps") : nullptr;  // before 0.7.5
    cJSON_ArrayForEach(step, steps) {
        detail_lines.push_back({"", kBg});
        const String decision = json_str(step, "decision");
        const String mark = decision == "approved" || decision == "approved_all" ? "已批准 · "
                            : decision == "rejected" ? "已拒绝 · "
                            : decision == "deny" ? "已拦截 · " : "";
        add(mark + json_str(step, "what"), decision == "rejected" || decision == "deny" ? kWarn : kAccent, 2);
        add(json_str(step, "result"), kMuted, 12);
    }
    cJSON_Delete(record);
    if (follow) {
        const int end = std::max(0, static_cast<int>(detail_lines.size()) - detail_visible());
        detail_scroll = at_end ? end : std::min(old_scroll, end);
    }
}

// The open detail again when its entry has new steps, waits or finished
// (also with the screen off: the web page reads it).
void refresh_detail() {
    if (view != View::Detail || live_version() == detail_live) return;
    const Model model = snapshot();
    for (int i = 0; i < static_cast<int>(model.timeline.size()); ++i) {
        if (model.timeline[i].id == detail_id) return build_detail(model, i, true);
    }
    detail_live = live_version();
}

void draw_detail(Gfx& g, const Model& model) {
    g.setFont(&cjk::cn12);
    const int top = kBarHeight + 2;
    const Entry* entry = nullptr;
    for (const auto& e : model.timeline) {
        if (e.id == detail_id) entry = &e;
    }
    g.setTextColor(kMuted, kBg);
    String head = "< " + (entry ? entry->time : String()) + "   , 返回";
    g.drawString(head, kPad, top);
    if (entry) {
        const String took = String(entry->elapsed_ms / 1000.0f, 1) + "s";
        g.drawString(took, kWidth - kPad - g.textWidth(took), top);
        icon(g, kWidth - kPad - g.textWidth(took) - 14, top + 1, entry->status, false);
    }
    const int visible = detail_visible();
    detail_scroll = std::max(0, std::min(detail_scroll, static_cast<int>(detail_lines.size()) - visible));
    for (int i = 0; i < visible && detail_scroll + i < static_cast<int>(detail_lines.size()); ++i) {
        const auto& line = detail_lines[detail_scroll + i];
        if (!compose::visible(g, top + kLine * (i + 1), kLine)) continue;
        g.setTextColor(line.second, kBg);
        g.drawString(line.first, kPad, top + kLine * (i + 1));
    }
}

// ---------------------------------------------------------------- help

void draw_help(Gfx& g) {
    g.setFont(&cjk::cn12);
    const int top = kBarHeight + 2;
    const char* titles[] = {"按键", "设置（直接说）", "能做的事"};
    g.setTextColor(kAccent, kBg);
    g.drawString(String("帮助 · ") + titles[help_page], kPad, top);
    g.setTextColor(kMuted, kBg);
    const String pager = String(help_page + 1) + "/3  , /";
    g.drawString(pager, kWidth - kPad - g.textWidth(pager), top);
    int y = top + kLine + 2;
    auto row = [&](const String& left, const String& right, uint16_t right_color) {
        if (!compose::visible(g, y, kLine)) {
            y += kLine;
            return;
        }
        g.setTextColor(kText, kBg);
        g.drawString(fit(g, left, 70), kPad, y);
        g.setTextColor(right_color, kBg);
        g.drawString(fit(g, right, kWidth - kPad * 2 - 74), kPad + 74, y);
        y += kLine;
    };
    if (help_page == 0) {
        row("Enter", "按住说话   Fn+Enter 说进草稿", kMuted);
        row("Btn0", "切换页面：Agent SSH 程序 图形", kMuted);
        row("; .", "上下选择   / 详情   , 返回", kMuted);
        row("Y N A", "执行 / 取消 / 后续都执行", kMuted);
        row("`", "取消当前任务", kMuted);
        row("Fn+A", "程序页   Fn+W 设置", kMuted);
        row("Fn+Tab", "只转写   Fn+Space 息屏", kMuted);
        return;
    }
    std::vector<registry::Package::Hint> rows;
    for (const auto& hint : registry::hints()) {
        if ((help_page == 1) == !hint.value.isEmpty()) rows.push_back(hint);
    }
    if (rows.empty()) return;
    help_cursor = std::clamp(help_cursor, 0, static_cast<int>(rows.size()) - 1);
    if (help_detail) {  // one row in full: what it is, how to say it, the package's usage
        const auto& hint = rows[help_cursor];
        String text = hint.name + (hint.value.isEmpty() ? String() : "：当前 " + hint.value) + "\n怎么说：“" +
                      hint.example + "”\n\n" + registry::package_help(hint.package);
        const auto lines = wrap(g, text, kWidth - kPad * 2);
        const int visible = (kHeight - y - kLine) / kLine;
        help_scroll = std::clamp(help_scroll, 0, std::max(0, static_cast<int>(lines.size()) - visible));
        for (int i = help_scroll; i < static_cast<int>(lines.size()) && i < help_scroll + visible; ++i, y += kLine) {
            g.setTextColor(i < 2 ? kText : kMuted, kBg);
            g.drawString(lines[i], kPad, y);
        }
        footer(g, {"; . 滚动  , 返回"});
        return;
    }
    const int visible = (kHeight - y - kLine) / kLine;
    const int count = rows.size();
    const int first = std::clamp(help_cursor - visible + 1, 0, std::max(0, count - visible));
    const int bar_at = help_bar.follow(help_cursor * kLine, help_page);
    const int scroll_px = help_list_scroll.follow(first * kLine, help_page);
    scrolled_rows(g, y, std::min(visible, count), scroll_px, count, bar_at, [&](Gfx& b, int i, int ty) {
        const auto& hint = rows[i];
        b.setTextColor(i == help_cursor ? kAccent : kText);
        b.drawString(fit(b, hint.name, 52), kPad, ty);
        int x = kPad + 56;
        if (!hint.value.isEmpty()) {
            b.setTextColor(kAccent);
            const String value = fit(b, hint.value, 60);
            b.drawString(value, x, ty);
            x += std::max<int>(64, b.textWidth(value) + 6);
        }
        b.setTextColor(kMuted);
        b.drawString(fit(b, "“" + hint.example + "”", kWidth - x - kPad), x, ty);
    });
    footer(g, {"; . 选择  Enter 详情"});
}

// ---------------------------------------------------------------- SSH page

void draw_terminal(Gfx& g, const Model& model) {
    const TermFont tf = term_font();
    g.setFont(tf.font);
    const int top = kBarHeight + 2;
    String body = model.terminal_text;
    while (body.endsWith("\n") || body.endsWith(" \n")) body = body.substring(0, body.length() - 1);
    if (model.terminal_password) {
        String masked;
        for (std::size_t i = 0; i < model.terminal_draft.length(); ++i) {
            if ((static_cast<unsigned char>(model.terminal_draft[i]) & 0xC0) != 0x80) masked += "*";
        }
        body += "\n" + masked + "_";
    } else if (!model.terminal_draft.isEmpty()) {
        // After the remote prompt, where it will appear once sent; capture-pane
        // drops the space after a prompt sign, so put it back for display.
        const char last = body.length() ? body[body.length() - 1] : 0;
        if (last == 0x24 || last == 0x23 || last == 0x3E || last == 0x25 || last == 0x3A) body += " ";
        body += model.terminal_draft + "_";
    }
    const int bottom = model.terminal_password ? kHeight - tf.line - 2 : kHeight;
    const int visible = (bottom - top) / tf.line;
    static compose::PerUpdate<std::vector<String>> wrapped;  // once for all the bands
    const auto& lines = wrapped.get(g, [&] { return wrap(g, body, kWidth - 4, 200); });
    const int first = std::max(0, static_cast<int>(lines.size()) - visible);
    const bool offline = model.terminal_title == "未连接";
    // Each row is cleared just before it is drawn, so the screen never goes blank.
    for (int row = 0; row < visible; ++row) {
        const int y = top + row * tf.line;
        if (!compose::visible(g, y, tf.line)) continue;
        g.fillRect(0, y, kWidth, tf.line, kBg);
        const int i = first + row;
        if (i >= static_cast<int>(lines.size())) continue;
        g.setTextColor(offline ? kMuted : kText, kBg);
        g.drawString(lines[i], 2, y);
    }
    const int used = top + visible * tf.line;
    if (used < bottom) g.fillRect(0, used, kWidth, bottom - used, kBg);
    if (top > kBarHeight) g.fillRect(0, kBarHeight, kWidth, top - kBarHeight, kBg);
    if (model.terminal_password) {
        g.fillRect(0, kHeight - tf.line - 1, kWidth, tf.line + 1, kSurface);
        g.setTextColor(kWarn, kSurface);
        g.drawString("远端在等密码：输入后 Enter（不显示、不记录）", 2, kHeight - tf.line);
    }
}

// ---------------------------------------------------------------- render

void note_activity() { last_activity = millis(); }

void wake_screen() {
    if (!screen_on) {
        M5Cardputer.Display.setBrightness(config::get().brightness);
        screen_on = true;
        drawn_version = UINT32_MAX;
        compose::invalidate();
    }
    note_activity();
}

void sleep_screen() {
    M5Cardputer.Display.setBrightness(0);
    screen_on = false;
}

bool secret_active(const Model& model) {
    return current_page == Page::Agent && !model.busy && !model.pending.empty() &&
           !model.pending.front().secret_prompt.isEmpty();
}

// ---------------------------------------------------------------- the program page

void switch_page(Page next);

void refresh_program_items() {
    program_items.clear();
    delete_pending = -1;
    try {  // the list is rebuilt while a task may hold most of the heap: a failed allocation shows a shorter list
        for (const auto& p : programs::runnable()) program_items.push_back({p.name, p.about, false, p.used});
    } catch (const std::bad_alloc&) {
        runtime_event("low_memory", "program list");
    }
    cJSON* list = cJSON_Parse(storage::list_dir("/vat/things/apps").c_str());
    const cJSON* entry = nullptr;
    cJSON_ArrayForEach(entry, list) {
        const String file = json_str(entry, "name");
        if (!file.endsWith(".json")) continue;
        const cJSON* mtime = cJSON_GetObjectItemCaseSensitive(entry, "mtime");
        program_items.push_back({file.substring(0, file.length() - 5), String(), true,
                                 cJSON_IsNumber(mtime) ? static_cast<time_t>(mtime->valuedouble) : 0});
    }
    cJSON_Delete(list);
    std::stable_sort(program_items.begin(), program_items.end(),
                     [](const ProgramItem& a, const ProgramItem& b) { return a.used > b.used; });
    program_items_loaded = true;
    program_items_stale = false;
    program_items_at = millis();
    program_items_gen = programs::generation();
    program_items_run = console::head().started;
    program_cursor = std::clamp(program_cursor, 0, std::max(0, static_cast<int>(program_items.size()) - 1));
}

constexpr int kProgramTop = kBarHeight + 3;  // the first text row
constexpr int kProgramRows = (kHeight - kLine - kProgramTop + 1) / kLine;

void program_footer(Gfx& screen, const String& text, uint16_t color) {
    footer(screen, {text, color, Align::Left});
}

void draw_program_list(Gfx& g) {
    const int count = program_items.size();
    if (!program_items_loaded) {
        g.fillRect(0, kBarHeight, kWidth, kHeight - kBarHeight, kBg);
        g.setTextColor(kMuted, kBg);
        g.drawCentreString("读取中…", kWidth / 2, 54);
        return;
    }
    if (count == 0) {
        g.fillRect(0, kBarHeight, kWidth, kHeight - kBarHeight, kBg);
        g.setTextColor(kMuted, kBg);
        g.drawCentreString("还没有程序或本地应用", kWidth / 2, 46);
        g.drawCentreString("对大肥鱼说：写个程序……", kWidth / 2, 62);
        return;
    }
    const int first = std::max(0, std::min(program_cursor - kProgramRows / 2, count - kProgramRows));
    const int bar_at = program_bar.follow(program_cursor * kLine, 0);
    const int scroll_px = program_scroll.follow(first * kLine, 0);
    const int slots = std::min(kProgramRows, count);
    scrolled_rows(g, kProgramTop, slots, scroll_px, count, bar_at, [&](Gfx& b, int i, int y) {
        const auto& item = program_items[i];
        const String kind = item.app ? "应用" : "程序";
        b.setTextColor(kMuted);
        b.drawRightString(kind, kWidth - kPad, y);
        b.setTextColor(i == program_cursor ? kAccent : kText);
        String left = item.name;
        if (!item.about.isEmpty()) left += "  " + item.about;
        b.drawString(fit(b, left, kWidth - kPad * 3 - b.textWidth(kind)), kPad, y);
    });
    const int below = kProgramTop - 1 + slots * kLine;
    if (below < kHeight - kLine) g.fillRect(0, below, kWidth, kHeight - kLine - below, kBg);
    if (delete_pending >= 0 && delete_pending < count) {
        program_footer(g, "删除「" + program_items[delete_pending].name + "」？Y 删除  N 取消", kWarn);
    } else {
        program_footer(g, console::head().name.isEmpty() ? "; . 选择  Enter 运行  Del 删除"
                                                         : "; . 选择  Enter 运行  Del 删除  / 上次输出", kMuted);
    }
}

void draw_console(Gfx& g) {
    const console::View v = console::view();
    g.setFont(&cjk::cn12);
    static compose::PerUpdate<std::vector<std::pair<String, bool>>> wrapped;  // display rows: text, error
    const auto& rows = wrapped.get(g, [&] {
        std::vector<std::pair<String, bool>> out;
        for (const auto& line : v.lines) {
            if (line.text.isEmpty()) {
                out.push_back({String(), line.error});
                continue;
            }
            for (auto& part : wrap(g, line.text, kWidth - kPad * 2)) out.push_back({std::move(part), line.error});
        }
        return out;
    });
    const int total = rows.size();
    output_scroll = std::clamp(output_scroll, 0, std::max(0, total - kProgramRows));
    const int first = std::max(0, total - kProgramRows - output_scroll);
    for (int k = 0; k < kProgramRows; ++k) {
        const int i = first + k;
        band(g, kProgramTop + k * kLine - 1, kLine, kBg, [&](Gfx& b, int top) {
            if (i >= total) return;
            b.setTextColor(rows[i].second ? kDanger : kText, kBg);
            b.drawString(rows[i].first, kPad, top + 1);
        });
    }
    if (v.wait == console::Wait::Line) {
        program_footer(g, "> " + v.prompt + v.input + "_", kAccent);
    } else if (v.wait == console::Wait::Key) {
        program_footer(g, "按键继续   ` 中断", kAccent);
    } else if (v.running) {
        program_footer(g, "运行中   ` 中断", kMuted);
    } else if (!v.name.isEmpty()) {
        program_footer(g, v.status + (output_scroll ? "   ; . 滚动" : "") + "   Enter 返回列表", v.failed ? kDanger : kMuted);
    } else {
        program_footer(g, "Enter 返回列表", kMuted);
    }
}

// Redrawn on its own changes: the console's, the list's, the seconds while running.
void draw_program_page(bool force, uint32_t version_now) {
    const uint32_t console_now = console::version();
    const console::Head h = console::head();
    const uint32_t second = h.running ? millis() / 1000 : 0;
    const bool sliding = program_bar.sliding() || program_scroll.sliding();
    if (!force && version_now == drawn_version && console_now == console_drawn && second == console_second && !sliding) return;
    drawn_version = version_now;
    console_drawn = console_now;
    console_second = second;
    const Model model = snapshot();
    compose::frame([&](Gfx& g) {
        top_bar(g, model);
        if (program_list) draw_program_list(g);
        else draw_console(g);
    });
}

String key_name(const Keyboard_Class::KeysState& state) {
    String name;
    if (state.enter) name = "enter";
    else if (state.del) name = "del";
    else if (state.tab) name = "tab";
    else if (!state.word.empty()) name = state.word[0] == ' ' ? String("space") : String(state.word[0]);
    else return {};
    return state.fn ? "fn+" + name : name;
}

void open_program_item(const ProgramItem& item) {
    if (!item.app) {
        if (!programs::launch(item.name)) set_notice("正在处理上一个任务，` 可取消");
        return;
    }
    cJSON* call = cJSON_CreateObject();  // the ui package opens it on the graphics page
    cJSON_AddStringToObject(call, "tool", "write");
    cJSON* arguments = cJSON_AddObjectToObject(call, "arguments");
    cJSON_AddStringToObject(arguments, "target", ("ui://apps/" + item.name + "/open").c_str());
    cJSON_AddStringToObject(arguments, "content", "");
    cJSON_AddStringToObject(arguments, "mode", "overwrite");
    cJSON_AddBoolToObject(arguments, "confirm_required", false);
    worker::Job job;
    job.kind = worker::Kind::Call;
    job.text = json_print(call);
    cJSON_Delete(call);
    if (worker::submit(job) == 0) set_notice("正在处理上一个任务，` 可取消");
}

void program_key(const Keyboard_Class::KeysState& state, bool esc) {
    const console::Wait wait = console::waiting();
    if (wait == console::Wait::Key) {
        const String name = key_name(state);
        if (!name.isEmpty()) console::key(name);
        return;
    }
    if (wait == console::Wait::Line) {
        if (state.enter) console::submit();
        else if (state.del) console::erase();
        else {
            String typed;
            for (const char c : state.word) typed += c;
            if (!typed.isEmpty()) console::type(typed);
        }
        return;
    }
    if (console::head().running) return;  // ` interrupts it (handled before)
    if (!program_list) {
        if (has_char(state, ';')) ++output_scroll;
        else if (has_char(state, '.')) output_scroll = std::max(0, output_scroll - 1);
        else if (state.enter || esc || has_char(state, ',')) {
            program_list = true;
            program_items_stale = true;  // a run may have changed the order
        }
        drawn_version = UINT32_MAX;
        return;
    }
    const int count = program_items.size();
    if (delete_pending >= 0) {  // Del asked: Y deletes, anything else cancels
        if (has_char(state, 'y') && delete_pending < count) {
            const ProgramItem item = program_items[delete_pending];
            String result;
            if (item.app) {
                result = storage::remove("/vat/things/apps/" + item.name + ".json") ? "已删除应用「" + item.name + "」"
                                                                                     : "ERROR: 删除失败";
            } else {
                result = programs::remove(item.name);
            }
            set_notice(result.startsWith("ERROR: ") ? result.substring(7) : result, result.startsWith("ERROR"));
            refresh_program_items();
        }
        delete_pending = -1;
        drawn_version = UINT32_MAX;
        return;
    }
    if (count && state.del) {
        delete_pending = program_cursor;
        drawn_version = UINT32_MAX;
        return;
    }
    if (count && has_char(state, ';')) program_cursor = std::max(0, program_cursor - 1);
    else if (count && has_char(state, '.')) program_cursor = std::min(count - 1, program_cursor + 1);
    else if (has_char(state, '/') && !console::head().name.isEmpty()) {
        program_list = false;
        output_scroll = 0;
    } else if (state.enter && count) {
        open_program_item(program_items[program_cursor]);
    }
    drawn_version = UINT32_MAX;
}

// What the corner mascot shows for the newest entry.
mascot::State mascot_state(const Model& model) {
    if (model.timeline.empty()) return mascot::State::Idle;
    const Entry& e = model.timeline.back();
    if (e.status == Status::Failed) return mascot::State::Error;
    if (e.status == Status::Confirm || e.status == Status::Secret) return mascot::State::Wait;
    if (e.status == Status::Running && e.stage.startsWith("STT")) return mascot::State::Recognize;
    if (speech_animating()) return mascot::State::Talk;  // her words are on screen
    if (e.status != Status::Running) return mascot::State::Idle;
    if (e.stage.startsWith("RUN") || e.stage.startsWith("STEP")) return mascot::State::Execute;
    return mascot::State::Understand;
}

void render(bool force) {
    if (!screen_on) return;
    if (settings::active()) {
        settings::draw(force);
        return;
    }
    page_of(current_page).render(force);
}

void graphics_render(bool force) {
    if (overlay::open()) {
        overlay::draw(force);
        return;
    }
    switch_page(previous_page);  // its picture closed meanwhile
    render(true);
}

void program_render(bool force) {
    if (view == View::List) draw_program_page(force, version());
    else render_views(force);  // help over the program page
}

void agent_paint(Gfx& t, const Model& model) {
    const bool secret = secret_active(model);
    draw_timeline(t, model, mascot_live);
    if (secret) draw_secret(t, model);
}

void terminal_paint(Gfx& t, const Model& model) { draw_terminal(t, model); }

// The pages drawn from the model: the list view of a page (its paint), help
// and the Agent page's detail over any of them.
void render_views(bool force) {
    // The highlight or the rows move: redraw them each frame.
    if (timeline_sliding() || help_bar.sliding() || help_list_scroll.sliding()) force = true;
    // Bubbles being said: about 30 frames a second while they move.
    if (current_page == Page::Agent && view == View::List && speech_animating() && millis() - speech_frame >= 33) {
        speech_frame = millis();
        force = true;
    }
    const uint32_t current = version();
    // Mascot frames: her corner only, the page under it painted again and her over it.
    if (!force && current == drawn_version && mascot_live && mascot::due() && mascot::load()) {
        const Model model = snapshot();
        const PageSpec& under = page_of(current_page);
        compose::area({mascot::kLeft, mascot::kTop, mascot::kSize, mascot::kSize}, [&](Gfx& g) {
            if (under.paint) under.paint(g, model);  // ends with mascot::push
            else mascot::push(g);
        });
    }
    // A status item changed on its own (the minute, the battery): the bar only.
    if (!force && current == drawn_version && status::changed()) {
        const Model model = snapshot();
        compose::area({0, 0, kWidth, kBarHeight}, [&](Gfx& g) { top_bar(g, model); }, kSurface);
    }
    const bool animating = (is_busy() || has_pending()) && millis() - last_draw > 400;
    if (!force && current == drawn_version && !animating) return;
    last_draw = millis();
    if (!force && current == drawn_version) {  // animation frame: only the stage dot changes
        if (stage_dot.valid && current_page == Page::Agent && view == View::List) {
            const StageDot dot = stage_dot;
            compose::area({dot.x - 1, dot.y - 1, 3, 3}, [&](Gfx& g) {
                if ((millis() / 400) % 2) g.fillCircle(dot.x, dot.y, 1, kAccent);
            }, dot.bg);
        }
        return;
    }
    const Model model = snapshot();
    drawn_version = current;
    stage_dot.valid = false;
    const PageSpec& page = page_of(current_page);
    const bool timeline = view == View::List && current_page == Page::Agent;  // the mascot keeps the timeline company
    mascot_live = timeline && !secret_active(model) && mascot::enabled();
    if (mascot_live) {  // the card is read before the screen is composed
        mascot::request(mascot_state(model));
        // A task just finished well (not one read back at boot): a little hop of joy.
        static uint32_t cheered = UINT32_MAX;
        const Entry* newest = model.timeline.empty() ? nullptr : &model.timeline.back();
        if (newest && cheered == UINT32_MAX) cheered = newest->id;
        if (newest && newest->id != cheered && newest->status == Status::Done && !speech_animating()) {
            cheered = newest->id;
            mascot::react(mascot::State::Happy);
        }
        mascot_live = mascot::load();
    }
    compose::frame([&](Gfx& t) {
        top_bar(t, model);
        if (view == View::Help) draw_help(t);
        else if (view == View::Detail) draw_detail(t, model);
        else if (page.paint) page.paint(t, model);
    });
}

// Page side of a recording: the screen is on and current before the meter
// strip is drawn over it, and fully redrawn afterwards.
bool record(bool (*held)()) {
    speech_fast_forward();  // speaking again: what she had left to say goes into the reply box
    wake_screen();
    render(true);
    if (mascot_live) {  // the meter strip covers only part of the corner: hide it while recording
        compose::area({mascot::kLeft, mascot::kTop, mascot::kSize, mascot::kSize}, [](Gfx&) {});
        mascot_live = false;
    }
    const bool ok = recorder::record(held);
    drawn_version = UINT32_MAX;
    return ok;
}

void dismiss_overlay() {
    overlay::dismiss();
    if (current_page == Page::Graphics) switch_page(previous_page);
    drawn_version = UINT32_MAX;  // redraw the page underneath
}

bool enter_held() { return M5Cardputer.Keyboard.keysState().enter; }

unsigned long simulated_release_ms = 0;
bool simulated_hold() { return millis() < simulated_release_ms; }

// ---------------------------------------------------------------- input

void submit_or_busy(const worker::Job& job) {
    if (worker::submit(job) == 0) set_notice("正在处理上一个任务，` 可取消");
}

bool graphics_open() { return overlay::open(); }

void graphics_enter(Page from) {
    if (from != Page::Graphics) previous_page = from;  // where closing the picture returns to
}

void graphics_leave() { overlay::suspend(); }

void program_enter(Page from) {
    if (from == Page::Program) return;
    // Drawn now from the cache; loop() refreshes it a frame later if needed.
    if (!program_items_loaded || programs::generation() != program_items_gen ||
        console::head().started != program_items_run || millis() - program_items_at > 60000) {
        program_items_stale = true;
    }
}

// Off the page the list goes: its names and descriptions are a few KB that a
// task's SSH or TLS work needs more (S8 heap_low_water).  Entering shows
// 读取中… for a frame and reads it again.
void program_leave() {
    std::vector<ProgramItem>().swap(program_items);
    program_items_loaded = false;
    program_items_stale = true;
    delete_pending = -1;
}

void terminal_enter(Page) {
    if (worker::busy() || !draft_empty()) return;
    worker::submit({worker::Kind::TerminalObserve});
    last_terminal_refresh = millis();
}

void switch_page(Page next) {
    const PageSpec& to = page_of(next);
    if (to.can_enter && !to.can_enter()) return;
    const Page from = current_page;
    if (next != from) {
        const PageSpec& leaving = page_of(from);
        if (leaving.leave) leaving.leave();
        timeline_scroll.reset();
    }
    current_page = next;
    view = View::List;
    drawn_version = UINT32_MAX;
    if (to.enter) to.enter(from);
}

// Btn0: the pages in table order, skipping those that cannot be entered now
// (the graphics page without a picture).
Page next_page() {
    const int count = static_cast<int>(sizeof(kPages) / sizeof(kPages[0]));
    int at = 0;
    while (at < count && kPages[at].id != current_page) ++at;
    for (int step = 1; step <= count; ++step) {
        const PageSpec& page = kPages[(at + step) % count];
        if (!page.can_enter || page.can_enter()) return page.id;
    }
    return current_page;
}

void send_terminal(const String& text, std::vector<String> keys, bool submit) {
    worker::Job job;
    job.kind = worker::Kind::TerminalInput;
    job.text = text;
    job.keys = std::move(keys);
    job.submit = submit;
    submit_or_busy(job);
}

void move_cursor(int delta) {
    const int count = snapshot().timeline.size();
    if (count == 0) return;
    int index = cursor < 0 ? count - 1 : cursor;
    index = std::clamp(index + delta, 0, count - 1);
    cursor = index;
    drawn_version = UINT32_MAX;
}

void open_detail() {
    const Model model = snapshot();
    const int count = model.timeline.size();
    if (count == 0) return;
    const int index = cursor < 0 || cursor >= count ? count - 1 : cursor;
    build_detail(model, index);
    const Status status = model.timeline[index].status;
    if (status == Status::Running || status == Status::Confirm || status == Status::Secret) {
        detail_scroll = INT32_MAX / 2;  // a task under way: open at its newest step (draw_detail clamps)
    }
    view = View::Detail;
    drawn_version = UINT32_MAX;
}

void close_overlay() {
    view = View::List;
    drawn_version = UINT32_MAX;
}

void submit_secret(bool cancel_input) {
    worker::Job job;
    job.kind = worker::Kind::Secret;
    job.text = cancel_input ? String() : secret_buffer;
    wipe(secret_buffer);  // the copy lives only inside the job
    secret_reveal = false;
    submit_or_busy(job);
    wipe(job.text);
}

void dispatch_keys(const Keyboard_Class::KeysState& state);

// A held ; or . repeats (lists, the timeline, help, the console's output)
// after 400 ms, every 70 ms.  Not on the SSH page, where they go to the
// remote terminal, nor while a program reads single keys.
bool repeats(const Keyboard_Class::KeysState& state) {
    if (state.fn || state.ctrl || state.opt || state.enter || state.del || state.word.size() != 1) return false;
    if (state.word[0] != ';' && state.word[0] != '.') return false;
    if (current_page == Page::Terminal && !settings::active()) return false;
    return console::waiting() != console::Wait::Key;
}

void handle_keys() {
    static uint32_t held_since = 0;
    static uint32_t last_repeat = 0;
    auto& keyboard = M5Cardputer.Keyboard;
    if (keyboard.isChange()) {
        held_since = 0;
        if (!keyboard.isPressed()) return;
        const auto state = keyboard.keysState();
        dispatch_keys(state);
        if (repeats(state)) held_since = last_repeat = millis();
        return;
    }
    if (!held_since || !keyboard.isPressed()) return;
    const uint32_t now = millis();
    if (now - held_since < 400 || now - last_repeat < 70) return;
    const auto state = keyboard.keysState();
    if (!repeats(state)) {
        held_since = 0;
        return;
    }
    last_repeat = now;
    dispatch_keys(state);
}

// A picture is up: a running program reads its keys, a panel takes its own,
// any other key closes it (a running program's picture stays until it ends).
bool graphics_modal(const Keyboard_Class::KeysState& state, const Model&, bool) {
    if (!overlay::open()) return false;
    if (console::waiting() == console::Wait::Key) {  // vat.key
        const String name = key_name(state);
        if (!name.isEmpty()) console::key(name);
        return true;
    }
    if (console::active() && has_char(state, '`')) {
        action("cancel");
        return true;
    }
    if (overlay::is_panel()) {
        if (overlay::panel_key(state)) dismiss_overlay();
        else overlay::draw(false);
        return true;
    }
    if (!console::active()) dismiss_overlay();
    return true;
}

// Masked secret input takes every key while it is open.
bool agent_modal(const Keyboard_Class::KeysState& state, const Model& model, bool esc) {
    if (!secret_active(model) || view != View::List) return false;
    if (state.fn && has_char(state, 's')) secret_reveal = !secret_reveal;
    else if (esc) submit_secret(true);
    else if (state.enter) submit_secret(false);
    else if (state.del) erase_last(secret_buffer);
    else for (const char c : state.word) secret_buffer += c;
    drawn_version = UINT32_MAX;
    return true;
}

void agent_fn(const Keyboard_Class::KeysState& state, const Model& model, bool busy) {
    if (state.tab) voice_mode = voice_mode == VoiceMode::Agent ? VoiceMode::Text : VoiceMode::Agent;
    else if (state.enter && !busy && model.pending.empty()) {
        // A segment into the draft; Enter alone sends the draft.
        if (record(enter_held)) submit_or_busy({worker::Kind::DraftPcm, "agent", "/vat/cache/ptt.pcm"});
    }
    else if (has_char(state, 'l')) open_detail();
    else if (has_char(state, 'j')) close_overlay();
    else if (state.del) { agent::clear_history(); set_notice("对话记忆已清空"); }
}

void terminal_fn(const Keyboard_Class::KeysState& state, const Model& model, bool busy) {
    if (has_char(state, '=') || has_char(state, '-')) {
        static const uint8_t sizes[] = {10, 12, 14};
        const uint8_t now = config::get().terminal_font;
        int index = now == 10 ? 0 : now == 14 ? 2 : 1;
        index = constrain(index + (has_char(state, '=') ? 1 : -1), 0, 2);
        config::get().terminal_font = sizes[index];
        config::save_ui_number("terminal_font", sizes[index]);
        apply_terminal_size();
        render(true);
        if (!busy) worker::submit({worker::Kind::TerminalObserve});  // the remote window follows
    }
    else if (has_char(state, 'v')) set_draft(model.terminal_draft + local::clipboard());
    else if (has_char(state, 'r') && !busy) worker::submit({worker::Kind::TerminalObserve});
    else if (has_char(state, ';')) send_terminal("", {"up"}, false);
    else if (has_char(state, '.')) send_terminal("", {"down"}, false);
    else if (state.enter && !busy) {
        if (record(enter_held)) submit_or_busy({worker::Kind::DraftPcm, "", "/vat/cache/ptt.pcm"});
    }
}

void agent_key(const Keyboard_Class::KeysState& state, const Model& model, bool busy, bool esc) {
    if (view == View::Detail) {
        if (has_char(state, ';')) detail_scroll -= 3;
        else if (has_char(state, '.')) detail_scroll += 3;
        else if (has_char(state, ',')) close_overlay();
        drawn_version = UINT32_MAX;
        return;
    }
    if (!model.pending.empty() && (!busy || worker::asking())) {
        if (has_char(state, 'y')) { mascot::react(mascot::State::Approve); action("approve"); return; }
        if (has_char(state, 'n')) { mascot::react(mascot::State::Decline); action("reject"); return; }
        if (has_char(state, 'a')) { action("approve_all"); return; }
    }
    if (!model.agent_draft.isEmpty() && !busy && model.pending.empty()) {
        if (state.enter) {
            cursor = -1;
            submit_or_busy({worker::Kind::AgentText, take_agent_draft()});
            return;
        }
        if (esc) { take_agent_draft(); return; }
        if (state.del) {
            String draft = model.agent_draft;
            erase_last(draft);
            set_agent_draft(draft);
            return;
        }
    }
    if (has_char(state, ';')) { move_cursor(-1); return; }
    if (has_char(state, '.')) { move_cursor(1); return; }
    if (has_char(state, '/')) { open_detail(); return; }
    if (has_char(state, ',')) { cursor = -1; drawn_version = UINT32_MAX; return; }
    if (state.enter && !busy && model.pending.empty()) {
        cursor = -1;
        const bool text_mode = voice_mode == VoiceMode::Text;
        if (record(enter_held)) {
            submit_or_busy({text_mode ? worker::Kind::TranscribePcm : worker::Kind::AgentPcm, "",
                            "/vat/cache/ptt.pcm"});
        }
    }
}

// The SSH page: the keyboard types into the remote terminal.  The draft is
// local, so typing never waits for the 5 s screen refresh; sending queues
// behind it (the worker queue holds two jobs).
void terminal_key(const Keyboard_Class::KeysState& state, const Model& model, bool, bool esc) {
    if (state.ctrl && has_char(state, 'c')) { send_terminal("", {"ctrl_c"}, false); return; }
    if (esc) { send_terminal("", {"esc"}, false); return; }
    if (state.tab) { send_terminal("", {"tab"}, false); return; }
    String draft = model.terminal_draft;
    if (state.enter) {
        worker::Job job;
        job.kind = worker::Kind::TerminalInput;
        job.text = draft;  // a password draft is never displayed or logged
        job.submit = true;
        if (worker::submit(job)) take_draft();
        else set_notice("终端忙，稍后再按 Enter（草稿还在）");
        return;
    }
    if (state.del) {
        if (draft.isEmpty()) send_terminal("", {"backspace"}, false);
        else {
            erase_last(draft);
            set_draft(draft);
        }
        return;
    }
    for (const char c : state.word) draft += c;
    if (!state.word.empty()) set_draft(draft);
}

void program_page_key(const Keyboard_Class::KeysState& state, const Model&, bool, bool esc) { program_key(state, esc); }

// The keys every page shares; the rest go to the page (kPages).
void dispatch_keys(const Keyboard_Class::KeysState& state) {
    if (!screen_on) {
        wake_screen();
        render(true);
        if (!state.enter) return;
    }
    note_activity();
    if (settings::active()) {
        settings::handle(state);
        if (!settings::active()) drawn_version = UINT32_MAX;  // closed: redraw the page
        return;
    }
    const PageSpec& page = page_of(current_page);
    const Model model = snapshot();
    const bool busy = worker::busy();
    const bool esc = has_char(state, '`');
    if (page.modal && page.modal(state, model, esc)) return;
    if (esc && view == View::Help && help_detail) {  // back to the list first
        help_detail = false;
        drawn_version = UINT32_MAX;
        return;
    }
    if (esc && (view == View::Help || view == View::Detail)) {
        close_overlay();
        return;
    }
    if (esc && speech_animating()) speech_fast_forward();
    if (esc && (busy || agent::paused())) {
        action("cancel");
        return;
    }
    if (state.fn) {
        if (state.space) sleep_screen();
        else if (has_char(state, 'h')) { view = view == View::Help ? View::List : View::Help; help_page = 0; help_cursor = 0; help_detail = false; }
        else if (has_char(state, 'w')) enter_setup("设置");
        else if (has_char(state, 'a')) {  // the program page, at its list unless a program is running
            switch_page(Page::Program);
            if (!console::head().running && !program_list) {
                program_list = true;
                program_items_stale = true;
            }
        }
        else if (page.fn_key) page.fn_key(state, model, busy);
        drawn_version = UINT32_MAX;
        return;
    }
    if (state.opt && (has_char(state, ',') || has_char(state, '.'))) {
        auto& cfg = config::get();
        std::size_t index = 0;
        for (std::size_t i = 0; i < std::size(kScreenTimeouts); ++i) {
            if (kScreenTimeouts[i] == cfg.screen_timeout_seconds) index = i;
        }
        index = has_char(state, '.') ? (index + 1) % std::size(kScreenTimeouts)
                                     : (index + std::size(kScreenTimeouts) - 1) % std::size(kScreenTimeouts);
        cfg.screen_timeout_seconds = kScreenTimeouts[index];
        config::save_ui_number("screen_timeout_seconds", cfg.screen_timeout_seconds);
        set_notice("息屏时间：" + (cfg.screen_timeout_seconds ? String(cfg.screen_timeout_seconds) + " 秒" : String("永不")));
        return;
    }
    if (view == View::Help) {
        if (help_detail) {
            if (has_char(state, ';')) help_scroll -= 3;
            else if (has_char(state, '.')) help_scroll += 3;
            else if (has_char(state, ',')) help_detail = false;
        } else {
            const int before = help_page;
            if (has_char(state, ',')) help_page = std::max(0, help_page - 1);
            if (has_char(state, '/')) help_page = std::min(2, help_page + 1);
            if (help_page != before) help_cursor = 0;
            if (help_page > 0 && has_char(state, ';')) --help_cursor;
            if (help_page > 0 && has_char(state, '.')) ++help_cursor;
            if (help_page > 0 && state.enter) {
                help_detail = true;
                help_scroll = 0;
            }
            help_cursor = std::max(0, help_cursor);
        }
        drawn_version = UINT32_MAX;
        return;
    }
    if (page.key) page.key(state, model, busy, esc);
}

void apply_hardware_requests() {
    int brightness;
    if (take_brightness(brightness)) {
        M5Cardputer.Display.setBrightness(brightness);
        screen_on = true;
    }
    bool on;
    if (take_screen_power(on)) {
        if (on) wake_screen();
        else sleep_screen();
    }
    hw::play_pending_beeps();  // between recordings: speaker and microphone share I2S
    // A foreground run started: its console.  Before the overlay, so a run that
    // draws (gfx.present) in the same loop ends on its picture, not under it.
    if (console::take_show_request()) {
        if (current_page != Page::Program) switch_page(Page::Program);
        program_list = false;
        output_scroll = 0;
        drawn_version = UINT32_MAX;
        wake_screen();
    }
    Overlay incoming;
    settings::poll();
    if (take_overlay(incoming)) {
        if (incoming.kind == Overlay::Kind::None) {
            if (overlay::open()) dismiss_overlay();
        } else {
            const bool raise = incoming.raise;
            const bool fresh = overlay::show(std::move(incoming));
            if ((fresh || raise) && !settings::active() && current_page != Page::Graphics) {
                switch_page(Page::Graphics);  // a refresh leaves you where you are
            }
            if (current_page == Page::Graphics) drawn_version = UINT32_MAX;
            wake_screen();
            note_activity();
        }
    }
    const console::Wait wait = console::waiting();
    if (wait == console::Wait::Line && current_page == Page::Graphics) {  // typing needs the console
        input_from_graphics = true;
        switch_page(Page::Program);
    } else if (wait == console::Wait::None && input_from_graphics) {
        input_from_graphics = false;
        if (current_page == Page::Program && overlay::open()) switch_page(Page::Graphics);
    }
}

}  // namespace

void begin() {
    init_model();
    apply_terminal_size();
    load_timeline();
    last_activity = millis();
}

void show_ready() {
    set_notice("");
    drawn_version = UINT32_MAX;
}

void enter_setup(const String& reason) { settings::open(reason); }

Page page() { return current_page; }

String action(const String& name) {
    if (name == "approve" || name == "reject" || name == "approve_all") {
        if (const uint32_t asking = worker::answer(name)) return String(asking);  // a job waiting for it
        if (!has_pending()) return "no pending";
        const worker::Kind kind = name == "approve" ? worker::Kind::Approve
                                  : name == "reject" ? worker::Kind::Reject
                                                     : worker::Kind::ApproveAll;
        const uint32_t id = worker::submit({kind});
        return id ? String(id) : String("busy");
    }
    if (name == "cancel") {
        if (!worker::busy() && agent::paused()) {
            const uint32_t id = worker::submit({worker::Kind::Abort});
            return id ? String("aborted") : String("busy");
        }
        if (!worker::busy()) return "idle";
        cancel::request();
        set_stage("CANCELLING");
        return "cancelling";
    }
    if (name == "page_agent") switch_page(Page::Agent);
    else if (name == "page_ssh") switch_page(Page::Terminal);
    else if (name == "page_program") switch_page(Page::Program);
    else if (name == "page_graphics") switch_page(Page::Graphics);
    else if (name == "toggle") switch_page(next_page());
    else if (name == "cursor_up") move_cursor(-1);
    else if (name == "cursor_down") move_cursor(1);
    else if (name == "cursor_latest") cursor = -1;
    else if (name == "open_detail") open_detail();
    else if (name == "close") close_overlay();
    else if (name == "help") { view = view == View::Help ? View::List : View::Help; help_page = 0; help_cursor = 0; help_detail = false; }
    else if (name == "help_next") help_page = std::min(2, help_page + 1);
    else if (name == "detail_up" || name == "detail_down") {  // SSH page feed/raw
        worker::terminal_detail() = name == "detail_up" ? 1 : 0;
        if (!worker::busy()) worker::submit({worker::Kind::TerminalObserve});
    }
    else if (name == "wake") wake_screen();
    else if (name == "clear_history") {
        if (worker::busy()) return "busy";
        agent::clear_history();
        set_notice("对话记忆已清空");
    }
    else if (name == "mic_test") return recorder::mic_test();
    else if (name == "compose_bench") {  // how long the current page takes to compose (V075_PLAN E0)
        if (settings::active() || current_page == Page::Graphics) return "only on Agent, SSH or program pages";
        auto run = [](bool push_all) {
            const uint32_t started = millis();
            for (int i = 0; i < 10; ++i) {
                if (push_all) compose::invalidate();
                render(true);
            }
            return (millis() - started) / 10.0f;
        };
        const float pushed = run(true);
        const float skipped = run(false);
        return "{\"page\":\"" + String(page_name(current_page)) + "\",\"push_all_ms\":" + String(pushed, 1) +
               ",\"unchanged_ms\":" + String(skipped, 1) + ",\"display\":" + compose::stats_json() + "}";
    }
    else if (name == "record_test") {
        if (worker::busy()) return "busy";
        simulated_release_ms = millis() + 2000;
        const bool ok = record(simulated_hold);
        File file = storage::fs().open("/vat/cache/ptt.pcm", FILE_READ);
        const size_t size = file ? file.size() : 0;
        if (file) file.close();
        drawn_version = UINT32_MAX;
        return "{\"ok\":" + String(ok ? "true" : "false") + ",\"bytes\":" + String(size) +
               ",\"seconds\":" + String(size / 32000.0, 2) + "}";
    }
    else return "unknown action";
    drawn_version = UINT32_MAX;
    return "ok";
}

// One key press from the web API, through the same handler as the keyboard:
// "fn+w", "enter", "del", "esc", "fn+shift" or plain text ("abc").
String press(const String& spec) {
    Keyboard_Class::KeysState state;
    String rest = spec;
    for (;;) {
        if (rest.startsWith("fn+") && rest.length() > 3) { state.fn = true; rest = rest.substring(3); }
        else if (rest == "shift" || rest.startsWith("shift+")) { state.shift = true; rest = rest.substring(rest == "shift" ? 5 : 6); }
        else break;
    }
    if (rest == "enter") state.enter = true;
    else if (rest == "del") state.del = true;
    else if (rest == "esc") state.word.push_back('`');
    else for (const char c : rest) state.word.push_back(c);
    if (!screen_on) wake_screen();  // a waking key is swallowed; injected keys must all land
    note_activity();
    dispatch_keys(state);
    render(true);
    return "ok";
}

namespace {  // the pages' web screen model (declared with the page table)

String plain_header(const Model&) { return page_name(current_page); }
String terminal_header(const Model& model) { return "SSH " + model.terminal_title; }
String program_header(const Model&) { return String(page_name(current_page)) + " " + console::head().name; }

String agent_body(const Model& model) {
    String body;
    if (view == View::Detail) {
        for (const auto& line : detail_lines) body += line.first + "\n";
    } else {
        for (const auto& e : model.timeline) body += e.time + " " + e.text + " | " + e.summary + "\n";
    }
    return body;
}

String terminal_body(const Model& model) { return model.terminal_text; }

String program_body(const Model&) {
    String body;
    if (program_list) {
        for (const auto& item : program_items) body += String(item.app ? "[应用] " : "[程序] ") + item.name + "\n";
    } else {
        for (const auto& line : console::view().lines) body += line.text + "\n";
    }
    return body;
}

}  // namespace

String screen_text() {
    const Model model = snapshot();
    const PageSpec& page = page_of(current_page);
    cJSON* root = cJSON_CreateObject();
    const char* view_name = view == View::Help ? "help" : view == View::Detail ? "detail"
                            : secret_active(model) ? "secret" : "list";
    cJSON_AddStringToObject(root, "page", page.web_id);
    cJSON_AddStringToObject(root, "view", view_name);
    const char* mascot_name = mascot::describe();  // read-only (web requests run in the main loop, like the page)
    cJSON_AddStringToObject(root, "mascot", mascot_live || strcmp(mascot_name, "off") == 0 ? mascot_name : "hidden");
    cJSON_AddStringToObject(root, "header", page.header(model).c_str());
    cJSON_AddStringToObject(root, "status", status::line().c_str());  // the top bar's items
    cJSON_AddStringToObject(root, "notice", model.notice.c_str());  // the bottom line ("" when none)
    const String body = view == View::Detail ? agent_body(model) : page.body ? page.body(model) : String();
    cJSON_AddStringToObject(root, "body", body.c_str());
    cJSON_AddNumberToObject(root, "entries", model.timeline.size());
    cJSON_AddNumberToObject(root, "cursor", cursor);
    cJSON_AddBoolToObject(root, "busy", model.busy);
    cJSON_AddBoolToObject(root, "setup", settings::active());
    cJSON_AddStringToObject(root, "overlay", overlay::name());
    {
        const console::Head h = console::head();
        const console::Wait w = console::waiting();
        cJSON* c = cJSON_AddObjectToObject(root, "console");
        cJSON_AddStringToObject(c, "program", h.name.c_str());
        cJSON_AddBoolToObject(c, "running", h.running);
        cJSON_AddStringToObject(c, "status", h.status.c_str());
        cJSON_AddStringToObject(c, "wait", w == console::Wait::Line ? "line" : w == console::Wait::Key ? "key" : "");
        cJSON_AddBoolToObject(c, "list", program_list);
    }
    {  // the Agent page's speech: bubbles on screen, sentences waiting, the reply box so far
        static const char* const kPhases[] = {"typing", "holding", "floating", "popping", "settling"};
        cJSON* sp = cJSON_AddObjectToObject(root, "speech");
        cJSON_AddNumberToObject(sp, "entry", speech_id);
        cJSON* bubbles = cJSON_AddArrayToObject(sp, "bubbles");
        for (const auto& b : player.bubbles()) {
            cJSON* item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "text", b.text.c_str());
            cJSON_AddStringToObject(item, "phase", kPhases[static_cast<int>(b.phase)]);
            cJSON_AddNumberToObject(item, "shown", b.shown);
            cJSON_AddItemToArray(bubbles, item);
        }
        cJSON_AddNumberToObject(sp, "waiting", player.waiting());
        cJSON* box = cJSON_AddArrayToObject(sp, "spoken");
        for (const auto& line : spoken) cJSON_AddItemToArray(box, cJSON_CreateString(line.c_str()));
    }
    cJSON_AddNumberToObject(root, "canvas_frame", overlay::canvas_frame());
    cJSON_AddStringToObject(root, "canvas_error", overlay::canvas_error());
    settings::describe(root);
    cJSON_AddBoolToObject(root, "screen_on", screen_on);
    cJSON* pending = cJSON_AddArrayToObject(root, "pending");
    for (const auto& item : model.pending) cJSON_AddItemToArray(pending, cJSON_CreateString(item.summary.c_str()));
    cJSON_AddStringToObject(root, "secret_prompt",
                            model.pending.empty() ? "" : model.pending.front().secret_prompt.c_str());
    cJSON_AddBoolToObject(root, "terminal_password", model.terminal_password);
    cJSON_AddStringToObject(root, "draft", model.terminal_password ? "" : model.terminal_draft.c_str());
    cJSON_AddNumberToObject(root, "help_page", view == View::Help ? help_page + 1 : 0);
    const String json = json_print(root);
    cJSON_Delete(root);
    return json;
}

void loop() {
    const bool button = M5Cardputer.BtnA.wasPressed() && !settings::active();
    if (button) {  // round the pages; a picture stays open on the graphics page
        wake_screen();
        switch_page(next_page());
    }
    handle_keys();
    apply_hardware_requests();
    hw::loop();
    timer::loop();
    registry::loop();
    const auto& cfg = config::get();
    if (screen_on && cfg.screen_timeout_seconds > 0 && !worker::busy() && !has_pending() &&
        millis() - last_activity > cfg.screen_timeout_seconds * 1000UL) {
        sleep_screen();
    }
    if (!settings::active() && current_page == Page::Terminal && screen_on && !worker::busy() &&
        millis() - last_terminal_refresh > kTerminalRefreshMs && draft_empty()) {
        last_terminal_refresh = millis();
        worker::submit({worker::Kind::TerminalObserve});
    }
    if (worker::busy()) note_activity();
    speech_pump();
    if (speech_animating()) note_activity();  // the screen stays on while she talks
    refresh_detail();
    render();
    // A program saved or removed while the page is open (the agent wrote one): the
    // list was only checked when the page was entered.
    if (current_page == Page::Program && program_items_loaded && programs::generation() != program_items_gen) {
        program_items_stale = true;
    }
    // The program list, once the page (from the cache) is on screen.
    if (current_page == Page::Program && program_list && program_items_stale &&
        !settings::active()) {
        refresh_program_items();
        drawn_version = UINT32_MAX;
    }
}

}  // namespace vat::ui
