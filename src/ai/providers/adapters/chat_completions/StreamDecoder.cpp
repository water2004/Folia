module folia.ai.providers;
import std;
import :dispatch;
import :chat_completions;
import :json;
import :chat_activity;

namespace folia::ai {
using namespace chat_completions;

class ChatDecoder final : public IResponseDecoder {
    std::map<int, ToolCall> calls_;
    ModelResult result_;
    bool sawFinish_{}, sawDone_{}, failed_{};
    std::string text_;
    [[noreturn]] void Fail() {
        failed_ = true;
        Invalid();
    }

  public:
    std::vector<StreamEvent> OnEvent(SseEvent const& event) override {
        if (failed_ || sawDone_)
            Fail();
        if (event.data == "[DONE]") {
            sawDone_ = true;
            return {};
        }
        Json data;
        try {
            data = ParseJson(event.data);
        } catch (...) {
            Fail();
        }
        std::vector<StreamEvent> out;
        if (data.is_string() && data.get<std::string>() == "[DONE]") {
            sawDone_ = true;
            return out;
        }
        if (!data.is_object() || (data.contains("error") && !data["error"].is_null()))
            Fail();
        if (data.contains("id") && data["id"].is_string() && result_.responseId.empty())
            result_.responseId = data["id"].get<std::string>();
        if (data.contains("usage") && data["usage"].is_object()) {
            UpdateUsage(result_.usage, data["usage"]);
            out.push_back({StreamEventKind::UsageUpdated, {}, {}, {}, result_.usage});
            if (!data.contains("choices")) return out;
        }
        if (!data.contains("choices") || !data["choices"].is_array())
            Fail();
        auto const& choices = data["choices"];
        if (choices.empty()) return out;
        if (choices.size() != 1 || !choices[0].is_object() || !choices[0].contains("index") ||
            !IsZeroIndex(choices[0]["index"]))
            Fail();
        auto const& choice = choices[0];
        chat_search::ReadEvent(choice, out);
        if (choice.contains("delta") && !choice["delta"].is_null()) {
            auto const& delta = choice["delta"];
            if (!delta.is_object())
                Fail();
            chat_search::ReadSteps(delta, result_);
            if (delta.contains("role") &&
                (!delta["role"].is_string() || delta["role"] != "assistant"))
                Fail();
            auto append = [&](char const* key, std::string& target, StreamEventKind kind) {
                auto part = delta.find(key);
                if (part == delta.end() || part->is_null()) return;
                if (!part->is_string()) Fail();
                auto const& value = part->get_ref<std::string const&>();
                if (value.empty()) return;
                if (target.size() + value.size() > MaxTextBytes) Fail();
                target += value;
                out.push_back({kind, value});
            };
            append("content", text_, StreamEventKind::TextDelta);
            append("reasoning_content", result_.message.reasoning.text, StreamEventKind::ReasoningDelta);
            if (delta.contains("tool_calls") && !delta["tool_calls"].is_null()) {
                auto const& list = delta["tool_calls"];
                if (!list.is_array() || list.size() > MaxToolCount)
                    Fail();
                for (auto const& d : list) {
                    if (!d.is_object() || !d.contains("index") || !d["index"].is_number_integer())
                        Fail();
                    auto const& indexJson = d["index"];
                    std::uint64_t rawIndex{};
                    if (indexJson.is_number_unsigned())
                        rawIndex = indexJson.get<std::uint64_t>();
                    else {
                        auto signedIndex = indexJson.get<std::int64_t>();
                        if (signedIndex < 0)
                            Fail();
                        rawIndex = static_cast<std::uint64_t>(signedIndex);
                    }
                    if (rawIndex >= MaxToolCount)
                        Fail();
                    int index = static_cast<int>(rawIndex);
                    auto& c = calls_[index];
                    if (d.contains("id") && !d["id"].is_null()) {
                        if (!d["id"].is_string())
                            Fail();
                        auto v = d["id"].get<std::string>();
                        if (!v.empty() && !c.id.empty() && c.id != v)
                            Fail();
                        if (!v.empty()) c.id = std::move(v);
                    }
                    StreamEvent fragment{StreamEventKind::ToolCallDelta, {}, c.id};
                    if (d.contains("function") && !d["function"].is_null()) {
                        auto const& fn = d["function"];
                        if (!fn.is_object())
                            Fail();
                        if (fn.contains("name") && !fn["name"].is_null()) {
                            if (!fn["name"].is_string())
                                Fail();
                            fragment.name = fn["name"].get<std::string>();
                            c.name += fragment.name;
                        }
                        if (fn.contains("arguments") && !fn["arguments"].is_null()) {
                            if (!fn["arguments"].is_string())
                                Fail();
                            fragment.text = fn["arguments"].get<std::string>();
                            if (c.arguments.size() + fragment.text.size() > MaxToolArgumentBytes)
                                Fail();
                            c.arguments += fragment.text;
                        }
                    }
                    if (d.contains("type") && !d["type"].is_null() && d["type"] != "function")
                        Fail();
                    out.push_back(std::move(fragment));
                }
            }
        }
        if (choice.contains("finish_reason") && !choice["finish_reason"].is_null()) {
            auto finish = ParseFinish(choice["finish_reason"]);
            if (sawFinish_ && result_.finish != finish) Fail();
            result_.finish = finish;
            sawFinish_ = true;
        }
        return out;
    }
    bool Complete() const noexcept override { return sawDone_; }
    ModelResult Finish() override {
        if (failed_ || !sawDone_ || !sawFinish_) Invalid();
        auto& message = result_.message;
        if (!text_.empty()) message.content.push_back({ContentKind::Text, std::move(text_)});
        auto& replay = message.providerState["chat_message"];
        if (!replay.is_object()) replay = Json::object();
        if (!message.reasoning.text.empty()) replay["reasoning_content"] = message.reasoning.text;
        if (result_.finish != FinishReason::Truncated && result_.finish != FinishReason::Refused) {
            for (auto& [index, call] : calls_) {
                (void)index;
                message.toolCalls.push_back(std::move(call));
            }
        }
        ValidateResult(result_);
        if (!message.toolCalls.empty()) replay["tool_calls"] = MakeToolCalls(message.toolCalls);
        return std::move(result_);
    }
};
std::unique_ptr<IResponseDecoder> CreateChatCompletionsDecoder() {
    return std::make_unique<ChatDecoder>();
}
} // namespace folia::ai
