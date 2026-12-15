module folia.ai.providers;
import std;
import :dispatch;
import :responses;
import :search_actions;

namespace folia::ai {
using namespace responses;

class Decoder final : public IResponseDecoder {
    // Deltas are for display only. Only the terminal response supplies history,
    // citations and executable calls, even if an earlier item looked complete.
    struct CallPreview {
        std::string id, name;
    };
    std::unordered_map<std::string, CallPreview> calls_;
    bool reasoningTextStreamed_{};
    bool reasoningSummaryStreamed_{};
    std::optional<ModelResult> result_;

    void OutputItem(Json const& data, bool added, std::vector<StreamEvent>& out) {
        auto item = data.find("item");
        if (item == data.end() || !item->is_object()) return;
        auto id = String(*item, "id");
        if (id.empty()) return;
        auto type = String(*item, "type");
        if (type == "function_call") {
            if (added) calls_[id] = {String(*item, "call_id"), String(*item, "name")};
            else calls_.erase(id);
        } else if (type == "web_search_call") {
            auto kind = added ? StreamEventKind::WebSearchStarted :
                String(*item, "status") == "failed" ? StreamEventKind::WebSearchFailed :
                                                     StreamEventKind::WebSearchCompleted;
            out.push_back({kind, SearchTarget(*item, "action"), std::move(id), WebOperation(*item, "action")});
        }
    }

    void Reasoning(ReasoningKind kind, std::string text, std::vector<StreamEvent>& out) {
        if (text.empty()) return;
        if (kind == ReasoningKind::Summary) reasoningSummaryStreamed_ = true;
        else reasoningTextStreamed_ = true;
        StreamEvent event{StreamEventKind::ReasoningDelta, std::move(text)};
        event.reasoningKind = kind;
        out.push_back(std::move(event));
    }

    void Terminal(Json const& data, std::string_view status, std::vector<StreamEvent>& out) {
        auto response = data.find("response");
        if (response == data.end() || !response->is_object())
            Bad("Responses terminal event is malformed.", ProtocolFailure::InvalidTerminal);
        result_ = ParseTerminal(*response, status);
        auto const& reasoning = result_->message.reasoning;
        if (!reasoningTextStreamed_) Reasoning(ReasoningKind::ProviderText, reasoning.text, out);
        if (!reasoningSummaryStreamed_) Reasoning(ReasoningKind::Summary, reasoning.summary, out);
        out.push_back({StreamEventKind::UsageUpdated, {}, {}, {}, result_->usage});
    }

  public:
    std::vector<StreamEvent> OnEvent(SseEvent const& event) override {
        if (Complete()) return {};
        auto data = Json::parse(event.data, nullptr, false);
        if (!data.is_object())
            Bad("Responses stream event is malformed.", ProtocolFailure::InvalidStreamJson);
        auto type = String(data, "type");
        if (type.empty()) type = event.event;
        std::string_view name = type;
        constexpr std::string_view prefix = "response.";
        if (name.starts_with(prefix)) name.remove_prefix(prefix.size());

        std::vector<StreamEvent> out;
        if (name == "error" || name == "failed")
            Bad("Responses stream failed.", ProtocolFailure::ProviderReportedFailure);
        else if (name == "completed" || name == "incomplete")
            Terminal(data, name, out);
        else if (name == "output_item.added" || name == "output_item.done")
            OutputItem(data, name == "output_item.added", out);
        else if (name == "output_text.delta")
            out.push_back({StreamEventKind::TextDelta, String(data, "delta")});
        else if (name == "reasoning_summary_text.delta")
            Reasoning(ReasoningKind::Summary, String(data, "delta"), out);
        else if (name == "reasoning_text.delta")
            Reasoning(ReasoningKind::ProviderText, String(data, "delta"), out);
        else if (name == "function_call_arguments.delta") {
            auto call = calls_.find(String(data, "item_id"));
            if (call != calls_.end())
                out.push_back({StreamEventKind::ToolCallDelta, String(data, "delta"),
                               call->second.id, call->second.name});
        }
        return out;
    }

    bool Complete() const noexcept override { return result_.has_value(); }
    ModelResult Finish() override {
        if (!result_)
            Bad("Responses stream ended before a terminal event.", ProtocolFailure::IncompleteStream);
        return std::move(*result_);
    }
};

std::unique_ptr<IResponseDecoder> CreateResponsesDecoder() {
    return std::make_unique<Decoder>();
}
} // namespace folia::ai
