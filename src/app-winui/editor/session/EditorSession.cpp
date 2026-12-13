#include "pch.h"
#include "editor/session/EditorSession.h"
#include "localization/Localization.h"

import folia.core.editor;
import folia.markdown.document_text;
import folia.markdown.document;
import folia.markdown.ast;
import folia.core.document_interaction;
import folia.core.document_inline_format;
import folia.core.document_content_context;
import folia.core.document_copy;
import folia.core.table_selection;
import folia.core.document_footnotes;
import folia.core.render_builder;
import folia.core.render_model;
import folia.core.render_fragments;
import folia.core.search;
import folia.core.source_editor;
import folia.core.source_render;
import folia.markdown.utf;

namespace winrt::Folia
{
    EditorSession::EditorSession() : core_(std::make_unique<detail::EditorSessionCore>())
    {
        RebuildCore();
    }

    EditorSession::~EditorSession() = default;
    EditorSession::EditorSession(EditorSession&&) noexcept = default;
    EditorSession& EditorSession::operator=(EditorSession&&) noexcept = default;

    void EditorSession::Open(
        winrt::Windows::Storage::StorageFile const& file,
        winrt::hstring const& text,
        folia::encoding::DocumentEncoding encoding,
        std::vector<folia::encoding::DocumentEncodingCandidate> encodingCandidates,
        LoadProgress progress,
        bool encodingExplicit)
    {
        file_ = file;
        text_ = text;
        encoding_ = std::move(encoding);
        encodingCandidates_ = std::move(encodingCandidates);
        encodingExplicit_ = encodingExplicit;
        ++revision_;
        RebuildCore(std::move(progress));
    }

    void EditorSession::SaveAs(winrt::Windows::Storage::StorageFile const& file)
    {
        file_ = file;
        core_->baseDirectory = std::filesystem::path(file_.Path().c_str()).parent_path().wstring();
    }

    void EditorSession::SetText(winrt::hstring const& text)
    {
        text_ = text;
        ++revision_;
        RebuildCore();
    }

    folia::MarkdownStream EditorSession::BeginMarkdownStream() const { return core_->editor.begin_markdown_stream(); }

    void EditorSession::AppendMarkdown(folia::MarkdownStream& stream, std::string_view delta)
    {
        if (auto change = core_->editor.append_markdown(stream, folia::utf8_to_cps(delta))) {
            ++revision_;
            RebuildRenderModel(&*change);
        }
    }

    std::string EditorSession::SelectedDisplayText() const { return folia::cps_to_utf8(core_->editor.selected_text_cps()); }

    void EditorSession::SetTheme(folia::ThemeProfile const& theme)
    {
        core_->theme = theme;
        RebuildRenderModel();
    }

    void EditorSession::RebuildCore(LoadProgress progress)
    {
        ClearSearch();
        core_->editSnapshot = {};
        core_->renderedSearchFragments.clear();
        core_->renderedSearchRevision = (std::numeric_limits<std::uint64_t>::max)();
        core_->baseDirectory = file_ ? std::filesystem::path(file_.Path().c_str()).parent_path().wstring() : std::wstring{};
        core_->editor = folia::Editor(
            winrt::to_string(text_),
            folia::default_dialect(),
            std::move(progress));
        text_ = {};
        RefreshCharacterCount();
        RebuildRenderModel();
    }

