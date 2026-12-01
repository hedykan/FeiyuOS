// Host tests for streamed chat completions (model_stream.cpp).  Included by
// host_test.cpp; uses its CHECK macro.
#include <algorithm>
#include <iterator>

#include "model_stream.h"

namespace {

// Feeds `text` to `sse` in pieces of `step` bytes; collects the payloads.
std::vector<String> sse_payloads(const std::string& text, std::size_t step, vat::model_stream::SseLines& sse) {
    std::vector<String> out;
    for (std::size_t i = 0; i < text.size(); i += step) {
        const std::size_t n = std::min(step, text.size() - i);
        if (!sse.feed(text.data() + i, n, [&](const String& data) {
                out.push_back(data);
                return true;
            })) {
            break;
        }
    }
    return out;
}

void model_stream_tests() {
    using vat::json_str;
    using vat::model_stream::Message;
    using vat::model_stream::SseLines;

    // Lines split anywhere, CRLF, comments, blank lines, [DONE] ends it.
    const std::string events =
        ": keep-alive\r\n"
        "data: {\"a\":1}\r\n\r\n"
        "data:{\"b\":2}\n\n"
        "event: ping\n"
        "data: {\"c\":\"中文\"}\n\n"
        "data: [DONE]\n\n"
        "data: {\"after\":1}\n\n";
    for (std::size_t step : {1u, 2u, 3u, 7u, 64u, 4096u}) {
        SseLines sse;
        const auto got = sse_payloads(events, step, sse);
        CHECK(got.size() == 3);
        CHECK(got.size() == 3 && got[0] == "{\"a\":1}" && got[1] == "{\"b\":2}" && got[2] == "{\"c\":\"中文\"}");
        CHECK(sse.done() && !sse.overflow());
    }
    {  // the receiver can stop it
        SseLines sse;
        int seen = 0;
        const std::string two = "data: 1\n\ndata: 2\n\n";
        CHECK(!sse.feed(two.data(), two.size(), [&](const String&) { return ++seen < 1; }));
        CHECK(seen == 1 && !sse.done());
    }
    {  // a line over the limit
        SseLines sse;
        const std::string big = "data: " + std::string(SseLines::kMaxLine + 10, 'x');
        CHECK(!sse.feed(big.data(), big.size(), [](const String&) { return true; }));
        CHECK(sse.overflow());
    }

    // Text arrives in pieces and is handed on as it comes.
    {
        Message m;
        String said;
        CHECK(!m.any());
        CHECK(m.apply(R"({"choices":[{"delta":{"role":"assistant","content":""}}]})", [&](const String& d) { said += d; }));
        CHECK(!m.any());
        CHECK(m.apply(R"({"choices":[{"delta":{"reasoning_content":"Think."}}]})", [&](const String& d) { said += d; }));
        CHECK(m.apply(R"({"choices":[{"delta":{"content":"明天"}}]})", [&](const String& d) { said += "|" + d; }));
        CHECK(m.apply(R"({"choices":[{"delta":{"content":"小雨。"},"finish_reason":"stop"}]})", [&](const String& d) { said += "|" + d; }));
        CHECK(m.apply(R"({"choices":[],"usage":{"total_tokens":9}})"));
        CHECK(m.any() && said == "|明天|小雨。" && m.content() == "明天小雨。" && m.finish_reason() == "stop");
        cJSON* message = m.finish();
        CHECK(json_str(message, "role") == "assistant" && json_str(message, "content") == "明天小雨。");
        CHECK(json_str(message, "reasoning_content") == "Think.");
        CHECK(!cJSON_GetObjectItemCaseSensitive(message, "tool_calls"));
        cJSON_Delete(message);
    }

    // Tool calls: id and name once, arguments in pieces, two calls interleaved, put in index order.
    {
        Message m;
        CHECK(m.apply(R"({"choices":[{"delta":{"tool_calls":[{"index":1,"id":"call_b","type":"function","function":{"name":"exec","arguments":""}}]}}]})"));
        CHECK(m.apply(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"id":"call_a","type":"function","function":{"name":"read","arguments":"{\"tar"}}]}}]})"));
        CHECK(m.apply(R"({"choices":[{"delta":{"tool_calls":[{"index":1,"function":{"arguments":"{\"program\":\"df\"}"}}]}}]})"));
        CHECK(m.apply(R"({"choices":[{"delta":{"tool_calls":[{"index":0,"function":{"arguments":"get\":\"settings://\"}"}}]},"finish_reason":"tool_calls"}]})"));
        cJSON* message = m.finish();
        const cJSON* calls = cJSON_GetObjectItemCaseSensitive(message, "tool_calls");
        CHECK(cJSON_GetArraySize(calls) == 2);
        const cJSON* first = cJSON_GetArrayItem(calls, 0);
        const cJSON* second = cJSON_GetArrayItem(calls, 1);
        CHECK(json_str(first, "id") == "call_a" && json_str(first, "type") == "function");
        const cJSON* f1 = cJSON_GetObjectItemCaseSensitive(first, "function");
        CHECK(json_str(f1, "name") == "read" && json_str(f1, "arguments") == "{\"target\":\"settings://\"}");
        const cJSON* f2 = cJSON_GetObjectItemCaseSensitive(second, "function");
        CHECK(json_str(second, "id") == "call_b" && json_str(f2, "name") == "exec");
        CHECK(json_str(f2, "arguments") == "{\"program\":\"df\"}");
        CHECK(json_str(message, "content").isEmpty() && m.finish_reason() == "tool_calls");
        cJSON_Delete(message);
    }

    // Errors in the stream, and chunks that are not chunks.
    {
        Message m;
        CHECK(!m.apply(R"({"error":{"message":"Insufficient Balance","type":"x"}})"));
        CHECK(m.error() == "Insufficient Balance");
        Message n;
        CHECK(!n.apply("not json"));
        CHECK(n.error().startsWith("stream chunk is not JSON"));
        Message o;
        CHECK(o.apply("{}") && o.error().isEmpty() && !o.any());  // a stray object is ignored
    }

    // Recorded streams: three from the real API (a tool call; thinking then
    // text; thinking that used up max_tokens, so no text at all) and one from
    // tools/mock_model.py, fed 37 bytes at a time (cut inside
    // events and inside characters).
    struct Recorded {
        const char* file;
        const char* call;      // the tool called, "" for none
        const char* argument;  // a piece its arguments contain
        bool thought;
        const char* says;      // a piece the text contains
        const char* reason;    // finish_reason
    };
    for (const Recorded& r : {Recorded{"stream_deepseek_call.sse", "read", "device://local/battery", false, "", "tool_calls"},
                              Recorded{"stream_deepseek_think_text.sse", "", "", true, "2", "stop"},
                              Recorded{"stream_deepseek_think_length.sse", "", "", true, "", "length"},
                              Recorded{"stream_mock_think_call.sse", "read", "device://local/battery", true, "", "tool_calls"}}) {
        std::ifstream in(fixture_dir + "/" + r.file, std::ios::binary);
        const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        CHECK(!raw.empty());
        SseLines sse;
        Message m;
        String said;
        bool ok = true;
        for (std::size_t i = 0; i < raw.size() && ok; i += 37) {
            ok = sse.feed(raw.data() + i, std::min<std::size_t>(37, raw.size() - i), [&](const String& data) {
                return m.apply(data, [&](const String& d) { said += d; });
            });
        }
        CHECK(sse.done() && m.error().isEmpty());
        cJSON* message = m.finish();
        const cJSON* calls = cJSON_GetObjectItemCaseSensitive(message, "tool_calls");
        if (*r.call) {
            const cJSON* function = cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(calls, 0), "function");
            CHECK(cJSON_GetArraySize(calls) == 1 && json_str(function, "name") == r.call);
            cJSON* arguments = cJSON_Parse(json_str(function, "arguments").c_str());
            CHECK(cJSON_IsObject(arguments) && json_str(arguments, "target") == r.argument);
            cJSON_Delete(arguments);
        } else {
            CHECK(!calls);
        }
        CHECK(m.finish_reason() == r.reason && json_str(message, "finish_reason") == r.reason);
        if (String(r.reason) == "length") CHECK(m.content().isEmpty());
        CHECK(json_str(message, "reasoning_content").isEmpty() != r.thought);
        CHECK(said == m.content() && m.content().indexOf(r.says) >= 0);
        cJSON_Delete(message);
    }
}

}  // namespace
