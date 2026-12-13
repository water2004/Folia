module folia.ai.agent.document_edit;
import std;

namespace folia::ai::agent {
namespace {
    // The editor counts Unicode scalars. Never accept malformed input as a
    // replacement character, since that would also invalidate later offsets.
    std::size_t ScalarCount(std::string_view text) {
        std::size_t count = 0;
        const auto invalid = [] { throw std::invalid_argument("Document edits require valid UTF-8 text."); };
        for (std::size_t i = 0; i < text.size(); ++count) {
            const auto lead = static_cast<unsigned char>(text[i++]);
            if (lead == 0) throw std::invalid_argument("A Markdown document cannot contain NUL bytes.");
            if (lead < 0x80) continue;
            if (lead < 0xc2 || lead > 0xf4) invalid();
            const auto extra = lead < 0xe0 ? 1u : lead < 0xf0 ? 2u : 3u;
            if (text.size() - i < extra) invalid();
            const auto second = static_cast<unsigned char>(text[i]);
            if ((lead == 0xe0 && second < 0xa0) || (lead == 0xed && second >= 0xa0) ||
                (lead == 0xf0 && second < 0x90) || (lead == 0xf4 && second >= 0x90)) invalid();
            for (unsigned j = 0; j < extra; ++j)
                if ((static_cast<unsigned char>(text[i++]) & 0xc0) != 0x80) invalid();
        }
        return count;
    }

    std::string Normalize(std::string_view text) {
        std::string result;
        result.reserve(text.size());
        for (std::size_t i = 0; i < text.size(); ++i) {
            if (text[i] == '\r') {
                if (i + 1 < text.size() && text[i + 1] == '\n') ++i;
                result += '\n';
            } else result += text[i];
        }
        return result;
    }

    struct Match {
        std::size_t begin, end;
        std::string after;
        std::string_view supplied;
    };

    void CheckBoundary(std::string_view source, std::size_t byte) {
        if (byte > source.size()) throw std::invalid_argument("The edit is outside this document.");
        if (byte > 0 && byte < source.size() && source[byte - 1] == '\r' && source[byte] == '\n')
            throw std::invalid_argument("A range cannot split a CRLF line ending.");
    }

    // Visit disjoint physical ranges in one pass. Counting the slices separately
    // also catches a byte offset inside a multi-byte scalar.
    template<class Visit>
    void VisitChanges(std::string_view source, std::span<DocumentChange const> changes, Visit visit) {
        std::size_t byte = 0, scalar = 0;
        std::optional<std::size_t> previous;
        for (auto const& change : changes) {
            const auto first = change.firstByte, last = change.lastByte;
            CheckBoundary(source, first);
            CheckBoundary(source, last);
            if (last < first || first < byte || previous == first)
                throw std::invalid_argument("Edits must have distinct, ordered and non-overlapping byte ranges.");
            ScalarCount(change.replacement);
            const auto from = scalar + ScalarCount(source.substr(byte, first - byte));
            scalar = from + ScalarCount(source.substr(first, last - first));
            visit(change, from, scalar);
            previous = first;
            byte = last;
        }
        ScalarCount(source.substr(byte));
    }

    // Index lines once. Matching and diffing use LF, while application uses
    // physical offsets and the exact spelling of the matched line endings.
    class Source {
        struct Line { std::size_t start, physical; };
        std::vector<Line> lines_{{0, 0}};
        std::string_view original_;
        std::string normalized_;

        std::string_view Ending(std::size_t line) const {
            const auto end = lines_[line + 1].physical;
            const auto size = end >= 2 && original_.substr(end - 2, 2) == "\r\n" ? 2u : 1u;
            return original_.substr(end - size, size);
        }

    public:
        std::string_view text;

        explicit Source(std::string_view input) : original_(input), text(input) {
            if (input.contains('\r')) {
                normalized_ = Normalize(input);
                text = normalized_;
            }
            std::size_t physical = 0;
            for (auto at = text.find('\n'); at != text.npos; at = text.find('\n', at + 1)) {
                physical += at + 1 - lines_.back().start;
                if (original_[physical - 1] == '\r' && physical < input.size() && input[physical] == '\n')
                    ++physical;
                lines_.push_back({at + 1, physical});
            }
        }

