#pragma once

// A streamed chat completion ("stream": true): the response arrives as
// server-sent events, one JSON chunk per `data:` line, ending with
// `data: [DONE]`.  SseLines cuts the bytes into those payloads; Message puts
// the chunks back together into the same assistant message the API returns
// without streaming, so everything after the request stays as it was.  The
// text is handed on as it arrives (Say), for the Agent page to show.
//
// Portable (no network, no display): tests/host covers both.
#include <Arduino.h>
#include <cJSON.h>

#include <cstddef>
#include <functional>
#include <vector>

namespace vat::model_stream {

class SseLines {
public:
    using Payload = std::function<bool(const String& data)>;  // false: stop

    // Bytes as they come; each complete `data:` line goes to `payload`.  False
    // when it said stop, a line ran over the limit, or [DONE] came earlier.
    bool feed(const char* bytes, std::size_t n, const Payload& payload);
    bool done() const { return done_; }       // `data: [DONE]` seen
    bool overflow() const { return overflow_; }

    static constexpr std::size_t kMaxLine = 16384;  // one chunk; a program's source comes in many

private:
    bool line(const Payload& payload);
    String line_;
    bool done_ = false;
    bool overflow_ = false;
    bool stopped_ = false;
};

class Message {
public:
    using Say = std::function<void(const String& delta)>;

    // One chunk ({"choices":[{"delta":{...}}]}).  An error object, or JSON that
    // is not a chunk, sets error() and returns false.
    bool apply(const String& json, const Say& say = nullptr);

    // The assistant message (role, content, reasoning_content when there was
    // any, tool_calls when there were any, finish_reason: "length" means the
    // token limit cut it, possibly all spent on thinking); the caller deletes it.
    cJSON* finish() const;

    bool any() const { return any_; }  // a delta arrived (a retry would repeat it)
    const String& error() const { return error_; }
    const String& content() const { return content_; }
    const String& finish_reason() const { return finish_reason_; }

private:
    struct Call {
        int index = 0;
        String id;
        String name;
        String arguments;
    };
    Call& call(int index);

    String content_;
    String reasoning_;
    std::vector<Call> calls_;
    String finish_reason_;
    String error_;
    bool any_ = false;
};

}  // namespace vat::model_stream
