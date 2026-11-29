#pragma once

#include "settings/storage/ModelCatalog.h"

import std;
import folia.ai.agent;

namespace winrt::Folia::chat {
    folia::ai::agent::Options MakeChatOptions(models::ConfiguredModel const&, std::string_view effort = {},
        std::optional<folia::ai::WebSearchDialect> search = {});
    folia::ai::agent::Request MakeChatRequest(models::ProviderConnection connection,
        std::optional<folia::ai::WebSearchDialect> search = {});
}
