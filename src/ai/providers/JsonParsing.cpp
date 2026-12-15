module folia.ai.providers:json;
import std;
import folia.ai.model;

namespace folia::ai {
namespace {
constexpr std::size_t kMaxJsonBytes = 12u * 1024u * 1024u;
}

// Usage is optional telemetry. A missing or unusable counter has no bearing
// on the message, and is distinct from a reported count of zero.
std::optional<std::uint64_t> UsageCount(Json const& value, char const* key) {
    auto it = value.find(key);
    if (it == value.end() || !it->is_number_integer()) return {};
    if (!it->is_number_unsigned() && it->get<std::int64_t>() < 0) return {};
    return it->get<std::uint64_t>();
}

Json ParseJson(std::string_view text) {
    if (text.empty() || text.size() > kMaxJsonBytes)
        throw ProtocolError("JSON size limit exceeded");
    std::vector<std::set<std::string>> keys;
    try {
        return Json::parse(text, [&keys](int depth, Json::parse_event_t event, Json& parsed) {
            if (depth > 64)
                throw ProtocolError("JSON nesting limit exceeded");
            if (event == Json::parse_event_t::object_start)
                keys.emplace_back();
            else if (event == Json::parse_event_t::object_end)
                keys.pop_back();
            else if (event == Json::parse_event_t::key &&
                     !keys.back().insert(parsed.get<std::string>()).second)
                throw ProtocolError("Duplicate JSON field");
            return true;
        });
    } catch (Json::exception const&) {
        throw ProtocolError("Malformed JSON");
    }
}

} // namespace folia::ai