    void EditorSession::RebuildRenderModel(folia::EditorDocumentChange const* change)
    {
        if (core_->editor.source_editor())
        {
            core_->renderModel = folia::build_source_render_model_incremental(
                *core_->editor.source_editor(),
                std::move(core_->renderModel));
        }
        else if (change)
        {
            folia::RenderModelUpdate update;
            update.structural = change->structural;
            update.structural_locality_known = change->structural_locality_known;
            update.structural_anchors = change->structural_anchors;
            update.tree_deltas = change->tree_deltas;
            std::unordered_set<std::uint64_t> owners;
            for (auto const& operation : change->text_operations)
            {
                auto const& edit = change->forward ? operation.forward : operation.inverse;
                if (owners.insert(edit.container_id.v).second)
                {
                    update.changed_owners.push_back(edit.container_id);
                }
            }
            core_->renderModel = folia::build_render_model_incremental(
                core_->editor.document(),
                core_->editor.outline(),
                core_->editor.symbols(),
                core_->theme,
                std::move(core_->renderModel),
                update);
        }
        else
        {
            core_->renderModel = ShouldVirtualizeRenderModel()
                ? folia::build_virtualized_render_model(
                    core_->editor.document(),
                    core_->editor.outline(),
                    core_->editor.symbols(),
                    core_->theme)
                : folia::build_render_model(
                    core_->editor.document(),
                    core_->editor.outline(),
                    core_->editor.symbols(),
                    core_->theme);
        }
        core_->renderModel.revision = revision_;
    }

    bool EditorSession::ShouldVirtualizeRenderModel() const
    {
        if (!core_ || core_->editor.source_editor()) return false;
        auto const& document = core_->editor.document();
        // Use the same physical-fragment working-set policy for a long list
        // and for many independent paragraphs. Small documents still take the
        // identical projection path eagerly; this is only a cache policy.
        return document.root.children.size() > folia::render_fragment_leaf_limit
            || document.cached_editable_order.size() > folia::render_fragment_leaf_limit;
    }

    void EditorSession::MaterializeRenderBlocks(std::size_t begin, std::size_t end)
    {
        if (!core_ || core_->editor.source_editor() || !core_->renderModel.virtualized) return;
        folia::materialize_render_model_range(
            core_->renderModel,
            core_->editor.document(),
            core_->editor.symbols(),
            core_->theme,
            begin,
            end);
    }

    void EditorSession::ReleaseRenderBlocksOutside(std::size_t begin, std::size_t end)
    {
        if (!core_ || core_->editor.source_editor() || !core_->renderModel.virtualized) return;
        folia::release_render_model_blocks_outside(
            core_->renderModel,
            core_->editor.document(),
            core_->theme,
            begin,
            end);
    }

    void EditorSession::SetSelection(folia::TextPosition anchor, folia::TextPosition active)
    {
        SetSelection(folia::TextSelection{anchor, active});
    }

    void EditorSession::SetSelection(folia::TextSelection selection)
    {
        auto& anchor = selection.anchor;
        auto& active = selection.active;
        if (core_->editor.source_editor())
        {
            auto anchorOffset = core_->editor.source_editor()->source_offset_from_position(anchor);
            auto activeOffset = core_->editor.source_editor()->source_offset_from_position(active);
            if (!anchorOffset || !activeOffset) return;
            core_->editor.set_source_selection({*anchorOffset, *activeOffset, anchor.affinity, active.affinity});
            return;
        }
        auto anchorSource = core_->editor.editable_source(anchor.container_id);
        auto activeSource = core_->editor.editable_source(active.container_id);
        if (!anchorSource || !activeSource) return;
        anchor.source_offset = (std::min)(anchor.source_offset, anchorSource->size());
        active.source_offset = (std::min)(active.source_offset, activeSource->size());
        core_->editor.set_selection(selection);
    }

    bool EditorSession::HasSelection() const
    {
        return core_->editor.source_editor()
            ? !core_->editor.source_editor()->selection().is_caret()
            : !core_->editor.selection().is_caret();
    }

    bool EditorSession::SelectionCovers(folia::TextPosition position) const
    {
        const auto selection = Selection();
        if (selection.is_caret()) return false;
        if (selection.anchor.container_id != selection.active.container_id)
            if (const auto owner = TableTextOwner(selection); owner && owner != TableTextOwner(position)) return false;
        const auto& ranks = RenderModel().editable_index;
        auto anchor = ranks.find(selection.anchor.container_id.v);
        auto active = ranks.find(selection.active.container_id.v);
        auto candidate = ranks.find(position.container_id.v);
        if (!anchor || !active || !candidate) return false;
        const auto a = std::pair{anchor->second, selection.anchor.source_offset};
        const auto b = std::pair{active->second, selection.active.source_offset};
        const auto point = std::pair{candidate->second, position.source_offset};
        return point >= (std::min)(a, b) && point <= (std::max)(a, b);
    }

