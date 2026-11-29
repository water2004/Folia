export module folia.ai.completion;
import std;

export namespace folia::completion {
inline constexpr std::size_t max_context_bytes = 64000;
inline constexpr std::size_t max_proposal_characters = 512;
inline constexpr std::uint32_t default_reference_document_characters = 10'000;
inline constexpr std::uint32_t max_reference_document_characters = 100'000;
struct Budget {
    std::size_t context_bytes = 7000;
    std::size_t suggestion_characters = max_proposal_characters;
    std::size_t suggestion_limit() const {
        return std::clamp(suggestion_characters, std::size_t{1}, max_proposal_characters);
    }
};

enum class Block { Prose, Heading, List, Quote, Cell, Code, Math };
struct Structure {
    Block block = Block::Prose;
    std::size_t depth = 0;
    bool has_fence = false;
    bool starts_fenced_body = false;
    bool operator==(Structure const&) const = default;
};
enum class ReferenceKind { Similar, Related, RecentEdit };
struct Reference {
    ReferenceKind kind = ReferenceKind::Similar;
    std::string label, source;
    bool operator==(Reference const&) const = default;
};

struct Context {
    // Both parts are literal Markdown. The line tail is the replaceable
    // portion of the captured suffix on the caret's physical line.
    std::string prefix, suffix;
    std::u32string line_tail;
    std::size_t stable_prefix_bytes = 0;
    Structure structure;
    std::vector<Reference> references;
    bool operator==(Context const&) const = default;
};
enum class LineMode { SingleLine, Multiline };
struct Prompt {
    std::string instructions;
    // These parts form one user message. Only the stable part can be marked for caching.
    std::string stable_context, cursor_context;
    std::vector<std::pair<std::string, std::string>> examples;
};
enum class Eagerness { Conservative, Balanced, Proactive };
struct PromptSettings {
    struct Example {
        std::string prefix, suffix, response;
        bool operator==(Example const&) const = default;
    };
    std::string instructions;
    std::array<std::string, 3> policies;
    std::string document_prefix;
    std::vector<Example> examples;
    std::string suffix_label;
    bool operator==(PromptSettings const&) const = default;
};
std::optional<std::string> validate_prompt_settings(PromptSettings const&);
Budget make_budget(std::size_t context_bytes, std::size_t suggestion_characters = max_proposal_characters);
Context capture(std::u32string_view source, std::size_t caret,
    Budget budget = {}, Structure structure = {});
inline constexpr std::size_t multiline_feature_count = 23;
std::array<double, multiline_feature_count> multiline_features(Context const&);
LineMode select_line_mode(Context const&);
Prompt make_prompt(Context const&, PromptSettings const&, LineMode, Budget budget = {},
    Eagerness eagerness = Eagerness::Balanced);
std::optional<std::string_view> typed_since(Context const& earlier, Context const& current);

// Expected text comes from the captured source, never from the model.
struct Edit {
    std::u32string before, after;
    bool empty() const { return before == after; }
    bool operator==(Edit const&) const = default;
};
struct Change {
    std::size_t before_begin, before_end, after_begin, after_end;
};
std::optional<std::size_t> first_boundary(std::u32string_view, LineMode);
std::vector<Change> diff(Edit const&);
Edit prefix_edit(Edit const&, std::size_t accepted_characters);

struct PreparedCompletion {
    std::optional<Edit> edit;
    std::u32string_view remaining;
};
PreparedCompletion prepare_completion(std::u32string_view, const Context&, LineMode, Budget,
    bool response_complete = true);
PreparedCompletion prepare_insertion(std::u32string_view, const Context&, LineMode, Budget);

// Cache contents are document-derived and deliberately never persisted.
class Cache {
public:
    explicit Cache(std::size_t max_bytes = 256 * 1024, std::size_t max_entries = 32);
    std::optional<Edit> get(Context const&);
    void put(Context, Edit);
    void clear();
    std::size_t bytes() const { return bytes_; }
    std::size_t size() const { return entries_.size(); }
private:
    struct Entry { Context context; Edit proposal; std::size_t bytes; };
    std::list<Entry> entries_;
    std::size_t bytes_ = 0, max_bytes_, max_entries_;
};

// A proposal is attached to one authoritative source position, not display text.
class Proposal {
public:
    void set(std::uint64_t owner, std::size_t offset, Edit edit);
    void clear();
    bool consume(std::uint64_t owner, std::size_t offset, std::u32string_view inserted);
    bool at(std::uint64_t owner, std::size_t offset) const;
    bool active() const { return !edit_.empty(); }
    std::u32string_view text() const { return edit_.after; }
    Edit const& edit() const { return edit_; }
    std::uint64_t generation() const { return generation_; }
private:
    std::uint64_t owner_ = 0, generation_ = 0;
    std::size_t offset_ = 0;
    Edit edit_;
};
}
