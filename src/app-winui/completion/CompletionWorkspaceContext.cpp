#include "pch.h"
#include "completion/CompletionWorkspaceContext.h"
#include <unicode/ubrk.h>

namespace winrt::Folia {
namespace {
std::filesystem::path relative_document(std::filesystem::path const& path, std::filesystem::path const& root) {
    if (path.empty() || root.empty()) return {};
    auto relative = path.lexically_normal().lexically_relative(root.lexically_normal());
    return !relative.empty() && !relative.is_absolute() && *relative.begin() != L".." ? relative : std::filesystem::path{};
}

std::vector<std::wstring> words(std::string_view source) {
    auto wide = winrt::to_hstring(source);
    UErrorCode error = U_ZERO_ERROR;
    std::unique_ptr<UBreakIterator, decltype(&ubrk_close)> iterator(
        ubrk_open(UBRK_WORD, "", reinterpret_cast<UChar const*>(wide.c_str()), static_cast<int32_t>(wide.size()), &error), &ubrk_close);
    if (U_FAILURE(error)) return {};
    std::vector<std::wstring> result;
    auto start = ubrk_first(iterator.get());
    for (auto end = ubrk_next(iterator.get()); end != UBRK_DONE; start = end, end = ubrk_next(iterator.get())) {
        if (ubrk_getRuleStatus(iterator.get()) < UBRK_WORD_NUMBER) continue;
        std::wstring word(wide.c_str() + start, end - start);
        for (auto& c : word) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        result.push_back(std::move(word));
    }
    std::ranges::sort(result);
    auto duplicates = std::ranges::unique(result);
    result.erase(duplicates.begin(), duplicates.end());
    return result;
}

double relevance(std::span<std::wstring const> left, std::span<std::wstring const> right) {
    auto a = left.begin(), b = right.begin();
    std::size_t common = 0;
    while (a != left.end() && b != right.end()) {
        if (*a < *b) ++a;
        else if (*b < *a) ++b;
        else { ++a; ++b; ++common; }
    }
    return common ? static_cast<double>(common) / (left.size() + right.size() - common) : 0;
}
}

void CompletionWorkspaceContext::Append(folia::completion::Context& context,
    WorkspaceDocuments const& workspace, std::filesystem::path const& root) {
    using namespace folia::completion;
    auto active = workspace.Active();
    if (!active || root.empty() || (!active->path.empty() && relative_document(active->path, root).empty())) {
        documents_.clear();
        return;
    }
    const auto query = words(context.prefix);
    if (query.empty()) return;
    std::vector<std::shared_ptr<WorkspaceDocument>> neighbors;
    for (auto const& document : workspace.Items())
        if (document != active && document->editor && document->editor->loaded
            && ClassifyWorkspaceFile(document->path) == WorkspaceFileKind::Markdown
            && !relative_document(document->path, root).empty()) neighbors.push_back(document);
    std::ranges::stable_sort(neighbors, std::ranges::greater{}, [](auto const& item) { return item->lastActivated; });
    if (neighbors.size() > 20) neighbors.resize(20);
    std::erase_if(documents_, [&](auto const& entry) {
        return std::ranges::none_of(neighbors, [&](auto const& candidate) { return candidate->id == entry.first; });
    });
    struct Match { double score; Reference reference; };
    std::vector<Match> results;
    for (auto const& document : neighbors) {
        const auto relative = winrt::to_string(relative_document(document->path, root).generic_wstring());
        const bool referenced = context.prefix.contains(relative);
        auto const& session = document->editor->session;
        auto [entry, fresh] = documents_.try_emplace(document->id);
        auto& index = entry->second;
        if (fresh || index.revision != session.ContentState()) {
            index = {session.ContentState(), {}};
            for (auto fragment : session.CompletionExcerpts(10000)) {
                auto terms = words(fragment);
                if (!terms.empty()) index.excerpts.push_back({std::move(fragment), std::move(terms)});
            }
        }
        double best_score = referenced ? -1 : 0;
        Excerpt const* best = nullptr;
        for (auto const& fragment : index.excerpts) {
            const auto score = relevance(query, fragment.words);
            if (score > best_score) { best = &fragment; best_score = score; }
        }
        if (best) {
            results.push_back({best_score + (referenced ? 1.0 : 0.0),
                {referenced ? ReferenceKind::Related : ReferenceKind::Similar, "From " + relative, best->text}});
        }
    }
    std::ranges::stable_sort(results, std::ranges::greater{}, &Match::score);
    for (auto& match : results | std::views::take(4))
        context.references.push_back(std::move(match.reference));
}
}