    std::u32string EditorSession::SelectedSource() const
    {
        return core_->editor.source_editor()
            ? core_->editor.source_editor()->selected_text()
            : core_->editor.selected_markdown_cps();
    }

    std::string EditorSession::SelectedTextUtf8() const
    {
        return folia::cps_to_utf8(SelectedSource());
    }

    bool EditorSession::CanCopyTable() const
    {
        return !core_->editor.source_editor()
            && folia::document_table_cell_address(core_->editor.document(), Selection().active.container_id).has_value();
    }

    bool EditorSession::SelectionInSameTable(folia::TextPosition position) const
    {
        if (core_->editor.source_editor()) return false;
        auto const& document = core_->editor.document();
        auto selection = Selection();
        auto target = folia::document_table_cell_address(document, position.container_id);
        auto anchor = folia::document_table_cell_address(document, selection.anchor.container_id);
        auto active = folia::document_table_cell_address(document, selection.active.container_id);
        return target && anchor && active && target->table_id == anchor->table_id && target->table_id == active->table_id;
    }

    std::optional<folia::TextPosition> EditorSession::TableEnterTarget() const
    {
        if (core_->editor.source_editor()) return std::nullopt;
        return folia::document_table_enter_target(core_->editor.document(), Selection());
    }

    std::optional<folia::NodeId> EditorSession::TableTextOwner(folia::TextPosition position) const
    {
        return core_->editor.source_editor() ? std::nullopt
            : folia::document_table_text_owner(core_->editor.document(), position);
    }

    std::optional<folia::NodeId> EditorSession::TableTextOwner(folia::TextSelection selection) const
    {
        if (selection.selects_cells()) return std::nullopt;
        const auto owner = TableTextOwner(selection.active);
        if (owner && selection.anchor.container_id != selection.active.container_id
            && owner != TableTextOwner(selection.anchor)) return std::nullopt;
        return owner;
    }

    std::optional<folia::TextSelection> EditorSession::TableTextContents(folia::TextPosition position) const
    {
        return core_->editor.source_editor() ? std::nullopt
            : folia::document_table_cell_contents(core_->editor.document(), position);
    }

    std::optional<folia::TextSelection> EditorSession::TableEscapeSelection() const
    {
        if (core_->editor.source_editor()) return std::nullopt;
        return folia::document_table_escape_selection(core_->editor.document(), Selection());
    }

    folia::TextSelection EditorSession::TextInputSelection() const
    {
        const auto selection = Selection();
        if (selection.selects_cells())
            if (const auto source = TextInputSourceView(selection.active.container_id))
                return {{selection.active.container_id, 0},
                    {selection.active.container_id, source->size(), folia::TextAffinity::Upstream}};
        return selection;
    }

    std::optional<folia::TableCellDetails> EditorSession::TableCellDetails(folia::TextPosition position) const
    {
        if (core_->editor.source_editor()) return std::nullopt;
        return folia::document_table_cell_details(core_->editor.document(), position);
    }

    std::optional<folia::TableCellAddress> EditorSession::TableAddress(folia::TextPosition position) const
    {
        return core_->editor.source_editor() ? std::nullopt
            : folia::document_visual_table_cell_address(core_->editor.document(), position);
    }

    bool EditorSession::TableSelectionIncludes(folia::TextPosition position) const
    {
        const auto selected = TableSelection();
        const auto cell = TableAddress(position);
        return selected && cell && selected->table == cell->table_id
            && selected->region.contains({cell->row, cell->column});
    }

    std::optional<folia::TableCellSelection> EditorSession::TableSelection() const
    {
        return folia::document_table_cell_selection(core_->editor.document(), Selection());
    }

    void EditorSession::SetTableScrollOffset(folia::NodeId table, float offset)
    {
        if (offset > 0.0f) core_->tableScrollOffsets[table.v] = offset;
        else core_->tableScrollOffsets.erase(table.v);
    }

