// Host tests for the Agent page's speech (speech.cpp).  Included by
// host_test.cpp; uses its CHECK macro.
#include "speech.h"

namespace {

// Feeds `text` to a new Splitter `step` characters at a time, then finishes it.
std::vector<String> split(const String& text, std::size_t step = 3, bool* dropped = nullptr) {
    vat::speech::Splitter s;
    std::vector<String> out;
    const std::size_t n = vat::speech::chars(text);
    String rest = text;
    for (std::size_t i = 0; i < n; i += step) {
        const String piece = vat::speech::head_chars(rest, step);
        rest = rest.substring(piece.length());
        s.feed(piece, out);
    }
    s.finish(out);
    if (dropped) *dropped = s.dropped();
    return out;
}

bool same(const std::vector<String>& got, const std::vector<String>& want) {
    if (got.size() != want.size()) {
        std::printf("  got %zu:", got.size());
        for (const auto& g : got) std::printf(" [%s]", g.c_str());
        std::printf("\n");
        return false;
    }
    for (std::size_t i = 0; i < got.size(); ++i) {
        if (got[i] != want[i]) {
            std::printf("  [%zu] got [%s] want [%s]\n", i, got[i].c_str(), want[i].c_str());
            return false;
        }
    }
    return true;
}

void speech_tests() {
    using namespace vat::speech;

    CHECK(chars("ab中文") == 4 && head_chars("ab中文", 3) == "ab中" && head_chars("ab", 5) == "ab");

    // Sentence ends, in any delta size.
    for (std::size_t step : {1u, 2u, 3u, 5u, 100u}) {
        CHECK(same(split("明天会下小雨。气温在 12 到 16 度之间！出门记得带伞哦？", step),
                   {"明天会下小雨。", "气温在 12 到 16 度之间！", "出门记得带伞哦？"}));
    }
    CHECK(same(split("他说“好。”然后走了。"), {"他说“好。”", "然后走了。"}));          // closing quote stays
    CHECK(same(split("嗯……好吧。"), {"嗯……", "好吧。"}));                              // runs of end marks
    CHECK(same(split("第一行\n第二行"), {"第一行", "第二行"}));                          // a line ends a sentence
    CHECK(same(split("没有句号的结尾"), {"没有句号的结尾"}));                            // finish() says the rest
    CHECK(same(split("  \n\n空行之后。\n"), {"空行之后。"}));

    // Too long: at a comma past 40 characters, else anyway past 48.
    {
        const String a = "这一句比较长，用来看超过四十个字的句子会不会在逗号的地方被切开，切开以后还能不能读顺。";
        const auto got = split(a, 4);
        CHECK(got.size() == 2);
        CHECK(got.size() == 2 && got[0] == "这一句比较长，用来看超过四十个字的句子会不会在逗号的地方被切开，" &&
              got[1] == "切开以后还能不能读顺。");
        String long_cn;
        for (int i = 0; i < 60; ++i) long_cn += "字";
        const auto hard = split(long_cn + "。", 7);
        CHECK(hard.size() == 2 && chars(hard[0]) == Splitter::kHardMax && chars(hard[1]) == 13);
    }

    // Markdown marks go; a code block becomes one bubble.
    CHECK(same(split("**重点**：记得带伞。"), {"重点：记得带伞。"}));
    CHECK(same(split("- 第一条\n- 第二条\n* 第三条"), {"· 第一条", "· 第二条", "· 第三条"}));
    CHECK(same(split("## 标题\n正文在这里。"), {"标题", "正文在这里。"}));
    CHECK(same(split("用 `print` 打印。"), {"用 print 打印。"}));
    CHECK(same(split("-1 度，有点冷。"), {"-1 度，有点冷。"}));
    for (std::size_t step : {1u, 4u, 50u}) {
        CHECK(same(split("可以这样写：\n```lua\nprint(\"hi\")\n# 注释\n```\n运行后会打印 hi。", step),
                   {"可以这样写：", "（代码，见详细页）", "运行后会打印 hi。"}));
    }

    // A tool call written as text is never said, wherever the deltas break.
    for (std::size_t step : {1u, 2u, 3u, 7u}) {
        bool dropped = false;
        CHECK(same(split("我来处理。<｜DSML｜function_calls><｜DSML｜invoke name=\"read\">x", step, &dropped),
                   {"我来处理。"}));
        CHECK(dropped);
        CHECK(same(split("好的<｜DSML｜invoke name=\"x\">", step, &dropped), {"好的"}) && dropped);
    }
    // A '<' that is not markup is said at the end, and a forced cut never passes it.
    {
        String s = "温度";
        for (int i = 0; i < 10; ++i) s += "很";
        s += " < 20 时";
        for (int i = 0; i < 40; ++i) s += "长";
        s += "。";
        const auto got = split(s, 3);
        CHECK(!got.empty() && got.back().endsWith("长。"));
        for (const auto& g : got) CHECK(g.indexOf("<") < 0 || g.endsWith("。"));
    }

    // Player: one bubble's life.
    {
        Player p;
        p.push("一二三", 0);
        CHECK(p.bubbles().size() == 1 && p.bubbles()[0].phase == Phase::Typing && p.bubbles()[0].shown == 0);
        p.tick(80);
        CHECK(p.bubbles()[0].shown == 2);
        p.tick(120);
        CHECK(p.bubbles()[0].phase == Phase::Holding && p.bubbles()[0].shown == 3);
        p.tick(120 + 1099);
        CHECK(p.bubbles()[0].phase == Phase::Holding);  // 800 + 3 × 100
        p.tick(120 + 1100);
        CHECK(p.bubbles()[0].phase == Phase::Floating);
        p.tick(1220 + 250);
        CHECK(p.bubbles()[0].phase == Phase::Popping);
        p.tick(1220 + 400);
        CHECK(p.bubbles()[0].phase == Phase::Settling && p.take_settled().empty());
        p.tick(1220 + 550);
        CHECK(p.idle());
        const auto settled = p.take_settled();
        CHECK(settled.size() == 1 && settled[0] == "一二三" && p.take_settled().empty());
    }
    // The next sentence starts as the one before floats off; order is kept.
    {
        Player p;
        p.push("甲。", 0);
        p.push("乙。", 10);
        CHECK(p.bubbles().size() == 1 && p.waiting() == 1);
        p.tick(80 + 1000);  // typed 80, held 800 + 200
        CHECK(p.bubbles().size() == 2 && p.bubbles()[0].phase == Phase::Floating && p.bubbles()[1].phase == Phase::Typing);
        CHECK(p.bubbles()[1].text == "乙。" && p.waiting() == 0);
        p.tick(100000);
        const auto settled = p.take_settled();
        CHECK(p.idle() && settled.size() == 2 && settled[0] == "甲。" && settled[1] == "乙。");
    }
    // A backlog shortens the hold; reduced animation halves everything; off skips the bubbles.
    {
        Player slow, busy;
        slow.push("一二三", 0);
        busy.push("一二三", 0);
        for (int i = 0; i < 6; ++i) busy.push("后面的句子。", 0);  // 6 waiting: hold × 3 / 6
        slow.tick(120 + 600);
        busy.tick(120 + 600);
        CHECK(slow.bubbles()[0].phase == Phase::Holding && busy.bubbles()[0].phase == Phase::Floating);

        Player half;
        half.set_level(1);
        half.push("一二三", 0);
        half.tick(60);
        CHECK(half.bubbles()[0].phase == Phase::Holding);

        Player off;
        off.set_level(0);
        off.push("直接进历史。", 0);
        CHECK(off.idle() && off.take_settled().size() == 1);
    }
    // Fast-forward: everything to the history at once, in order.
    {
        Player p;
        p.push("一。", 0);
        p.push("二。", 0);
        p.push("三。", 0);
        p.tick(80 + 1000);
        p.fast_forward();
        const auto settled = p.take_settled();
        CHECK(p.idle() && settled.size() == 3 && settled[0] == "一。" && settled[1] == "二。" && settled[2] == "三。");
    }
}

}  // namespace
