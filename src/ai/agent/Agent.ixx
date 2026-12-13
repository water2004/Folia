export module folia.ai.agent;
import std;
export import folia.ai.model;

export namespace folia::ai::agent {
    struct Source {
        std::string title;
        std::string url;
    };

    struct EditReceipt {
        bool rejected = false;
        std::size_t addedLines = 0, removedLines = 0;
        std::string link;
        // The tool staged a suggestion. The historical receipt never implies
        // the user accepted all or part of it in a later review.
        bool proposed = false;
    };
    Json EncodeEditReceipt(EditReceipt const&);
    EditReceipt DecodeEditReceipt(Json const&);

    struct ToolActivity {
        std::string name;
        std::string target;
        bool failed = false;
        std::string detail;
        bool pending = false;
        std::optional<EditReceipt> edit;
    };

    struct StepEnd {
        std::size_t text = 0, reasoning = 0, tools = 0;
        enum class Notice { None, Compaction, Retry };
        Notice notice = Notice::None;
        unsigned attempt = 0;
    };
    struct DocumentReference {
        std::string tabKey, path, token;
        bool operator==(DocumentReference const&) const = default;
    };
    struct ReasoningSummary {
        std::size_t offset;
        std::string text;
    };
    struct Entry {
        MessageRole role;
        std::string markdown;
        std::vector<Source> sources;
        std::string reasoning;
        std::vector<ToolActivity> activities;
        Usage usage;
        std::string modelId;
        std::vector<StepEnd> steps;
        std::vector<std::string> images;
        bool interrupted = false;
        std::string error;
        bool outputLimit = false;
        std::vector<DocumentReference> documents;
        std::vector<ReasoningSummary> reasoningSummaries;
    };

    struct History {
        std::vector<Entry> entries;
        std::string summary;
        std::size_t summarized = 0;
        std::size_t retired = 0;
    };

    struct Tool {
        ToolDefinition definition;
        std::function<Json(Json const&, std::stop_token)> invoke;
        std::function<std::string(Json const&)> target;
    };

    inline bool IsDocumentEditTool(std::string_view name) {
        return name == "edit_open_tab" || name == "edit_workspace_file" || name == "create_document";
    }

    struct Options {
        std::string model;
        std::string effort;
        std::optional<WebSearchDialect> webSearch;
        std::size_t contextTokens = 96'000;
        std::uint32_t outputTokens = 4'096;
        std::function<ContentPart(std::string const&)> loadImage;
        PageAccess pages = PageAccess::None;
        std::string cacheSession;
        std::string lowestEffort;

        ModelRequest MakeRequest(std::string_view reasoningEffort) const {
            return {.model = model, .maxOutputTokens = outputTokens, .reasoning = {.effort = std::string(reasoningEffort)}};
        }

        std::uint32_t OutputFor(std::size_t inputTokens) const {
            const auto remaining = contextTokens - std::min(contextTokens, inputTokens);
            return static_cast<std::uint32_t>(std::min<std::size_t>(outputTokens, remaining));
        }
    };

    enum class ProgressKind { TextDelta, TextSnapshot, ReasoningDelta, ReasoningSnapshot, Reading, Compacting, InputUsage, StepStarted, ToolResult, Retrying, HostedSearch, SummaryDelta, ReasoningSummary };
    using Progress = std::function<void(ProgressKind, std::string_view)>;
    using Request = std::function<ModelResult(ModelRequest const&, std::stop_token, Progress const&)>;

    // The caller owns persistence and access decisions. Protocol replay and raw
    // tool results live only within a run, and are discarded at its boundary.
    // Prepare the in-memory request for a manual retry. Returns the number of
    // interrupted replies still present in the journal for checkpoint accounting.
    std::size_t PrepareRetry(History&);
    void FitOutput(ModelRequest&, Options const&);
    bool Compact(History&, Options const&, Request const&, std::stop_token);
    Entry Run(History&, Options const&, std::span<Tool const>, Request const&, Progress const&, std::stop_token, Entry* partial = nullptr);
}