    std::optional<std::pair<std::u32string, std::u32string>> EditorSession::TableClipboard(bool selected, bool plain) const
    {
        if (core_->editor.source_editor()) return std::nullopt;
        auto selection = Selection();
        auto cells = selected ? folia::document_table_cell_selection(core_->editor.document(), selection) : std::nullopt;
        if (selected && !cells) return std::nullopt;
        auto contents = folia::document_table_clipboard(core_->editor.document(), selection.active,
            cells ? std::optional{cells->region} : std::nullopt, plain, &core_->theme.colors);
        if (!contents) return std::nullopt;
        return std::pair{selected ? std::move(contents->tab_separated) : std::move(contents->markdown),
            std::move(contents->html)};
    }

    bool EditorSession::HasFile() const
    {
        return file_ != nullptr;
    }

    winrt::Windows::Storage::StorageFile EditorSession::File() const
    {
        return file_;
    }

    winrt::hstring EditorSession::Text() const
    {
        return winrt::to_hstring(TextUtf8());
    }

    std::string EditorSession::TextUtf8() const
    {
        if (!core_) return winrt::to_string(text_);
        return core_->editor.source_editor()
            ? folia::cps_to_utf8(core_->editor.source_editor()->source())
            : core_->editor.markdown_utf8();
    }

    folia::encoding::DocumentEncoding const& EditorSession::Encoding() const
    {
        return encoding_;
    }

    std::span<folia::encoding::DocumentEncodingCandidate const> EditorSession::EncodingCandidates() const
    {
        return encodingCandidates_;
    }

    void EditorSession::SetEncoding(folia::encoding::DocumentEncoding encoding)
    {
        encoding_ = std::move(encoding);
        encodingCandidates_.clear();
        encodingCandidates_.push_back({ encoding_.name, 100 });
        encodingExplicit_ = true;
    }

    bool EditorSession::EncodingWasExplicit() const
    {
        return encodingExplicit_;
    }

    winrt::hstring EditorSession::DisplayName() const
    {
        if (file_) return file_.Name();
        return draftName_.empty() ? Localize(L"UntitledMarkdown") : draftName_;
    }

    winrt::hstring EditorSession::Path() const
    {
        return file_ ? file_.Path() : L"";
    }

    uint64_t EditorSession::Revision() const
    {
        return revision_;
    }

    std::uint64_t EditorSession::ContentState() const noexcept
    {
        return core_->editor.content_state();
    }

    void EditorSession::RefreshCharacterCount()
    {
        core_->characterCount = core_->editor.source_editor()
            ? core_->editor.source_editor()->source().size()
            : folia::document_text_character_count(core_->editor.document());
    }

    std::size_t EditorSession::CharacterCount() const
    {
        return core_->characterCount;
    }

    std::optional<EditorDocumentInteraction> EditorSession::InteractionAt(folia::TextPosition position, bool rendered) const
    {
        if (!rendered && core_->editor.source_editor()) return std::nullopt;
        auto interaction = folia::document_interaction_at(core_->editor.document(), position);
        if (!interaction) return std::nullopt;
        return EditorDocumentInteraction{
            std::move(interaction->link),
            std::move(interaction->tooltip),
        };
    }

    std::string EditorSession::CopyRenderedSelection(folia::TextSelection selection) const
    {
        auto source = folia::document_selected_markdown(core_->editor.document(), selection);
        return source ? folia::cps_to_utf8(*source) : std::string{};
    }

    folia::TextSelection EditorSession::Selection() const
    {
        return core_->editor.source_editor() ? core_->editor.source_editor()->projected_selection() : core_->editor.selection();
    }

    folia::InlineStyle EditorSession::ActiveInlineStyle() const
    {
        folia::InlineStyle style;
        if (core_->editor.source_editor()) return style;
        auto const& document = core_->editor.document();
        auto const& selection = core_->editor.selection();
        auto active = [&](folia::InlineFormat kind) {
            return folia::document_inline_format_active(document, selection, kind);
        };
        style.bold = active(folia::InlineFormat::Strong);
        style.italic = active(folia::InlineFormat::Emphasis);
        style.strikethrough = active(folia::InlineFormat::Strikethrough);
        style.code = active(folia::InlineFormat::Code) ? folia::CodeStyle::Inline : folia::CodeStyle::None;
        return style;
    }

