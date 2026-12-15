module folia.ai.providers:responses;
import std;
import folia.ai.model;
import :json;
import :validation;
import :search_actions;

namespace folia::ai::responses {
[[noreturn]] void Bad(char const* message, ProtocolFailure failure = ProtocolFailure::InvalidData) {
    throw ProtocolError(message, failure);
}
std::string String(Json const& value, char const* key) {
    auto it = value.find(key);
    return it != value.end() && it->is_string() ? it->get<std::string>() : std::string{};
}
Json InputContent(Message const& message) {
    Json content = Json::array();
    for (auto const& part : message.content) {
        if (part.kind == ContentKind::Text)
            content.push_back({{"type", "input_text"}, {"text", part.text}});
        else {
            auto mime = part.mediaType.empty() ? "image/png" : part.mediaType;
            content.push_back(
                {{"type", "input_image"},
                 {"image_url", std::string("data:") + mime + ";base64," + part.base64}});
        }
    }
    if (content.empty())
        content.push_back({{"type", "input_text"}, {"text", ""}});
    return content;
}
void AddResponseOutput(ModelResult& result, Json const& response, bool incomplete) {
    if (!response.contains("output") || !response["output"].is_array())
        Bad("Responses response has invalid output.");
    result.message.providerState["responses_output"] = response["output"];
    auto& reasoning = result.message.reasoning;
    for (auto const& item : response["output"]) {
        if (!item.is_object())
            Bad("Responses output item is invalid.");
        auto type = String(item, "type");
        if (type == "message") {
            if (item.contains("content") && item["content"].is_array())
                for (auto const& part : item["content"]) {
                    auto partType = String(part, "type");
                    if (partType == "output_text" && part.contains("text") &&
                        part["text"].is_string()) {
                        result.message.content.push_back(
                            {ContentKind::Text, part["text"].get<std::string>(), {}, {}});
                        auto annotations = part.find("annotations");
                        if (annotations != part.end() && annotations->is_array())
                            for (auto const& annotation : *annotations)
                                if (String(annotation, "type") == "url_citation" && result.citations.size() < 64)
                                    result.citations.push_back({String(annotation, "title"), String(annotation, "url")});
                    } else if (partType == "refusal" && part.contains("refusal") &&
                               part["refusal"].is_string()) {
                        result.message.content.push_back(
                            {ContentKind::Text, part["refusal"].get<std::string>(), {}, {}});
                        if (!incomplete) result.finish = FinishReason::Refused;
                    }
                }
        } else if (type == "web_search_call" && result.searches.size() < 32) {
            result.searches.push_back({String(item, "id"), SearchTarget(item, "action"), String(item, "status") == "failed", WebOperation(item, "action")});
            if (!result.searches.back().failed && item.contains("page")) AddPageSource(result, item["page"]);
        } else if (type == "reasoning") {
            auto appendParts = [&](char const* field, char const* kind, std::string& target) {
                auto parts = item.find(field);
                if (parts == item.end() || !parts->is_array()) return;
                for (auto const& part : *parts)
                    if (String(part, "type") == kind) target += String(part, "text");
            };
            appendParts("summary", "summary_text", reasoning.summary);
            appendParts("content", "reasoning_text", reasoning.text);
        } else if (type == "function_call" && !incomplete) {
            result.message.toolCalls.push_back(
                {String(item, "call_id"), String(item, "name"), String(item, "arguments")});
        }
    }
}
FinishReason IncompleteFinish(Json const& response) {
    auto const details = response.find("incomplete_details");
    if (details == response.end() || details->is_null())
        Bad("Responses response did not complete.", ProtocolFailure::ProviderReportedFailure);
    if (!details->is_object())
        Bad("Responses incomplete details are malformed.", ProtocolFailure::InvalidTerminal);
    auto const reason = details->find("reason");
    if (reason == details->end() || reason->is_null())
        Bad("Responses response did not complete.", ProtocolFailure::ProviderReportedFailure);
    if (!reason->is_string())
        Bad("Responses incomplete reason is malformed.", ProtocolFailure::InvalidTerminal);
    auto const& value = reason->get_ref<std::string const&>();
    if (value == "max_output_tokens")
        return FinishReason::Truncated;
    if (value == "content_filter")
        return FinishReason::Refused;
    Bad("Responses response did not complete.", ProtocolFailure::ProviderReportedFailure);
}
Usage ParseUsage(Json const& response) {
    Usage usage;
    auto it = response.find("usage");
    if (it == response.end() || it->is_null())
        return usage;
    usage.inputTokens = UsageCount(*it, "input_tokens");
    usage.outputTokens = UsageCount(*it, "output_tokens");
    usage.totalTokens = UsageCount(*it, "total_tokens");
    auto details = it->find("input_tokens_details");
    if (details != it->end()) usage.cachedInputTokens = UsageCount(*details, "cached_tokens");
    return usage;
}
ModelResult ParseTerminal(Json const& response, std::string_view eventStatus = {}) {
    auto status = String(response, "status");
    if (status == "failed")
        Bad("Responses request failed.", ProtocolFailure::ProviderReportedFailure);
    if ((status != "completed" && status != "incomplete") || (!eventStatus.empty() && status != eventStatus))
        Bad("Responses terminal status is invalid.", ProtocolFailure::InvalidTerminal);
    bool incomplete = status == "incomplete";
    ModelResult result;
    result.responseId = String(response, "id");
    result.finish = incomplete ? IncompleteFinish(response) : FinishReason::Completed;
    result.usage = ParseUsage(response);
    AddResponseOutput(result, response, incomplete);
    if (result.finish == FinishReason::Refused)
        result.message.toolCalls.clear();
    else if (!result.message.toolCalls.empty())
        result.finish = FinishReason::ToolCalls;
    ValidateResult(result);
    return result;
}
} // namespace folia::ai::responses
