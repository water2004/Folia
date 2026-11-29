#pragma once
#include "windows/completion/CompletionService.h"

namespace folia::platform::completion {
// Credentials are supplied separately; the transport never reads app settings.
CompletionResult RequestCompletionHttp(CompletionConfig const&, folia::completion::Prompt const&,
    std::stop_token, std::wstring key, std::chrono::milliseconds inactivityTimeout = std::chrono::seconds(15),
    CompletionService::Observe const& observe = {});
}
