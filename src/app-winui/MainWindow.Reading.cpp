#include "pch.h"

import std;

#include "MainWindow.xaml.h"
#include "editor/reading/ReadingView.h"
#include "localization/Localization.h"
#include "workspace/WorkspaceIcons.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>

namespace winrt::Folia::implementation
{
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;

    bool MainWindow::IsReadingActive() const noexcept
    {
        auto view = editorGroups.Find(SelectedEditorView());
        return view && view->reading && HasActiveEditor();
    }

    std::shared_ptr<ReadingView> MainWindow::ActiveReadingView() const
    {
        if (auto found = readingViews.find(SelectedEditorView()); found != readingViews.end()) return found->second;
        return {};
    }

    void MainWindow::RegisterReadingMode()
    {
        for (auto const& button : {ReadingModeButton(), OtherReadingModeButton()})
            button.Content(MakeWorkspaceIcon(WorkspaceIcon::Reading));
        ReadingModeButton().Click(WindowEvent([this](auto const&, auto const&) { ToggleReadingMode(SelectedEditorView()); }));
        OtherReadingModeButton().Click(WindowEvent([this](auto const&, auto const&) {
            ToggleReadingMode(editorGroups.Selected(OtherEditorGroup(editorGroups.ActiveGroup())));
        }));
    }

    void MainWindow::SetReadingAdjustment(ReadingAdjustment adjustment, bool active)
    {
        auto flag = static_cast<unsigned>(adjustment);
        readingAdjustments = active ? readingAdjustments | flag : readingAdjustments & ~flag;
        for (auto const& [_, view] : readingViews) view->SetAdjusting(readingAdjustments != 0);
    }

    void MainWindow::ToggleReadingMode(std::uint64_t id)
    {
        auto entry = editorGroups.Find(id);
        auto tab = entry ? workspaceDocuments.Find(entry->document) : nullptr;
        if (!tab || !tab->editor || !tab->editor->loaded || tab->editor->controller.IsLoading()
            || closingDocument || closePending) return;
        auto active = id == SelectedEditorView();
        if (active)
        {
            SaveEditorView(id);
            HideFindBar();
            textInputController.FocusLeave();
            latexCompletionController.Cancel();
            if (inlineCompletion) inlineCompletion->Cancel();
            scrollController.Stop();
        }
        entry->reading = !entry->reading;
        UpdateWorkspaceContent();
        UpdateLoadingState();
        if (active && !entry->reading)
        {
            InitializeTextInput();
            EditorPane().UpdateLayout();
            ResizeEditorSurface(EditorSurface().ActualWidth(), EditorSurface().ActualHeight());
            RestoreEditorView(*entry);
        }
        if (active) FocusDocumentPresentation();
        QueueOtherGroupRender();
    }

