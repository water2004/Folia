#pragma once
#include "settings/storage/CompletionPromptSettings.h"

namespace completion_tests {
inline folia::completion::Prompt MakePrompt(folia::completion::Context const& context,
    folia::completion::Budget budget = {}, folia::completion::Eagerness level = folia::completion::Eagerness::Balanced) {
    using namespace folia::completion;
    return make_prompt(context, winrt::Folia::LoadCompletionPromptSettings(), select_line_mode(context), budget, level);
}
}
