#include "pch.h"
#include "MainWindow.xaml.h"
#include "App.xaml.h"
#include "localization/Localization.h"

namespace winrt::Folia::implementation {
    winrt::Windows::Foundation::IAsyncOperation<Microsoft::UI::Xaml::Controls::ContentDialogResult>
        MainWindow::ConfirmUnsavedChangesAsync(std::uint64_t id) {
        auto lifetime = get_strong();
        auto document = workspaceDocuments.Find(id);
        if (!document || !document->editor || windowClosed) co_return Microsoft::UI::Xaml::Controls::ContentDialogResult::None;
        using namespace Microsoft::UI::Xaml::Controls;
        ContentDialog dialog;
        dialog.XamlRoot(Root().XamlRoot());
        dialog.Title(winrt::box_value(Localize(L"UnsavedChangesTitle")));
        auto const& session = document->editor->session;
        auto name = session.DisplayName();
        dialog.Content(winrt::box_value(LocalizeFormat(L"UnsavedChangesMessage", {name})));
        dialog.PrimaryButtonText(Localize(L"Save"));
        dialog.SecondaryButtonText(Localize(L"DiscardChanges"));
        dialog.CloseButtonText(Localize(L"Cancel"));
        dialog.DefaultButton(ContentDialogButton::Primary);
        co_return co_await dialog.ShowAsync();
    }

    winrt::fire_and_forget MainWindow::ConfirmWindowCloseAsync() {
        if (closePending || closingDocument || windowClosed) co_return;
        auto lifetime = get_strong();
        closePending = true;
        UpdateLoadingState();
        try {
            textInputController.FocusLeave();
            std::vector<std::shared_ptr<winrt::Folia::WorkspaceDocument>> documents(workspaceDocuments.Items().begin(), workspaceDocuments.Items().end());
            bool approved = true;
            if (std::ranges::any_of(documents, [&](auto const& doc) { return InlinePending(doc->id); }))
                approved = co_await ConfirmDiscardEditsAsync();
            for (auto const& document : documents) {
                if (!approved) break;
                if (!document->editor || !document->IsModified() || App::Current()->OtherDocumentWindow(this, document->id)) continue;
                ActivateDocument(document->id);
                if (!co_await document->editor->controller.ConfirmCloseAsync()) { approved = false; break; }
            }
            // A reply may finish while a document save prompt is open.
            if (approved) {
                for (auto const& document : documents) {
                    if (document->kind != WorkspaceTabKind::Chat) continue;
                    if (!co_await ConfirmChatCloseAsync(document->id)) { approved = false; break; }
                }
            }
            if (approved) { closeApproved = true; Close(); }
        } catch (winrt::hresult_error const& error) {
            ShowError(LocalizeFormat(L"StatusSaveFailed", {error.message()}));
        } catch (std::exception const& error) {
            ShowError(LocalizeFormat(L"StatusSaveFailed", {winrt::to_hstring(error.what())}));
        }
        closePending = false;
        if (!windowClosed) UpdateLoadingState();
    }
}
