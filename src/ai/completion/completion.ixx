export module folia.ai.completion;
import std;

export namespace folia::completion {
inline constexpr std::size_t max_context_bytes = 64000;
inline constexpr std::uint32_t max_output_tokens = 4096;
inline constexpr std::size_t max_line_tail = 128;
struct Budget {
    std::size_t context_bytes = 7000;
    std::uint32_t output_tokens = 128;
    std::size_t proposal_characters = 512;
};

enum class Block { Prose, Heading, List, Quote, Cell, Code, Math };
struct Structure {
    Block block = Block::Prose;
    std::size_t depth = 0;
    bool opening_line = false;
    bool empty_body = false;
    std::u32string closing;
    bool inline_only = false;
    bool closing_present = false;
    bool operator==(Structure const&) const = default;
};
enum class ReferenceKind { Document, Similar, Related, RecentEdit };
struct Reference {
    ReferenceKind kind = ReferenceKind::Document;
    std::string label, source;
    bool operator==(Reference const&) const = default;
};

struct Context {
    // The same-line tail is retained locally for the edit protocol. The
    // model's suffix starts on the next source line.
    std::string prefix, suffix;
    std::u32string line_tail;
    std::size_t stable_prefix_bytes = 0;
    bool tail_complete = true;
    Structure structure;
    std::vector<Reference> references;
    std::u32string syntax_prefix;
    bool at_opening_line_end() const { return structure.opening_line && line_tail.empty(); }
    bool operator==(Context const&) const = default;
};
struct Prompt {
    std::string instructions, context, cursor;
    std::uint32_t output_tokens = 128;
    bool multiline = false;
    std::vector<std::pair<std::string, std::string>> examples;
    std::string scope;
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
Budget make_budget(std::size_t context_bytes, std::uint32_t output_tokens);
Context capture(std::u32string_view source, std::size_t caret,
    std::span<std::u32string_view const> preceding = {}, Budget budget = {},
    std::span<std::u32string_view const> following = {}, std::string_view separator = "\n\n",
    Structure structure = {});
bool eligible(Context const&);
inline constexpr std::size_t multiline_feature_count = 23;
std::array<double, multiline_feature_count> multiline_features(Context const&);
bool request_multiline(Context const&);
Prompt make_prompt(Context const&, PromptSettings const&, Budget budget = {}, Eagerness eagerness = Eagerness::Balanced);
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
std::size_t suffix_coverage(std::u32string_view suggestion, std::u32string_view tail);
std::optional<Edit> make_edit(std::u32string_view, Context const&, Budget budget = {});
std::optional<std::size_t> first_boundary(std::u32string_view, Context const&, bool multiline);
std::vector<Change> diff(Edit const&);
Edit prefix_edit(Edit const&, std::size_t accepted_characters);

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
