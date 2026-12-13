export module folia.ai.agent.document_edit;
import std;

export namespace folia::ai::agent {
    struct DocumentReplacement {
        std::string oldText, newText;
    };

    struct DocumentChange {
        // Half-open Unicode scalar offsets in the original source. Replacement
        // text is UTF-8 with the document's physical line endings.
        std::size_t start, end;
        std::string replacement;
        // The same range in the immutable UTF-8 snapshot used for review.
        std::size_t firstByte{}, lastByte{};
    };

    struct DocumentEdit {
        std::vector<DocumentChange> changes;
        std::string preview;
        std::size_t addedLines = 0, removedLines = 0;
        // The first replacement starts at the same byte in both versions.
        std::size_t firstByte = 0;
    };

    // Match the entire batch against one snapshot. Changes are returned in
    // source order. Invalid or ambiguous batches throw std::invalid_argument.
    DocumentEdit PlanDocumentEdit(std::string_view utf8, std::span<DocumentReplacement const> replacements);

    // A known byte range can select one occurrence or an insertion point.
    DocumentEdit PlanDocumentRange(std::string_view utf8, std::size_t firstByte, std::size_t lastByte,
        std::string_view replacement);
    // Rebuild a selection in original source order, keeping the supplied
    // physical endings. PreviewDocument materializes only a temporary draft.
    DocumentEdit PlanDocumentChanges(std::string_view utf8, std::span<DocumentChange const> changes);
    std::string PreviewDocument(std::string_view utf8, std::span<DocumentChange const> changes);
    // next is relative to the preview of pending. The result is relative to
    // original and is empty when the additional edits undo all pending edits.
    DocumentEdit ComposeDocumentEdit(std::string_view original, DocumentEdit const& pending, DocumentEdit const& next);
}
