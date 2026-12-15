module folia.ai.providers:anthropic;
import std;
import folia.ai.model;
import :json;
import :validation;
import :search_actions;

namespace folia::ai::anthropic {
[[noreturn]] void Bad() {
    throw ProtocolError("Invalid Anthropic protocol message.");
}
bool IsString(Json const& j, char const* key) {
    return j.is_object() && j.contains(key) && j[key].is_string();
}
std::string String(Json const& j, char const* key) {
    if (!IsString(j, key))
        Bad();
    return j[key].get<std::string>();
}
Json ParseObject(std::string const& s) {
    try {
        auto j = ParseJson(s);
        if (!j.is_object())
            Bad();
        return j;
    } catch (ProtocolError const&) {
        throw;
    } catch (...) {
        Bad();
    }
}
std::string RoleName(MessageRole r) {
    if (r == MessageRole::User)
        return "user";
    if (r == MessageRole::Assistant)
        return "assistant";
    Bad();
}
Json TextBlock(std::string const& text) {
    return Json{{"type", "text"}, {"text", text}};
}
bool IsHostedWebTool(Json const& block) {
    auto name = String(block, "name");
    return name == "web_search" || name == "deepseek_web_search" || name == "web_fetch" || name == "deepseek_read_url";
}
void AddHostedSearches(ModelResult& result, Json const& content) {
    for (auto const& b : content) {
        if (!IsString(b, "type")) continue;
        if (b["type"] == "server_tool_use" && IsHostedWebTool(b) && IsString(b, "id") && result.searches.size() < 32) {
            result.searches.push_back({String(b, "id"), SearchTarget(b, "input"), false, WebOperation(b, "input")});
        } else if ((b["type"] == "web_search_tool_result" || b["type"] == "web_fetch_tool_result") && IsString(b, "tool_use_id") &&
                   b.contains("content") && IsString(b["content"], "type")) {
            auto search = std::ranges::find(result.searches, String(b, "tool_use_id"), &HostedSearch::id);
            if (search == result.searches.end()) continue;
            auto const& payload = b["content"];
            search->failed = payload["type"] == "web_search_tool_result_error" || payload["type"] == "web_fetch_tool_result_error";
            if (!search->failed && b["type"] == "web_fetch_tool_result") AddPageSource(result, payload);
        }
    }
}
void AddCitations(ModelResult& result, Json const& block) {
    auto citations = block.find("citations");
    if (citations == block.end() || !citations->is_array()) return;
    for (auto const& citation : *citations)
        if (IsString(citation, "type") && citation["type"] == "web_search_result_location" &&
            IsString(citation, "url") && result.citations.size() < 64)
            result.citations.push_back({IsString(citation, "title") ? String(citation, "title") : "", String(citation, "url")});
}
void SetUsage(Usage& u, Json const& j) {
    if (auto cached = UsageCount(j, "cache_read_input_tokens")) u.cachedInputTokens = cached;
    if (auto input = UsageCount(j, "input_tokens"))
        u.inputTokens = *input + UsageCount(j, "cache_creation_input_tokens").value_or(0) + u.cachedInputTokens.value_or(0);
    if (auto output = UsageCount(j, "output_tokens")) u.outputTokens = output;
    if (u.inputTokens && u.outputTokens)
        u.totalTokens = *u.inputTokens + *u.outputTokens;
}
void ReadToolUse(ModelResult& result, Json const& b) {
    if (!IsString(b, "id") || !IsString(b, "name") || !b.contains("input") ||
        !b["input"].is_object())
        Bad();
    ToolCall c{b["id"].get<std::string>(), b["name"].get<std::string>(), b["input"].dump()};
    result.message.toolCalls.push_back(std::move(c));
} // namespace
} // namespace folia::ai::anthropic
