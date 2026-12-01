#include "model_stream.h"

#include <algorithm>

#include "common.h"

namespace vat::model_stream {

bool SseLines::feed(const char* bytes, std::size_t n, const Payload& payload) {
    if (stopped_ || done_ || overflow_) return false;
    std::size_t from = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (bytes[i] != '\n') continue;
        if (line_.length() + (i - from) > kMaxLine) {
            overflow_ = true;
            return false;
        }
        line_.concat(bytes + from, i - from);
        from = i + 1;
        if (!line(payload)) return false;
    }
    if (n > from) {
        if (line_.length() + (n - from) > kMaxLine) {
            overflow_ = true;
            return false;
        }
        line_.concat(bytes + from, n - from);
    }
    return true;
}

// One line (without its \n).  Only `data:` lines carry anything; blank lines
// end an event, `:` lines are comments (keep-alives), other fields are unused.
bool SseLines::line(const Payload& payload) {
    String text = line_;
    line_ = String();
    if (text.endsWith("\r")) text.remove(text.length() - 1);
    if (!text.startsWith("data:")) return true;
    String data = text.substring(5);
    if (data.startsWith(" ")) data.remove(0, 1);
    if (data == "[DONE]") {
        done_ = true;
        return false;
    }
    if (data.isEmpty()) return true;
    if (!payload(data)) {
        stopped_ = true;
        return false;
    }
    return true;
}

Message::Call& Message::call(int index) {
    for (auto& c : calls_) {
        if (c.index == index) return c;
    }
    calls_.push_back(Call{});
    calls_.back().index = index;
    return calls_.back();
}

bool Message::apply(const String& json, const Say& say) {
    cJSON* chunk = cJSON_Parse(json.c_str());
    if (!cJSON_IsObject(chunk)) {
        cJSON_Delete(chunk);
        error_ = "stream chunk is not JSON: " + utf8_head(json, 120);
        return false;
    }
    if (const cJSON* error = cJSON_GetObjectItemCaseSensitive(chunk, "error")) {
        const String message = json_str(error, "message");
        error_ = message.isEmpty() ? utf8_head(json, 160) : utf8_head(message, 160);
        cJSON_Delete(chunk);
        return false;
    }
    const cJSON* choices = cJSON_GetObjectItemCaseSensitive(chunk, "choices");
    const cJSON* choice = cJSON_IsArray(choices) ? cJSON_GetArrayItem(choices, 0) : nullptr;
    if (!choice) {  // a usage-only chunk, or a keep-alive object
        cJSON_Delete(chunk);
        return true;
    }
    const String reason = json_str(choice, "finish_reason");
    if (!reason.isEmpty()) finish_reason_ = reason;
    const cJSON* delta = cJSON_GetObjectItemCaseSensitive(choice, "delta");
    if (cJSON_IsObject(delta)) {
        const String text = json_str(delta, "content");
        if (!text.isEmpty()) {
            any_ = true;
            content_ += text;
            if (say) say(text);
        }
        const String thought = json_str(delta, "reasoning_content");
        if (!thought.isEmpty()) {
            any_ = true;
            reasoning_ += thought;
        }
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(delta, "tool_calls")) {
            any_ = true;
            const cJSON* index = cJSON_GetObjectItemCaseSensitive(item, "index");
            Call& c = call(cJSON_IsNumber(index) ? index->valueint : static_cast<int>(calls_.size()));
            const String id = json_str(item, "id");
            if (c.id.isEmpty() && !id.isEmpty()) c.id = id;
            const cJSON* function = cJSON_GetObjectItemCaseSensitive(item, "function");
            const String name = json_str(function, "name");
            if (c.name.isEmpty() && !name.isEmpty()) c.name = name;
            c.arguments += json_str(function, "arguments");
        }
    }
    cJSON_Delete(chunk);
    return true;
}

cJSON* Message::finish() const {
    cJSON* message = cJSON_CreateObject();
    cJSON_AddStringToObject(message, "role", "assistant");
    cJSON_AddStringToObject(message, "content", content_.c_str());
    if (!reasoning_.isEmpty()) cJSON_AddStringToObject(message, "reasoning_content", reasoning_.c_str());
    if (!finish_reason_.isEmpty()) cJSON_AddStringToObject(message, "finish_reason", finish_reason_.c_str());
    if (!calls_.empty()) {
        std::vector<const Call*> ordered;
        for (const auto& c : calls_) ordered.push_back(&c);
        std::sort(ordered.begin(), ordered.end(), [](const Call* a, const Call* b) { return a->index < b->index; });
        cJSON* list = cJSON_AddArrayToObject(message, "tool_calls");
        for (const Call* c : ordered) {
            cJSON* item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "id", c->id.c_str());
            cJSON_AddStringToObject(item, "type", "function");
            cJSON* function = cJSON_AddObjectToObject(item, "function");
            cJSON_AddStringToObject(function, "name", c->name.c_str());
            cJSON_AddStringToObject(function, "arguments", c->arguments.c_str());
            cJSON_AddItemToArray(list, item);
        }
    }
    return message;
}

}  // namespace vat::model_stream
