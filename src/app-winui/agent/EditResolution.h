#pragma once

#include "agent/ChatTools.h"

namespace winrt::Folia::chat {
    struct EditResolution {
        std::optional<EditProposal> remaining;
        OpenTab applied;
        std::string error;
    };

    // Resolve one zero-based change or the entire proposal (std::string::npos).
    // Run off the UI thread. A committed change is never returned for replay.
    EditResolution ResolveEdit(EditProposal const& proposal, std::size_t change, bool keep, std::stop_token stop);
}