    folia::platform::editor::EditorShortcutScope EditorSession::ShortcutScope() const
    {
        using folia::DocumentContentContext;
        using folia::platform::editor::EditorShortcutScope;
        if (core_->editor.source_editor()) return EditorShortcutScope::Global;
        switch (folia::document_content_context_at(
            core_->editor.document(), core_->editor.selection().active))
        {
            case DocumentContentContext::Code: return EditorShortcutScope::Code;
            case DocumentContentContext::Math: return EditorShortcutScope::Math;
            case DocumentContentContext::Normal:
                if (auto block = folia::find_document_block(core_->editor.document(),
                        core_->editor.selection().active.container_id);
                    block && block->kind == folia::BlockKind::TableCell)
                    return EditorShortcutScope::Table;
                return EditorShortcutScope::Global;
        }
        return EditorShortcutScope::Global;
    }

    std::optional<EditorLatexCompletionSource> EditorSession::LatexCompletionSourceAtCaret() const
    {
        if (core_->editor.source_editor()) return std::nullopt;
        auto selection = core_->editor.selection();
        if (!selection.is_caret()) return std::nullopt;
        if (folia::document_content_context_at(core_->editor.document(), selection.active)
            != folia::DocumentContentContext::Math)
            return std::nullopt;
        auto source = folia::document_editable_text_view(
            core_->editor.document(), selection.active.container_id);
        if (!source) return std::nullopt;
        return EditorLatexCompletionSource{
            .container = selection.active.container_id,
            .source = *source,
            .caret = selection.active.source_offset,
        };
    }

    folia::RenderModel const& EditorSession::RenderModel() const
    {
        return core_->renderModel;
    }

    folia::RenderModel EditorSession::BuildPublicationRenderModel(bool rendered) const
    {
        if (!rendered && core_->editor.source_editor()) return core_->renderModel;
        return folia::build_render_model(
            core_->editor.document(),
            core_->editor.outline(),
            core_->editor.symbols(),
            core_->theme);
    }

    folia::Outline const& EditorSession::RenderedOutline() const
    {
        return core_->editor.outline();
    }

    std::optional<folia::TextPosition> EditorSession::FootnoteDefinitionTarget(std::string_view label) const
    {
        if (core_->editor.source_editor()) return std::nullopt;
        return folia::footnote_definition_target(
            core_->editor.document(), core_->editor.symbols(), label);
    }

    std::optional<folia::TextPosition> EditorSession::FirstFootnoteReferenceTarget(std::string_view label) const
    {
        if (core_->editor.source_editor()) return std::nullopt;
        return folia::first_footnote_reference_target(
            core_->editor.symbols(), label);
    }

    std::string EditorSession::FootnotePreview(std::string_view label) const
    {
        if (core_->editor.source_editor()) return {};
        return folia::footnote_preview(
            core_->editor.document(), core_->editor.symbols(), label, 240);
    }

    std::wstring const& EditorSession::BaseDirectory() const
    {
        return core_->baseDirectory;
    }

    detail::EditorRenderFrame EditorSession::RenderFrame()
    {
        const auto selection = Selection();
        return detail::EditorRenderFrame{
            core_->renderModel,
            selection,
            core_->searchHighlights,
            core_->baseDirectory,
            core_->renderModel.virtualized
                ? std::function<void(std::size_t, std::size_t)>{
                    [this](auto begin, auto end) { MaterializeRenderBlocks(begin, end); }}
                : std::function<void(std::size_t, std::size_t)>{},
            core_->renderModel.virtualized
                ? std::function<void(std::size_t, std::size_t)>{
                    [this](auto begin, auto end) { ReleaseRenderBlocksOutside(begin, end); }}
                : std::function<void(std::size_t, std::size_t)>{},
            {}, {}, folia::document_table_cell_selection(core_->editor.document(), selection), &core_->tableScrollOffsets,
            TableTextOwner(selection).value_or(folia::NodeId{}),
        };
    }
}