        std::size_t LineCount() const { return lines_.size() - (lines_.back().start == text.size()); }
        std::size_t LineAt(std::size_t pos) const {
            auto next = std::ranges::upper_bound(lines_, pos, {}, &Line::start);
            return static_cast<std::size_t>(next - lines_.begin() - 1);
        }
        std::size_t Physical(std::size_t pos) const {
            const auto& line = lines_[LineAt(pos)];
            return line.physical + (pos - line.start);
        }
        std::size_t Logical(std::size_t byte) const {
            CheckBoundary(original_, byte);
            const auto& line = *std::prev(std::ranges::upper_bound(lines_, byte, {}, &Line::physical));
            return line.start + (byte - line.physical);
        }
        std::size_t FirstAffectedLine(std::size_t byte) const {
            const auto begin = Logical(byte);
            const auto line = LineAt(begin);
            // Removing the first characters of a line can join a preceding
            // standalone CR to a following LF, forming a single line ending.
            return line && begin == Start(line) && Ending(line - 1) == "\r" ? line - 1 : line;
        }
        std::size_t Start(std::size_t line) const {
            return line < lines_.size() ? lines_[line].start : text.size();
        }
        std::string_view Lines(std::size_t first, std::size_t last) const {
            return text.substr(Start(first), Start(last) - Start(first));
        }
        std::string Replacement(Match const& match) const {
            if (lines_.size() == 1) return std::string(match.supplied);
            auto line = LineAt(match.begin);
            const auto last = LineAt(match.end);
            const auto old = text.substr(match.begin, match.end - match.begin);
            // Keep endings on a shared suffix even if lines were inserted or
            // removed before it in a file with mixed line endings.
            std::size_t shared = 0;
            while (shared < old.size() && shared < match.after.size() &&
                old[old.size() - shared - 1] == match.after[match.after.size() - shared - 1]) ++shared;
            std::string result;
            for (std::size_t i = 0; i < match.after.size(); ++i) {
                if (match.after[i] != '\n') {
                    result += match.after[i];
                    continue;
                }
                if (match.after.size() - i <= shared)
                    line = LineAt(match.end - (match.after.size() - i));
                result += Ending(std::min(line, lines_.size() - 2));
                if (line + 1 < last) ++line;
            }
            return result;
        }
    };

    std::vector<Match> Locate(std::string_view source, std::span<DocumentReplacement const> replacements) {
        if (replacements.empty()) throw std::invalid_argument("Provide at least one replacement.");
        std::vector<Match> matches;
        matches.reserve(replacements.size());
        for (auto const& replacement : replacements) {
            ScalarCount(replacement.oldText);
            ScalarCount(replacement.newText);
            const auto before = Normalize(replacement.oldText);
            auto after = Normalize(replacement.newText);
            if (before.empty() && (!source.empty() || replacements.size() != 1))
                throw std::invalid_argument("Use empty old_text only for a single insertion into an empty document.");
            const auto number = matches.size() + 1;
            if (before == after) throw std::invalid_argument(std::format(
                "Replacement {} makes no change. Remove it from the batch.", number));
            const auto start = source.find(before);
            if (start == source.npos)
                throw std::invalid_argument(std::format(
                    "Replacement {} has no match. Read the current source and copy the exact old_text.", number));
            if (!before.empty() && source.find(before, start + 1) != source.npos)
                throw std::invalid_argument(std::format(
                    "Replacement {} matches more than once. Include unique surrounding text in old_text.", number));
            matches.push_back({start, start + before.size(), std::move(after), replacement.newText});
        }
        std::ranges::sort(matches, {}, &Match::begin);
        for (std::size_t i = 1; i < matches.size(); ++i)
            if (matches[i].begin < matches[i - 1].end)
                throw std::invalid_argument("Replacements overlap. Combine them into a single replacement.");
        return matches;
    }

    std::string_view TakeLine(std::string_view& text) {
        const auto end = text.find('\n');
        const auto line = text.substr(0, end == text.npos ? text.size() : end + 1);
        text.remove_prefix(line.size());
        return line;
    }

    std::size_t CountLines(std::string_view text) {
        return std::ranges::count(text, '\n') + (!text.empty() && !text.ends_with('\n'));
    }

    struct LineEdit {
        std::size_t first, last;
        std::string after;
    };

