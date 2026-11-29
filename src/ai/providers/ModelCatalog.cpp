module folia.ai.providers;
import std;

namespace folia::ai {
ModelCatalogPage ParseModelCatalogPage(std::string_view json, ApiProtocol protocol, ModelCatalogSchema schema) {
    if (json.size() > 1024 * 1024) throw std::runtime_error("Model metadata exceeds limit.");
    auto root = Json::parse(json);
    auto found = root.find("data");
    if (found == root.end() || !found->is_array() || found->size() > 4096) throw std::runtime_error("Invalid model metadata response.");
    ModelCatalogPage page;
    auto addLevel = [&](CatalogModel& model, std::string name) {
        if (name.empty() || name.size() > 32 || !std::ranges::all_of(name, [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
        })) throw std::runtime_error("Invalid reasoning level.");
        if (SupportsReasoningOptions(protocol, {name})
            && std::ranges::find(model.reasoningEfforts, name) == model.reasoningEfforts.end())
            model.reasoningEfforts.push_back(std::move(name));
    };
    for (auto const& item : *found) {
        if (!item.is_object()) throw std::runtime_error("Invalid model metadata.");
        CatalogModel model;
        model.id = item.value("id", std::string{});
        if (model.id.empty() || model.id.size() > 128 || model.id.find_first_of("\r\n\0", 0, 3) != std::string::npos)
            throw std::runtime_error("Invalid model identifier.");
        if (auto name = item.find(schema == ModelCatalogSchema::OpenRouter ? "name" : "display_name");
            (schema == ModelCatalogSchema::OpenRouter || protocol == ApiProtocol::AnthropicMessages) && name != item.end() && name->is_string())
            model.name = name->get<std::string>();
        if (model.name.size() > 256 || model.name.find_first_of("\r\n\0", 0, 3) != std::string::npos)
            throw std::runtime_error("Invalid model display name.");
        auto limit = [](Json const& record, char const* key) -> std::optional<std::uint32_t> {
            auto value = record.find(key);
            if (value == record.end() || !value->is_number_integer()) return {};
            auto count = value->get<std::uint64_t>();
            if (!count || count > (std::numeric_limits<std::uint32_t>::max)()) return {};
            return static_cast<std::uint32_t>(count);
        };
        if (schema == ModelCatalogSchema::OpenRouter) {
            model.maxInputTokens = limit(item, "context_length");
            if (auto top = item.find("top_provider"); top != item.end())
                model.maxOutputTokens = limit(*top, "max_completion_tokens");
            if (auto architecture = item.find("architecture"); architecture != item.end()) {
                auto inputs = architecture->find("input_modalities");
                model.vision = inputs != architecture->end() && inputs->is_array() && std::ranges::contains(*inputs, "image");
            }
        } else if (protocol == ApiProtocol::AnthropicMessages) {
            model.maxInputTokens = limit(item, "max_input_tokens");
            model.maxOutputTokens = limit(item, "max_tokens");
        }
        if (protocol == ApiProtocol::AnthropicMessages && item.contains("capabilities") && !item["capabilities"].is_null()) {
            auto const& capabilities = item.at("capabilities");
            auto supported = [](auto const& group, char const* tool) {
                auto entry = group.find(tool);
                if (entry == group.end()) return false;
                auto flag = entry->find("supported");
                return flag != entry->end() && flag->is_boolean() && flag->template get<bool>();
            };
            model.vision = supported(capabilities, "image_input");
            if (auto tools = capabilities.find("server_tools"); tools != capabilities.end()) {
                bool standard = supported(*tools, "web_search");
                bool deepseek = supported(*tools, "deepseek_web_search");
                model.webSearch = standard || deepseek;
                const bool nativeFetch = supported(*tools, "web_fetch");
                const bool deepSeekFetch = supported(*tools, "deepseek_read_url");
                model.webFetch = nativeFetch || deepSeekFetch;
                standard |= nativeFetch;
                deepseek |= deepSeekFetch;
                if (standard != deepseek)
                    model.searchFormat = standard ? ai::WebSearchDialect::Standard : ai::WebSearchDialect::DeepSeek;
            }
            auto declared = capabilities.find("effort");
            if (declared != capabilities.end() && !declared->is_null()) {
                if (!declared->is_object() || declared->size() > 33) throw std::runtime_error("Invalid reasoning capabilities.");
                if (declared->value("supported", false)) {
                    for (auto const& effort : declared->items()) {
                        auto const& options = effort.value();
                        if (effort.key() != "supported" && options.is_object() && options.value("supported", false))
                            addLevel(model, effort.key());
                    }
                }
            }
        }
        if (std::ranges::find(page.models, model.id, &CatalogModel::id) == page.models.end()) page.models.push_back(std::move(model));
    }
    if (protocol == ApiProtocol::AnthropicMessages && root.value("has_more", false)) {
        page.next = root.value("last_id", std::string{});
        if (page.models.empty() || page.next.empty() || page.next.size() > 128) throw std::runtime_error("Invalid model pagination.");
    }
    return page;
}
} // namespace folia::ai
