module folia.ai.providers;
import std;
import :dispatch;
import :anthropic;
import :json;
import :search_actions;

namespace folia::ai {
using namespace anthropic;

class AnthropicDecoder final : public IResponseDecoder {
    ModelResult result_;
    bool started_{}, messageStopped_{}, finished_{}, refusal_{};
    std::map<std::size_t, Json> blocks_;
    std::map<std::size_t, std::string> partialInputs_;
    std::set<std::size_t> stopped_;
    std::string stopReason_;
    void RequireStarted() const {
        if (!started_ || messageStopped_)
            Bad();
    }
    Json& Block(std::size_t i) {
        auto it = blocks_.find(i);
        if (it == blocks_.end() || stopped_.contains(i))
            Bad();
        return it->second;
    }
    void AppendText(std::size_t i, std::string const& s, char const* key) {
        Json& b = Block(i);
        if (!IsString(b, key))
            Bad();
        b[key].get_ref<std::string&>() += s;
    }

  public:
    std::vector<StreamEvent> OnEvent(SseEvent const& ev) override {
        if (finished_)
            Bad();
        Json d;
        try {
            d = ParseJson(ev.data);
        } catch (...) {
            Bad();
        }
        if (!d.is_object())
            Bad();
        auto type = IsString(d, "type") ? d["type"].get<std::string>() : ev.event;
        std::vector<StreamEvent> out;
        if (type == "error" || ev.event == "error")
            Bad();
        if (type == "ping")
            return out;
        if (type == "message_start") {
            if (started_ || !d.contains("message") || !d["message"].is_object())
                Bad();
            auto const& m = d["message"];
            if (!IsString(m, "id") || !IsString(m, "type") || m["type"] != "message" ||
                !IsString(m, "role") || m["role"] != "assistant")
                Bad();
            started_ = true;
            result_.responseId = m["id"].get<std::string>();
            if (m.contains("usage"))
                SetUsage(result_.usage, m["usage"]);
            return out;
        }
        RequireStarted();
        if (type == "content_block_start") {
            if (!d.contains("index") || !d["index"].is_number_unsigned() ||
                !d.contains("content_block") || !d["content_block"].is_object())
                Bad();
            auto i = d["index"].get<std::size_t>();
            if (!blocks_.emplace(i, d["content_block"]).second)
                Bad();
            auto const& b = blocks_.at(i);
            if (!IsString(b, "type"))
                Bad();
            auto bt = b["type"].get<std::string>();
            if (bt == "text" && IsString(b, "text") && !b["text"].get<std::string>().empty())
                out.push_back({StreamEventKind::TextDelta, b["text"].get<std::string>()});
            if (bt == "server_tool_use" && IsHostedWebTool(b))
                out.push_back({StreamEventKind::WebSearchStarted, SearchTarget(b, "input"), String(b, "id"), WebOperation(b, "input")});
            if (bt == "web_search_tool_result" || bt == "web_fetch_tool_result") {
                bool failed = b.contains("content") && b["content"].is_object() && (b["content"].value("type", "") == "web_search_tool_result_error" ||
                    b["content"].value("type", "") == "web_fetch_tool_result_error");
                out.push_back({failed ? StreamEventKind::WebSearchFailed : StreamEventKind::WebSearchCompleted, {}, String(b, "tool_use_id"), bt == "web_fetch_tool_result" ? "web_fetch" : "web_search"});
            }
            if (bt == "tool_use") {
                if (!IsString(b, "id") || !IsString(b, "name"))
                    Bad();
                out.push_back({StreamEventKind::ToolCallDelta,
                               {},
                               b["id"].get<std::string>(),
                               b["name"].get<std::string>()});
            }
        } else if (type == "content_block_delta") {
            if (!d.contains("index") || !d["index"].is_number_unsigned() || !d.contains("delta") ||
                !d["delta"].is_object() || !IsString(d["delta"], "type"))
                Bad();
            auto i = d["index"].get<std::size_t>();
            auto const& delta = d["delta"];
            auto dt = delta["type"].get<std::string>();
            if (dt == "text_delta") {
                auto s = String(delta, "text");
                AppendText(i, s, "text");
                out.push_back({StreamEventKind::TextDelta, s});
            } else if (dt == "thinking_delta") {
                auto s = String(delta, "thinking");
                Json& b = Block(i);
                if (!b.contains("thinking"))
                    b["thinking"] = "";
                AppendText(i, s, "thinking");
                out.push_back({StreamEventKind::ReasoningDelta, s});
            } else if (dt == "signature_delta") {
                auto s = String(delta, "signature");
                Json& b = Block(i);
                if (!b.contains("signature"))
                    b["signature"] = "";
                AppendText(i, s, "signature");
            } else if (dt == "input_json_delta") {
                auto s = String(delta, "partial_json");
                Json& b = Block(i);
                if (!IsString(b, "type") || (b["type"] != "tool_use" && b["type"] != "server_tool_use") || !b.contains("input") ||
                    !b["input"].is_object())
                    Bad();
                if (!b["input"].empty()) Bad();
                partialInputs_[i] += s;
                if (b["type"] == "tool_use")
                    out.push_back({StreamEventKind::ToolCallDelta, s, b.value("id", std::string{}),
                                   b.value("name", std::string{})});
            } else if (dt == "citations_delta") {
                auto& block = Block(i);
                auto const& citation = delta.at("citation");
                if (block["type"] != "text" || !citation.is_object()) Bad();
                block["citations"].push_back(citation);
            }
        } else if (type == "content_block_stop") {
            if (!d.contains("index") || !d["index"].is_number_unsigned())
                Bad();
            auto i = d["index"].get<std::size_t>();
            Json& b = Block(i);
            stopped_.insert(i);
            if (b["type"] == "refusal")
                refusal_ = true;
            if (b["type"] == "server_tool_use") {
                if (auto input = partialInputs_.find(i); input != partialInputs_.end() && !input->second.empty())
                    b["input"] = ParseObject(input->second);
                if (IsHostedWebTool(b) && b.contains("input"))
                    out.push_back({StreamEventKind::WebSearchStarted, SearchTarget(b, "input"), String(b, "id"), WebOperation(b, "input")});
            }
        } else if (type == "message_delta") {
            if (d.contains("delta")) {
                if (!d["delta"].is_object())
                    Bad();
                if (d["delta"].contains("stop_reason") && !d["delta"]["stop_reason"].is_null()) {
                    if (!d["delta"]["stop_reason"].is_string())
                        Bad();
                    auto const& reason = d["delta"]["stop_reason"].get_ref<std::string const&>();
                    if (!stopReason_.empty() && stopReason_ != reason) Bad();
                    stopReason_ = reason;
                }
            }
            if (d.contains("usage")) {
                SetUsage(result_.usage, d["usage"]);
                out.push_back({StreamEventKind::UsageUpdated, {}, {}, {}, result_.usage});
            }
        } else if (type == "message_stop") {
            messageStopped_ = true;
        }
        return out;
    }
    bool Complete() const noexcept override { return messageStopped_; }
    ModelResult Finish() override {
        if (finished_ || !started_ || !messageStopped_ ||
            stopped_.size() != blocks_.size() || stopReason_.empty())
            Bad();
        finished_ = true;
        Json content = Json::array();
        // A stopped block can still be part of a truncated turn. Interpret
        // executable input only after receiving the message's stop reason.
        for (auto& [i, b] : blocks_) {
            if (b["type"] == "text") {
                result_.message.content.push_back(
                    {ContentKind::Text, b.value("text", std::string{}), {}, {}});
                AddCitations(result_, b);
            } else if (b["type"] == "thinking" && IsString(b, "thinking")) {
                result_.message.reasoning.text += b["thinking"].get_ref<std::string const&>();
            } else if (b["type"] == "tool_use") {
                if (stopReason_ == "max_tokens" || stopReason_ == "refusal" || refusal_) continue;
                if (auto input = partialInputs_.find(i); input != partialInputs_.end() && !input->second.empty())
                    b["input"] = ParseObject(input->second);
                ReadToolUse(result_, b);
            }
            content.push_back(std::move(b));
        }
        AddHostedSearches(result_, content);
        result_.message.providerState["anthropic_content"] = std::move(content);
        if (stopReason_ == "max_tokens")
            result_.finish = FinishReason::Truncated;
        else if (stopReason_ == "refusal" || refusal_)
            result_.finish = FinishReason::Refused;
        else if (stopReason_ == "tool_use" || !result_.message.toolCalls.empty())
            result_.finish = FinishReason::ToolCalls;
        else if (stopReason_ == "end_turn" || stopReason_ == "stop_sequence")
            result_.finish = FinishReason::Completed;
        else if (stopReason_ == "pause_turn")
            result_.finish = FinishReason::Continue;
        else
            Bad();
        ValidateResult(result_);
        return std::move(result_);
    }
};
std::unique_ptr<IResponseDecoder> CreateAnthropicDecoder() {
    return std::make_unique<AnthropicDecoder>();
}
} // namespace folia::ai