    // Coalesce changes touching the same line before expanding to context.
    // Only reconstruct affected lines, even when two edits are far apart.
    std::vector<LineEdit> ChangedLines(std::string_view utf8, Source const& source,
        std::span<DocumentChange const> changes) {
        std::vector<LineEdit> result;
        for (std::size_t i = 0; i < changes.size();) {
            auto first = source.FirstAffectedLine(changes[i].firstByte);
            auto cursor = source.Physical(source.Start(first));
            std::size_t last;
            std::string buffer;
            do {
                const auto& change = changes[i++];
                buffer += utf8.substr(cursor, change.firstByte - cursor);
                buffer += change.replacement;
                cursor = change.lastByte;
                last = source.LineAt(source.Logical(cursor));
            } while (i < changes.size() && source.FirstAffectedLine(changes[i].firstByte) <= last);
            last = std::min(last + 1, source.LineCount());
            buffer += utf8.substr(cursor, source.Physical(source.Start(last)) - cursor);
            if (buffer.contains('\r')) buffer = Normalize(buffer);
            std::string_view after = buffer;
            while (first < last) {
                const auto head = source.Lines(first, first + 1);
                if (!after.starts_with(head) || (!head.ends_with('\n') && after.size() != head.size())) break;
                after.remove_prefix(head.size());
                ++first;
            }
            while (last > first) {
                const auto tail = source.Lines(last - 1, last);
                if (!after.ends_with(tail) || (after.size() != tail.size() && after[after.size() - tail.size() - 1] != '\n')) break;
                after.remove_suffix(tail.size());
                --last;
            }
            if (first == last && after.empty()) continue;
            if (!result.empty() && first == result.back().last) {
                result.back().last = last;
                result.back().after += after;
            } else result.push_back({first, last, std::string(after)});
        }
        return result;
    }

    void AppendLines(std::string& out, char prefix, std::string_view text) {
        while (!text.empty()) {
            auto line = TakeLine(text);
            const bool ended = line.ends_with('\n');
            if (ended) line.remove_suffix(1);
            out += prefix;
            // Review text is selectable. Keep tabs and Markdown hard breaks
            // verbatim so copying a line never introduces display glyphs.
            out += line;
            out += '\n';
            if (!ended) out += "\\ No newline at end of file\n";
        }
    }

    void Preview(DocumentEdit& edit, std::string_view utf8, Source const& source) {
        constexpr std::size_t context = 2;
        const auto rows = ChangedLines(utf8, source, edit.changes);
        if (rows.empty()) throw std::invalid_argument("The combined replacements leave the document unchanged.");
        for (std::size_t i = 0; i < rows.size();) {
            const auto first = rows[i].first - std::min(rows[i].first, context);
            const auto newFirst = first + edit.addedLines - edit.removedLines;
            auto cursor = first;
            std::string body;
            do {
                const auto& row = rows[i++];
                AppendLines(body, ' ', source.Lines(cursor, row.first));
                AppendLines(body, '-', source.Lines(row.first, row.last));
                AppendLines(body, '+', row.after);
                edit.addedLines += CountLines(row.after);
                edit.removedLines += row.last - row.first;
                cursor = row.last;
            } while (i < rows.size() && rows[i].first <= cursor + 2 * context);
            const auto last = std::min(source.LineCount(), cursor + context);
            AppendLines(body, ' ', source.Lines(cursor, last));
            const auto oldCount = last - first;
            const auto newCount = last + edit.addedLines - edit.removedLines - newFirst;
            edit.preview += std::format("@@ -{},{} +{},{} @@\n",
                first + (oldCount != 0), oldCount, newFirst + (newCount != 0), newCount);
            edit.preview += body;
        }
    }

    DocumentEdit BuildPlan(std::string_view utf8, Source const& source, std::vector<DocumentChange> changes) {
        DocumentEdit edit;
        if (changes.empty()) return edit;
        edit.firstByte = changes.front().firstByte;
        std::size_t index = 0;
        VisitChanges(utf8, changes, [&](DocumentChange const& change, std::size_t start, std::size_t end) {
            if (utf8.substr(change.firstByte, change.lastByte - change.firstByte) == change.replacement)
                throw std::invalid_argument("The selected replacement makes no change.");
            changes[index].start = start;
            changes[index].end = end;
            ++index;
        });
        edit.changes = std::move(changes);
        Preview(edit, utf8, source);
        return edit;
    }

    DocumentEdit FromMatches(std::string_view utf8, Source const& source, std::span<Match const> matches) {
        std::vector<DocumentChange> changes;
        changes.reserve(matches.size());
        for (auto const& match : matches)
            changes.push_back({0, 0, source.Replacement(match), source.Physical(match.begin), source.Physical(match.end)});
        return BuildPlan(utf8, source, std::move(changes));
    }

    // Both generations can be compared in the intermediate draft: pending
    // occupies its inserted text there, next occupies the text it consumes.
    struct DraftSpan {
        std::size_t first, last;
        DocumentChange const& change;
        bool pending;
    };

    std::vector<DraftSpan> DraftSpans(std::string_view draft, DocumentEdit const& pending, DocumentEdit const& next) {
        std::vector<DraftSpan> earlier, later;
        std::size_t originalByte = 0, draftByte = 0;
        for (auto const& change : pending.changes) {
            const auto start = draftByte + (change.firstByte - originalByte);
            draftByte = start + change.replacement.size();
            earlier.push_back({start, draftByte, change, true});
            originalByte = change.lastByte;
        }
        VisitChanges(draft, next.changes, [&](DocumentChange const& change, std::size_t, std::size_t) {
            later.push_back({change.firstByte, change.lastByte, change, false});
        });
        std::vector<DraftSpan> spans;
        spans.reserve(earlier.size() + later.size());
        std::merge(earlier.begin(), earlier.end(), later.begin(), later.end(), std::back_inserter(spans),
            [](auto const& a, auto const& b) { return std::tie(a.first, a.last) < std::tie(b.first, b.last); });
        return spans;
    }

