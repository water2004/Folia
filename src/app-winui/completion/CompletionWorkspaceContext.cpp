#include "pch.h"
#include "completion/CompletionWorkspaceContext.h"
#include "workspace/WorkspaceDocuments.h"
#include <unicode/ubrk.h>

import folia.markdown.utf;

namespace winrt::Folia {
namespace {
constexpr std::size_t windowLines = 60;

std::filesystem::path relative_document(std::filesystem::path const& path, std::filesystem::path const& root) {
    if (path.empty() || root.empty()) return {};
    auto relative = path.lexically_normal().lexically_relative(root.lexically_normal());
    return !relative.empty() && !relative.is_absolute() && *relative.begin() != L".." ? relative : std::filesystem::path{};
}

std::string_view cursor_window(std::string_view source) {
    auto end = source.size();
    for (std::size_t line = 0; line < windowLines && end; ++line) {
        const auto newline = source.find_last_of("\r\n", end - 1);
        if (newline == source.npos) break;
        if (line + 1 == windowLines) return source.substr(newline + 1);
        end = newline;
        if (end && source[end] == '\n' && source[end - 1] == '\r') --end;
    }
    return source;
}

template <typename Visit>
void for_each_word(std::wstring_view source, Visit visit) {
    static const std::unordered_set<std::wstring_view> stopWords{
        L"a", L"an", L"and", L"are", L"as", L"at", L"be", L"by", L"for", L"from", L"in", L"is", L"it",
        L"of", L"on", L"or", L"our", L"that", L"the", L"this", L"to", L"was", L"we", L"were", L"with", L"you",
        L"break", L"case", L"catch", L"class", L"const", L"continue", L"def", L"do", L"else", L"enum",
        L"function", L"if", L"import", L"let", L"new", L"not", L"return", L"static", L"struct",
        L"super", L"switch", L"then", L"todo", L"try", L"var", L"void", L"while",
    };
    UErrorCode error = U_ZERO_ERROR;
    std::unique_ptr<UBreakIterator, decltype(&ubrk_close)> iterator(
        ubrk_open(UBRK_WORD, "", reinterpret_cast<UChar const*>(source.data()), static_cast<int32_t>(source.size()), &error), &ubrk_close);
    if (U_FAILURE(error)) return;
    auto start = ubrk_first(iterator.get());
    for (auto end = ubrk_next(iterator.get()); end != UBRK_DONE; start = end, end = ubrk_next(iterator.get())) {
        if (ubrk_getRuleStatus(iterator.get()) < UBRK_WORD_NUMBER) continue;
        std::wstring word(source.substr(start, end - start));
        for (auto& c : word) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
        if (!stopWords.contains(word)) visit(std::move(word), static_cast<std::size_t>(start));
    }
}

std::vector<std::wstring> query_words(std::string_view context) {
    std::vector<std::wstring> result;
    auto text = winrt::to_hstring(cursor_window(context));
    for_each_word(std::wstring_view(text), [&](auto word, std::size_t) { result.push_back(std::move(word)); });
    std::ranges::sort(result);
    auto duplicates = std::ranges::unique(result);
    result.erase(duplicates.begin(), duplicates.end());
    return result;
}

struct IndexedDocument {
    explicit IndexedDocument(std::wstring_view text);
    std::pair<double, std::size_t> BestWindow(std::span<std::wstring const> query) const;
    std::string Excerpt(std::size_t first) const;
    bool Empty() const { return terms.empty(); }

private:
    std::wstring source;
    std::vector<std::size_t> lineStarts;
    std::unordered_map<std::wstring, std::size_t> terms;
    std::vector<std::vector<std::size_t>> lineTerms;
};

IndexedDocument::IndexedDocument(std::wstring_view text) : source(text) {
    lineStarts.push_back(0);
    for (auto offset = source.find_first_of(L"\r\n"); offset != source.npos;
        offset = source.find_first_of(L"\r\n", offset + 1)) {
        if (source[offset] == L'\r' && offset + 1 < source.size() && source[offset + 1] == L'\n') ++offset;
        lineStarts.push_back(offset + 1);
    }
    lineTerms.resize(lineStarts.size());
    std::size_t line = 0;
    for_each_word(source, [&](std::wstring word, std::size_t offset) {
        while (line + 1 < lineStarts.size() && lineStarts[line + 1] <= offset) ++line;
        auto term = terms.try_emplace(std::move(word), terms.size()).first;
        lineTerms[line].push_back(term->second);
    });
}

std::pair<double, std::size_t> IndexedDocument::BestWindow(
    std::span<std::wstring const> query) const {
    std::vector<unsigned char> queryTerms(terms.size());
    bool hasCommonTerm = false;
    for (auto const& word : query) {
        if (auto term = terms.find(word); term != terms.end()) {
            queryTerms[term->second] = 1;
            hasCommonTerm = true;
        }
    }
    if (!hasCommonTerm) return {};

    std::vector<int> occurrences(terms.size());
    std::size_t distinct = 0, common = 0;
    auto update = [&](std::size_t line, int amount) {
        // Only a term entering or leaving the window changes the set sizes.
        for (auto term : lineTerms[line]) {
            auto& count = occurrences[term];
            const bool wasPresent = count > 0;
            count += amount;
            if (!wasPresent && count > 0) {
                ++distinct;
                common += queryTerms[term];
            } else if (wasPresent && count == 0) {
                --distinct;
                common -= queryTerms[term];
            }
        }
    };
    const auto width = (std::min)(windowLines, lineTerms.size());
    for (std::size_t line = 0; line < width; ++line) update(line, 1);
    std::pair<double, std::size_t> best{};
    for (std::size_t first = 0;; ++first) {
        const double score = static_cast<double>(common) / (distinct + query.size() - common);
        if (score > best.first) best = {score, first};
        if (first + width == lineTerms.size()) break;
        update(first, -1);
        update(first + width, 1);
    }
    return best;
}

std::string IndexedDocument::Excerpt(std::size_t first) const {
    const auto last = first + windowLines;
    auto end = source.size();
    if (last < lineStarts.size()) {
        end = lineStarts[last] - 1;
        if (end && source[end] == L'\n' && source[end - 1] == L'\r') --end;
    }
    return winrt::to_string(std::wstring_view(source).substr(lineStarts[first], end - lineStarts[first]));
}
}

struct CompletionWorkspaceContext::SourceSnapshot {
    std::u32string text;
    std::optional<IndexedDocument> index;
};

CompletionWorkspaceContext::Lookup CompletionWorkspaceContext::Capture(
    WorkspaceDocuments const& workspace, std::filesystem::path const& root) {
    using namespace folia::completion;
    auto active = workspace.Active();
    if (!active || root.empty() || (!active->path.empty() && relative_document(active->path, root).empty())) {
        documents_.clear();
        return {};
    }
    struct Neighbor { std::shared_ptr<WorkspaceDocument> document; std::filesystem::path relativePath; };
    std::vector<Neighbor> neighbors;
    for (auto const& document : workspace.Items()) {
        if (document == active || !document->editor || !document->editor->loaded
            || ClassifyWorkspaceFile(document->path) != WorkspaceFileKind::Markdown) continue;
        if (auto path = relative_document(document->path, root); !path.empty())
            neighbors.push_back({document, std::move(path)});
    }
    std::ranges::stable_sort(neighbors, std::ranges::greater{}, [](auto const& item) { return item.document->lastActivated; });
    if (neighbors.size() > 20) neighbors.resize(20);
    std::erase_if(documents_, [&](auto const& entry) {
        return std::ranges::none_of(neighbors, [&](auto const& item) { return item.document->id == entry.first; });
    });
    struct Candidate { std::string relativePath; std::shared_ptr<SourceSnapshot> source; };
    std::vector<Candidate> candidates;
    for (auto const& [document, relativePath] : neighbors) {
        auto const& session = document->editor->session;
        auto [entry, fresh] = documents_.try_emplace(document->id);
        auto& cached = entry->second;
        if (fresh || cached.revision != session.ContentState()) {
            cached = {session.ContentState()};
            if (auto source = session.CompletionSearchSource(characterLimit_); source && !source->empty())
                cached.source = std::make_shared<SourceSnapshot>(SourceSnapshot{std::move(*source)});
        }
        if (cached.source) candidates.push_back({winrt::to_string(relativePath.generic_wstring()), cached.source});
    }
    if (candidates.empty()) return {};

    return [candidates = std::move(candidates)](Context& context, std::stop_token stop) {
        const auto query = query_words(context.prefix);
        if (query.empty()) return;
        struct Match { Candidate const* candidate; double score; std::size_t first; bool referenced; };
        std::vector<Match> matches;
        for (auto const& candidate : candidates) {
            if (stop.stop_requested()) return;
            // Snapshots outlive queued requests. Only the serial completion worker builds or reads their indexes.
            auto& source = *candidate.source;
            if (!source.index) {
                source.index.emplace(winrt::to_hstring(folia::cps_to_utf8(source.text)));
                std::u32string{}.swap(source.text);
            }
            auto const& index = *source.index;
            if (index.Empty()) continue;
            const auto [score, first] = index.BestWindow(query);
            const bool referenced = context.prefix.contains(candidate.relativePath);
            if (score == 0 && !referenced) continue;
            matches.push_back({&candidate, score + (referenced ? 1.0 : 0.0), first, referenced});
        }
        std::ranges::stable_sort(matches, std::ranges::greater{}, &Match::score);
        for (auto const& match : matches | std::views::take(4)) {
            auto const& candidate = *match.candidate;
            context.references.push_back({match.referenced ? ReferenceKind::Related : ReferenceKind::Similar,
                "From " + candidate.relativePath, candidate.source->index->Excerpt(match.first)});
        }
    };
}
}
