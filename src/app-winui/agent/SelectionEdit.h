#pragma once

#include "agent/EditSession.h"

namespace winrt::Folia::chat {
    // The page supplies the target. The model can only supply replacement
    // Markdown, never a file name, extent, version or write permission.
    folia::ai::agent::DocumentEdit ReviseSelection(EditTarget const&, std::size_t index, EditModel const&,
        std::string const& instruction, std::stop_token);
}