    // An edit can undo its neighbour without intersecting its draft range,
    // e.g. deleting one copy of a repeated word and inserting it beside the
    // other copy. Drop such runs without combining independent review items.
    void RemoveCancelledRuns(std::string_view original, std::vector<DocumentChange>& changes) {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < changes.size();) {
            const auto first = i;
            auto cursor = changes[i].firstByte;
            do {
                auto const& text = changes[i].replacement;
                if (original.substr(cursor, text.size()) != text) break;
                cursor += text.size();
                ++i;
            } while (i < changes.size() && changes[i - 1].lastByte == changes[i].firstByte &&
                cursor != changes[i - 1].lastByte);
            if (i > first && cursor == changes[i - 1].lastByte) continue;
            if (i == first) ++i;
            for (auto j = first; j < i; ++j, ++kept)
                if (kept != j) changes[kept] = std::move(changes[j]);
        }
        changes.resize(kept);
    }

    // Group intersecting edits transitively. An insertion made inside a
    // replacement belongs to that replacement. Adjacent edits stay separately
    // reviewable except when they map to the same insertion point.
    std::vector<DocumentChange> Compose(std::string_view original, std::string_view draft,
        std::span<DraftSpan const> spans) {
        std::vector<DocumentChange> result;
        std::size_t originalByte = 0, draftByte = 0;
        for (std::size_t i = 0; i < spans.size();) {
            const auto first = spans[i].first;
            const auto begin = originalByte + (first - draftByte);
            auto last = first, cursor = first;
            std::size_t consumed = 0, inserted = 0;
            std::string text;
            do {
                const auto& span = spans[i++];
                last = std::max(last, span.last);
                if (span.pending) {
                    consumed += span.change.lastByte - span.change.firstByte;
                    inserted += span.last - span.first;
                } else {
                    text += draft.substr(cursor, span.first - cursor);
                    text += span.change.replacement;
                    cursor = span.last;
                }
            } while (i < spans.size() && (spans[i].first < last ||
                (first == last && spans[i].first == first && spans[i].last == last)));
            text += draft.substr(cursor, last - cursor);
            draftByte = last;
            originalByte = begin + (last - first - inserted) + consumed;
            if (!result.empty() && result.back().firstByte == begin) {
                text.insert(0, result.back().replacement);
                result.pop_back();
            }
            if (original.substr(begin, originalByte - begin) != text)
                result.push_back({0, 0, std::move(text), begin, originalByte});
        }
        RemoveCancelledRuns(original, result);
        return result;
    }
}

DocumentEdit PlanDocumentEdit(std::string_view utf8, std::span<DocumentReplacement const> replacements) {
    const Source source(utf8);
    return FromMatches(utf8, source, Locate(source.text, replacements));
}

DocumentEdit PlanDocumentRange(std::string_view utf8, std::size_t firstByte, std::size_t lastByte,
    std::string_view replacement) {
    if (lastByte < firstByte) throw std::invalid_argument("The end of the selection precedes its start.");
    const Source source(utf8);
    const Match match{source.Logical(firstByte), source.Logical(lastByte), Normalize(replacement), replacement};
    return FromMatches(utf8, source, std::span(&match, 1));
}

DocumentEdit PlanDocumentChanges(std::string_view utf8, std::span<DocumentChange const> changes) {
    return BuildPlan(utf8, Source(utf8), {changes.begin(), changes.end()});
}

std::string PreviewDocument(std::string_view utf8, std::span<DocumentChange const> changes) {
    std::string result;
    result.reserve(utf8.size());
    std::size_t cursor = 0;
    VisitChanges(utf8, changes, [&](DocumentChange const& change, std::size_t, std::size_t) {
        result += utf8.substr(cursor, change.firstByte - cursor);
        result += change.replacement;
        cursor = change.lastByte;
    });
    result += utf8.substr(cursor);
    return result;
}

DocumentEdit ComposeDocumentEdit(std::string_view original, DocumentEdit const& pending, DocumentEdit const& next) {
    const auto draft = PreviewDocument(original, pending.changes);
    const auto spans = DraftSpans(draft, pending, next);
    auto changes = Compose(original, draft, spans);
    return BuildPlan(original, Source(original), std::move(changes));
}
}
