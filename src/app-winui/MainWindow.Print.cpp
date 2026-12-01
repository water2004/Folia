#include "pch.h"
import std;
#include "MainWindow.xaml.h"
#include "export/PrintView.h"
#include "localization/Localization.h"

namespace winrt::Folia::implementation
{
    using namespace Microsoft::UI::Xaml;

    void MainWindow::RegisterPrintTabs()
    {
        for (auto group : {EditorGroup::Left, EditorGroup::Right})
        {
            auto host = group == EditorGroup::Left ? LeftPrintHost() : RightPrintHost();
            host.AddHandler(UIElement::PointerPressedEvent(), box_value(Input::PointerEventHandler(
                WindowEvent([this, group](auto const&, Input::PointerRoutedEventArgs const&) {
                    if (group != editorGroups.ActiveGroup() && !closePending && !closingDocument)
                        ActivateView(editorGroups.Selected(group));
                }))), true);
            host.GotFocus(WindowEvent([this, group](auto const&, auto const&) {
                if (group != editorGroups.ActiveGroup() && !closePending && !closingDocument)
                    ActivateView(editorGroups.Selected(group));
            }));
        }
    }

    std::shared_ptr<EditorPrintSource const> MainWindow::CapturePrintSource(std::uint64_t id, bool rendered)
    {
        auto tab = workspaceDocuments.Find(id);
        if (!tab || !tab->editor || !tab->editor->loaded) return nullptr;
        auto& editor = tab->editor->session;
        auto name = editor.HasFile() ? editor.DisplayName() : Localize(L"UntitledMarkdown");
        return std::make_shared<EditorPrintSource>(EditorPrintSource{
            editor.BuildPublicationRenderModel(rendered), editor.BaseDirectory(), std::wstring(name),
            appSettings.media, editor.Revision()});
    }

    std::function<std::shared_ptr<EditorPrintSource const>()> MainWindow::PrintSourceCallback(std::uint64_t id, bool rendered)
    {
        return [weak = get_weak(), id, rendered] {
            if (auto window = weak.get(); window && !window->windowClosed) return window->CapturePrintSource(id, rendered);
            return std::shared_ptr<EditorPrintSource const>{};
        };
    }

    void MainWindow::OpenPrintTab()
    {
        if (!HasActiveEditor() || closePending || closingDocument || relocatingFiles) return;
        try
        {
            textInputController.FocusLeave();
            auto sourceId = workspaceDocuments.Active()->id;
            auto rendered = IsReadingActive();
            auto source = CapturePrintSource(sourceId, rendered);
            if (!source) return;
            auto tab = workspaceDocuments.FindPrint(sourceId);
            if (tab)
            {
                auto const& view = printViews.at(tab->id);
                view->UpdateSource(source);
                view->Rehost(WindowHandle(), PrintSourceCallback(sourceId, rendered));
                tab->printTitle = source->name;
            }
            else
            {
                auto view = PrintView::Create(
                    WindowHandle(), source, appSettings.textLayouts.reading, PrintSourceCallback(sourceId, rendered));
                tab = workspaceDocuments.OpenPrint(sourceId, source->name);
                printViews.emplace(tab->id, std::move(view));
            }
            tab->printRendered = rendered;
            auto viewId = FindDocumentView(tab->id);
            if (!viewId)
            {
                auto group = editorGroups.ActiveGroup();
                auto views = editorGroups.Views(group);
                auto sourceView = std::ranges::find(views, SelectedEditorView(), &WorkspaceEditorView::id);
                auto position = static_cast<std::size_t>(sourceView - views.begin());
                viewId = editorGroups.Add(group, tab->id, position + 1);
            }
            ActivateView(viewId);
            RefreshDocumentTabs();
            UpdateDocumentTab(tab->id);
        }
        catch (hresult_error const& error) { ShowError(LocalizeFormat(L"PrintPreviewFailed", {error.message()})); }
        catch (std::exception const& error) { ShowError(LocalizeFormat(L"PrintPreviewFailed", {to_hstring(error.what())})); }
    }

    void MainWindow::UpdatePrintTabs()
    {
        if (printViews.empty() && LeftPrintHost().Visibility() == Visibility::Collapsed
            && RightPrintHost().Visibility() == Visibility::Collapsed) return;
        auto page = [&](EditorGroup group) -> std::shared_ptr<PrintView> {
            auto view = editorGroups.Find(editorGroups.Selected(group));
            auto tab = view ? workspaceDocuments.Find(view->document) : nullptr;
            if (!tab || tab->kind != WorkspaceTabKind::Print) return {};
            auto found = printViews.find(tab->id);
            if (found == printViews.end()) return {};
            found->second->EnableRefresh(bool(workspaceDocuments.Find(tab->printSource)));
            return found->second;
        };
        auto left = page(EditorGroup::Left);
        auto right = page(EditorGroup::Right);
        auto leftHost = LeftPrintHost(), rightHost = RightPrintHost();
        Windows::Foundation::IInspectable lhs = left ? left->Element().as<Windows::Foundation::IInspectable>() : nullptr;
        Windows::Foundation::IInspectable rhs = right ? right->Element().as<Windows::Foundation::IInspectable>() : nullptr;
        if (leftHost.Content() != lhs) leftHost.Content(nullptr);
        if (rightHost.Content() != rhs) rightHost.Content(nullptr);
        if (leftHost.Content() != lhs) leftHost.Content(lhs);
        if (rightHost.Content() != rhs) rightHost.Content(rhs);
        leftHost.Visibility(left ? Visibility::Visible : Visibility::Collapsed);
        rightHost.Visibility(right ? Visibility::Visible : Visibility::Collapsed);
        std::erase_if(printViews, [&](auto const& entry) { return !workspaceDocuments.Find(entry.first); });
    }

    void MainWindow::TakePrintView(MainWindow& source, std::uint64_t id)
    {
        auto view = source.printViews.extract(id);
        if (view.empty()) return;
        auto element = view.mapped()->Element();
        for (auto const& host : {source.LeftPrintHost(), source.RightPrintHost()})
            if (host.Content() == element) host.Content(nullptr);
        auto tab = workspaceDocuments.Find(id);
        view.mapped()->Rehost(WindowHandle(), PrintSourceCallback(tab->printSource, tab->printRendered));
        printViews.insert(std::move(view));
    }
}