    void MainWindow::UpdateReadingViews()
    {
        if (windowClosed) return;
        auto prepare = [&](std::uint64_t id, auto const& button) -> std::shared_ptr<ReadingView> {
            auto entry = editorGroups.Find(id);
            auto tab = entry ? workspaceDocuments.Find(entry->document) : nullptr;
            auto editor = tab && tab->editor ? tab->editor.get() : nullptr;
            bool enabled = editor && editor->loaded && !editor->opening && !editor->controller.IsLoading();
            bool reading = enabled && entry->reading;
            button.Visibility(editor ? Visibility::Visible : Visibility::Collapsed);
            button.IsEnabled(enabled);
            button.IsChecked(reading);
            auto label = Localize(reading ? L"ReadingLeave" : L"ReadingMode");
            Automation::AutomationProperties::SetName(button, label);
            ToolTipService::SetToolTip(button, box_value(label));
            if (!reading) return {};

            auto& instance = readingViews[id];
            if (!instance)
            {
                auto weak = get_weak();
                auto target = std::weak_ptr<WorkspaceDocument>(tab);
                ReadingView::Callbacks callbacks;
                callbacks.capture = [weak, target]() -> std::shared_ptr<const ReadingDocument> {
                    auto window = weak.get();
                    auto document = target.lock();
                    if (!window || window->windowClosed || !document) return {};
                    auto& source = *document->editor;
                    if (source.themeRevision != window->workspaceThemeRevision)
                    {
                        source.session.SetTheme(window->themeProfile);
                        source.themeRevision = window->workspaceThemeRevision;
                    }
                    return std::make_shared<const ReadingDocument>(ReadingDocument{
                        source.session.BuildPublicationRenderModel(true), source.session.BaseDirectory()});
                };
                callbacks.linkAt = [target](auto position) -> std::string {
                    if (auto document = target.lock())
                        if (auto interaction = document->editor->session.InteractionAt(position, true))
                            return interaction->link.value_or(std::string{});
                    return {};
                };
                callbacks.openLink = [weak, id](std::string href) {
                    if (auto window = weak.get(); window && !window->windowClosed && window->editorGroups.Find(id)
                        && !window->closingDocument && !window->closePending)
                    {
                        window->ActivateView(id);
                        if (window->HasActiveEditor())
                            window->documentController().OpenLink(std::move(href), [&](auto position) {
                                window->ScrollDocumentPresentation(position, EditorScrollAlignment::Start);
                            });
                    }
                };
                callbacks.copy = [target](auto selection) {
                    if (auto document = target.lock()) return document->editor->session.CopyRenderedSelection(selection);
                    return std::string{};
                };
                callbacks.viewportChanged = [weak, id](WorkspaceViewport const& viewport,
                    folia::RenderModel const& model, bool atEnd) {
                    if (auto window = weak.get(); window && !window->windowClosed)
                    {
                        if (auto view = window->editorGroups.Find(id)) view->viewport = viewport;
                        if (window->SelectedEditorView() == id)
                            window->sidebarController.SyncViewport(model, viewport.position, atEnd);
                    }
                };
                callbacks.activate = [weak, id] {
                    if (auto window = weak.get(); window && !window->windowClosed
                        && !window->closingDocument && !window->closePending
                        && window->SelectedEditorView() != id && window->editorGroups.Find(id))
                    {
                        window->ActivateView(id);
                        window->FocusDocumentPresentation();
                    }
                };
                callbacks.exit = [weak, id] {
                    if (auto window = weak.get(); window && !window->windowClosed)
                        window->ToggleReadingMode(id);
                };
                instance = ReadingView::Create(entry->viewport, std::move(callbacks));
                instance->SetAdjusting(readingAdjustments != 0);
            }
            instance->Update(editor->session.Revision(), editor->session.BaseDirectory(), workspaceThemeRevision,
                themeProfile, appSettings.textLayouts.reading, appSettings.media);
            return instance;
        };
        auto active = SelectedEditorView();
        auto other = editorGroups.Selected(OtherEditorGroup(editorGroups.ActiveGroup()));
        auto first = prepare(active, ReadingModeButton());
        auto second = prepare(other, OtherReadingModeButton());
        if (first) sidebarController.Refresh(editorSession().RenderedOutline());

        auto mainHost = ReadingModeHost(), alternateHost = OtherReadingModeHost();
        Windows::Foundation::IInspectable mainContent = first ? first->Element().as<Windows::Foundation::IInspectable>() : nullptr;
        Windows::Foundation::IInspectable alternateContent = second ? second->Element().as<Windows::Foundation::IInspectable>() : nullptr;
        auto attachMain = mainHost.Content() != mainContent;
        auto attachAlternate = alternateHost.Content() != alternateContent;
        if (attachMain) mainHost.Content(nullptr);
        if (attachAlternate) alternateHost.Content(nullptr);
        if (attachMain && first)
        {
            mainHost.Content(mainContent);
            first->QueueViewportUpdate();
        }
        if (attachAlternate && second)
        {
            alternateHost.Content(alternateContent);
            second->QueueViewportUpdate();
        }
        mainHost.Visibility(first ? Visibility::Visible : Visibility::Collapsed);
        alternateHost.Visibility(second ? Visibility::Visible : Visibility::Collapsed);
        std::erase_if(readingViews, [&](auto const& value) {
            return (value.first != active || !first) && (value.first != other || !second);
        });
    }

    void MainWindow::FocusDocumentPresentation()
    {
        if (auto view = ActiveReadingView()) view->Focus();
        else if (HasActiveEditor()) EditorSurface().Focus(FocusState::Programmatic);
    }

    void MainWindow::ScrollDocumentPresentation(folia::TextPosition position, EditorScrollAlignment alignment)
    {
        if (auto view = ActiveReadingView()) view->ScrollTo(position, alignment);
        else if (editorRenderer.ScrollToPosition(position, alignment)) RenderEditorSurface();
    }
}
