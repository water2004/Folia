#include "pch.h"
#include "app/support/TestPaths.h"
#include "settings/storage/ModelCatalog.h"
#include "storage/AssetPaths.h"
#include "storage/JsonRecords.h"
#include <wil/resource.h>
#include "support/folia_test.hpp"
#include "../support/DocumentControllerFixture.h"
#include "visual_window.h"
#include "localization/Localization.h"
#include "settings/views/SettingsView.h"
#include "theme/ThemeConfig.h"
#include "../support/CompletionHttpServer.h"
#include <winrt/Microsoft.UI.Xaml.Automation.Peers.h>
#include <winrt/Microsoft.UI.Xaml.Automation.Provider.h>
#include <microsoft.ui.xaml.window.h>

namespace {
using namespace boost::ut;
using namespace winrt::Microsoft::UI::Xaml;
using namespace winrt::Microsoft::UI::Xaml::Controls;
using namespace document_tests;
template<class T> T First(DependencyObject const& parent) {
    if (auto value = parent.try_as<T>()) return value;
    for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(parent); ++i)
        if (auto found = First<T>(Media::VisualTreeHelper::GetChild(parent, i))) return found;
    return nullptr;
}
TextBlock Description(DependencyObject const& parent, winrt::hstring const& text) {
    if (auto value = parent.try_as<TextBlock>(); value && value.Text() == text) return value;
    for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(parent); ++i)
        if (auto found = Description(Media::VisualTreeHelper::GetChild(parent, i), text)) return found;
    return nullptr;
}
template<class T> T Field(DependencyObject const& parent, winrt::hstring const& label) {
    if (auto value = parent.try_as<T>(); value && (Automation::AutomationProperties::GetName(value) == label
        || (value.Header() && winrt::unbox_value<winrt::hstring>(value.Header()) == label))) return value;
    for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(parent); ++i)
        if (auto found = Field<T>(Media::VisualTreeHelper::GetChild(parent, i), label)) return found;
    return nullptr;
}
Button Action(DependencyObject const& parent, winrt::hstring const& label) {
    if (auto button = parent.try_as<Button>(); button != nullptr) {
        if (Automation::AutomationProperties::GetName(button) == label) return button;
        auto value = button.Content().try_as<winrt::Windows::Foundation::IPropertyValue>();
        if (value != nullptr && value.Type() == winrt::Windows::Foundation::PropertyType::String)
            if (value.GetString() == label) return button;
    }
    for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(parent); ++i)
        if (auto found = Action(Media::VisualTreeHelper::GetChild(parent, i), label)) return found;
    return nullptr;
}
BreadcrumbBarItem Crumb(DependencyObject const& parent, winrt::hstring const& title) {
    if (auto item = parent.try_as<BreadcrumbBarItem>(); item &&
        winrt::unbox_value_or<winrt::hstring>(item.Content(), {}) == title) return item;
    for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(parent); ++i)
        if (auto item = Crumb(Media::VisualTreeHelper::GetChild(parent, i), title)) return item;
    return nullptr;
}
void InvokeCrumb(BreadcrumbBarItem const& item) {
    auto peer = Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(item);
    peer.GetPattern(Automation::Peers::PatternInterface::Invoke).as<Automation::Provider::IInvokeProvider>().Invoke();
}
CheckBox Effort(DependencyObject const& parent, winrt::hstring const& label) {
    if (auto choices = First<VariableSizedWrapGrid>(parent))
        for (auto const& child : choices.Children())
            if (auto check = child.try_as<CheckBox>(); check && winrt::unbox_value<winrt::hstring>(check.Content()) == label)
                return check;
    return nullptr;
}
void InvokeAction(Button const& button) {
    auto peer = Automation::Peers::FrameworkElementAutomationPeer::CreatePeerForElement(button);
    peer.GetPattern(Automation::Peers::PatternInterface::Invoke).as<Automation::Provider::IInvokeProvider>().Invoke();
}
struct ModelSettingsPage {
    Window window;
    Grid root;
    std::shared_ptr<winrt::Folia::SettingsView> view;
    FrameworkElement page{nullptr};
    std::optional<winrt::Folia::AppSettings> applied;
    ModelSettingsPage(winrt::Folia::SettingsView::Page kind, winrt::Folia::AppSettings initial = {}) {
        ContentControl host;
        view = std::make_shared<winrt::Folia::SettingsView>(host, initial,
            std::make_shared<winrt::Folia::ThemeCatalog>(), std::make_shared<winrt::Folia::LatexCommandCatalog>(),
            folia::Theme::Light, nullptr, [this](auto const& settings) -> std::optional<winrt::hstring> {
                applied = settings; return {};
            });
        window.Content(root);
        root.RequestedTheme(ElementTheme::Light);
        root.Background(Media::SolidColorBrush({255, 247, 248, 250}));
        root.Children().Append(host);
        Resize(1024, 740);
        window.Activate();
        Pump([&] { return root.IsLoaded() && root.ActualWidth() > 100; });
        view->Navigate(kind);
        root.UpdateLayout();
        page = view->PageContent().as<FrameworkElement>();
    }
    void Resize(int width, int height) {
        HWND handle{};
        winrt::check_hresult(window.as<::IWindowNative>()->get_WindowHandle(&handle));
        auto scale = double(GetDpiForWindow(handle)) / 96.;
        window.AppWindow().Resize({static_cast<int>(width * scale), static_cast<int>(height * scale)});
    }
    ~ModelSettingsPage() { view->Detach(); window.Close(); }
};

bool SelectChoice(ComboBox const& box, winrt::hstring const& label) {
    for (unsigned i = 0; i < box.Items().Size(); ++i) {
        if (winrt::unbox_value<winrt::hstring>(box.Items().GetAt(i)) != label) continue;
        box.SelectedIndex(i);
        return true;
    }
    return false;
}

void OpenModelForm(ModelSettingsPage& fixture, winrt::hstring const& provider) {
    InvokeAction(Action(fixture.page, provider));
    Pump([&] { return Action(fixture.page, winrt::Folia::Localize(L"ChatAddModel")) != nullptr; });
    InvokeAction(Action(fixture.page, winrt::Folia::Localize(L"ChatAddModel")));
    Pump([&] { return Action(fixture.page, winrt::Folia::Localize(L"AIFetchModels")) != nullptr; });
}

void RunModelRequest(Button const& button, completion_tests::Server const& server, int requestCount = 1) {
    InvokeAction(button);
    Pump([&] { return server.receivedRequests.load() == requestCount && button.IsEnabled(); });
}

void SaveSettingsImage(Grid const& root, std::string_view name) {
    auto settled = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
    Pump([&] { return std::chrono::steady_clock::now() >= settled; });
    root.UpdateLayout();
    Media::Imaging::RenderTargetBitmap image;
    Await(image.RenderAsync(root));
    auto pixels = Await(image.GetPixelsAsync());
    auto directory = app_tests::RepositoryRoot()
        / "build/tests/settings-styles";
    visual_tests::SavePng(directory / name, image.PixelWidth(), image.PixelHeight(), pixels);
}

suite settings_style_tests = [] {
    "settings breadcrumb labels stay anchored when the current page becomes an ancestor"_test = [] {
        using namespace winrt::Folia;
        ModelSettingsPage fixture(SettingsView::Page::Providers);
        auto const settingsRoot = fixture.root.Children().GetAt(0).as<ContentControl>().Content().as<Grid>();
        auto const header = settingsRoot.Children().GetAt(0);
        auto visibleLabel = [&](auto&& self, DependencyObject const& root, winrt::hstring const& title) -> TextBlock {
            if (auto element = root.try_as<UIElement>(); element && element.Visibility() == Visibility::Collapsed) return nullptr;
            if (auto label = root.try_as<TextBlock>(); label && label.Text() == title) return label;
            for (int i = 0; i < Media::VisualTreeHelper::GetChildrenCount(root); ++i)
                if (auto label = self(self, Media::VisualTreeHelper::GetChild(root, i), title)) return label;
            return nullptr;
        };
        auto position = [&](winrt::hstring const& title) {
            fixture.root.UpdateLayout();
            auto label = visibleLabel(visibleLabel, header, title);
            expect(fatal(label != nullptr)) << winrt::to_string(title);
            return label.TransformToVisual(fixture.root).TransformPoint({0, 0});
        };
        auto samePosition = [](auto before, auto after) {
            expect(std::abs(after.X - before.X) < 0.5f && std::abs(after.Y - before.Y) < 0.5f)
                << "breadcrumb text moved from" << before.X << before.Y << "to" << after.X << after.Y;
        };
        auto category = Localize(L"ChatProviders");
        auto provider = Localize(L"ChatAddProvider");
        auto model = Localize(L"ChatAddModel");
        auto const categoryStart = position(category);
        InvokeAction(Action(fixture.page, provider));
        Pump([&] { return Action(fixture.page, model) != nullptr; });
        samePosition(categoryStart, position(category));
        auto const providerStart = position(provider);
        InvokeAction(Action(fixture.page, model));
        Pump([&] { return Field<TextBox>(fixture.page, Localize(L"ChatModelName")) != nullptr; });
        samePosition(categoryStart, position(category));
        samePosition(providerStart, position(provider));
        auto back = Action(header, Localize(L"SettingsBack"));
        expect(fatal(back != nullptr));
        InvokeAction(back);
        Pump([&] { return Action(fixture.page, model) != nullptr; });
        samePosition(providerStart, position(provider));
        InvokeCrumb(Crumb(header, category));
        Pump([&] { return Action(fixture.page, provider) != nullptr; });
        samePosition(categoryStart, position(category));
        InvokeCrumb(Crumb(header, Localize(L"Settings")));
        Pump([&] { return header.Visibility() == Visibility::Collapsed; });
    };

    "recent LaTeX command usage resets from a visible button"_test = [] {
        using namespace winrt::Folia;
        ModelSettingsPage fixture(SettingsView::Page::Latex);
        auto reset = Action(fixture.page, Localize(L"ResetLatexUsage"));
        expect(fatal(reset && Action(fixture.page, Localize(L"AddCommand"))));
        expect(reset.Flyout() == nullptr);
        InvokeAction(reset);
        Pump([&] { return Description(fixture.page, Localize(L"LatexUsageReset")) != nullptr; });
    };

    "document media settings select a Mermaid theme independently of Folia"_test = [] {
        Window window;
        Grid root;
        window.Content(root);
        std::optional<winrt::Folia::AppSettings> applied;
        ContentControl pageHost;
        auto view = std::make_shared<winrt::Folia::SettingsView>(pageHost, winrt::Folia::AppSettings{},
            std::make_shared<winrt::Folia::ThemeCatalog>(), std::make_shared<winrt::Folia::LatexCommandCatalog>(),
            folia::Theme::Light, nullptr, [&](auto const& settings) -> std::optional<winrt::hstring> {
                applied = settings;
                return {};
            });
        struct Cleanup { Window window; std::shared_ptr<winrt::Folia::SettingsView> view;
            ~Cleanup() { view->Detach(); window.Close(); } } cleanup{window, view};
        root.Children().Append(pageHost);
        window.Activate();
        Pump([&] { return root.IsLoaded(); });
        view->Navigate(winrt::Folia::SettingsView::Page::General);
        root.UpdateLayout();
        auto page = view->PageContent().as<FrameworkElement>();
        expect(First<Expander>(page) == nullptr);
        expect(Description(page, winrt::Folia::Localize(L"WindowAppearance")) != nullptr);
        expect(Description(page, winrt::Folia::Localize(L"DocumentMedia")) != nullptr);
        auto width = Field<ComboBox>(page, winrt::Folia::Localize(L"ImageMaximumWidth"));
        auto theme = Field<ComboBox>(page, winrt::Folia::Localize(L"MermaidTheme"));
        expect(fatal(width && theme));
        expect(winrt::unbox_value<winrt::hstring>(width.SelectedItem()) == L"100%");
        expect(theme.SelectedIndex() == 0_i);
        for (std::uint32_t i = 0; i < theme.Items().Size(); ++i)
            if (winrt::unbox_value<winrt::hstring>(theme.Items().GetAt(i)) == L"forest")
                theme.SelectedIndex(static_cast<int>(i));
        Pump([&] { return applied && applied->media.mermaidTheme == "forest"; });
        width.SelectedIndex(1);
        Pump([&] { return applied && applied->media.imageMaxWidthPercent == 50; });
        expect(applied->media.mermaidTheme == "forest" && applied->themeId == "system");
        theme.SelectedIndex(0);
        Pump([&] { return applied && applied->media.mermaidTheme.empty(); });
        expect(applied->media.imageMaxWidthPercent == 50);
        auto opening = Field<ToggleSwitch>(page, winrt::Folia::Localize(L"OpenFilesInNewWindow"));
        expect(fatal(opening != nullptr));
        expect(!opening.IsOn());
        opening.IsOn(true);
        Pump([&] { return applied->openFilesInNewWindow; });
        expect(applied->media.imageMaxWidthPercent == 50);
    };

    "completion saves the chosen model and independent input prediction budgets"_test = [] {
        using namespace winrt::Folia;
        models::ModelProfile draft{{}, "Responses settings fixture", "https://fixture.invalid/v1"};
        draft.models.push_back({{}, "Named Responses model", {}, "fixture", "none", false, {"none", "high"}});
        auto provider = models::SaveProfile(std::move(draft), std::nullopt);
        auto const& model = provider.models.front();
        auto cleanup = wil::scope_exit([&] { models::DeleteProfile(provider.id); });
        AppSettings initial;
        initial.completionModelId = model.id;
        initial.completion.enabled = true;
        initial.completion.contextKB = 10;
        ModelSettingsPage fixture(SettingsView::Page::Completion, initial);
        auto choices = Field<ComboBox>(fixture.page, Localize(L"AIModel"));
        auto reasoning = Field<ComboBox>(fixture.page, Localize(L"AIReasoning"));
        auto cache = Field<ToggleSwitch>(fixture.page, Localize(L"AIExplicitCache"));
        auto context = Field<ComboBox>(fixture.page, Localize(L"AIContextKB"));
        auto output = Field<ComboBox>(fixture.page, Localize(L"AICompletionLength"));
        auto eagerness = Field<ComboBox>(fixture.page, Localize(L"AIEagerness"));
        auto openTabs = Field<ToggleSwitch>(fixture.page, Localize(L"AICompletionOpenTabs"));
        auto sizeLimit = Field<ComboBox>(fixture.page, Localize(L"AICompletionReferenceLimit"));
        if (!expect(choices && reasoning && cache && context && output && eagerness && openTabs && sizeLimit)) return;
        auto budgetValue = [](ComboBox const& combo) {
            return winrt::unbox_value<std::uint32_t>(combo.SelectedItem().as<ComboBoxItem>().Tag());
        };
        expect(!context.IsEditable() && !output.IsEditable() && !sizeLimit.IsEditable());
        expect(budgetValue(context) == 10_u);
        expect(budgetValue(output) == 512_u);
        expect(output.Items().Size() == 4_u && output.SelectedIndex() == 3);
        expect(bool(winrt::unbox_value<winrt::hstring>(output.SelectedItem().as<ComboBoxItem>().Content()) ==
            LocalizeFormat(L"AICompletionCharacterOption", {L"512"})));
        expect(budgetValue(sizeLimit) == 10'000_u && !sizeLimit.IsEnabled());
        expect(winrt::unbox_value<winrt::hstring>(choices.SelectedItem()) == L"Named Responses model");
        expect(Field<PasswordBox>(fixture.page, Localize(L"AIKey")) == nullptr);
        expect(!reasoning.IsEditable());
        expect(reasoning.SelectedIndex() == -1);
        expect(reasoning.PlaceholderText() == L"none");
        expect(reasoning.Items().Size() == 2_u);
        auto modelCard = choices.Parent().as<Grid>();
        auto reasoningCard = reasoning.Parent().as<Grid>();
        auto modelRight = choices.TransformToVisual(fixture.root).TransformPoint(
            {static_cast<float>(choices.ActualWidth()), 0}).X;
        auto reasoningRight = reasoning.TransformToVisual(fixture.root).TransformPoint(
            {static_cast<float>(reasoning.ActualWidth()), 0}).X;
        expect(modelCard != reasoningCard && std::abs(modelRight - reasoningRight) < 1.0f);
        SaveSettingsImage(fixture.root, "completion.png");
        expect(reasoning.Focus(FocusState::Programmatic));
        reasoning.SelectedIndex(1);
        expect(context.Focus(FocusState::Programmatic));
        Pump([&] { return Input::FocusManager::GetFocusedElement(context.XamlRoot()) == context; });
        expect(winrt::unbox_value<winrt::hstring>(reasoning.SelectedItem()) == L"high");
        expect(cache.Visibility() == Visibility::Visible);
        context.SelectedIndex(context.SelectedIndex() + 1);
        output.SelectedIndex(1);
        openTabs.IsOn(true);
        Pump([&] { return sizeLimit.IsEnabled(); });
        expect(sizeLimit.IsEnabled());
        sizeLimit.SelectedIndex(sizeLimit.SelectedIndex() + 1);
        expect(SelectChoice(eagerness, Localize(L"AIEagernessProactive")));
        cache.IsOn(true);
        InvokeAction(Action(fixture.page, Localize(L"Save")));
        Pump([&] { return fixture.applied.has_value(); });
        expect(fixture.applied->completionModelId == model.id);
        expect(fixture.applied->completion.contextKB == 16_u);
        expect(fixture.applied->completion.suggestionCharacters == 128_u);
        expect(fixture.applied->completion.openTabContext);
        expect(fixture.applied->completion.referenceDocumentCharacters == 25'000_u);
        expect(fixture.applied->completion.eagerness == folia::completion::Eagerness::Proactive);
        expect(fixture.applied->completion.explicitPromptCache);
        expect(fixture.applied->completion.reasoningEffort == "high");
        fixture.view->Navigate(SettingsView::Page::Home);
        fixture.view->Navigate(SettingsView::Page::Completion);
        fixture.root.UpdateLayout();
        auto reopened = fixture.view->PageContent();
        expect(budgetValue(Field<ComboBox>(reopened, Localize(L"AIContextKB"))) == 16_u);
        expect(budgetValue(Field<ComboBox>(reopened, Localize(L"AICompletionLength"))) == 128_u);
        auto reopenedLimit = Field<ComboBox>(reopened, Localize(L"AICompletionReferenceLimit"));
        expect(reopenedLimit.IsEnabled() && budgetValue(reopenedLimit) == 25'000_u);
        expect(winrt::unbox_value<winrt::hstring>(Field<ComboBox>(reopened, Localize(L"AIReasoning")).SelectedItem()) == L"high");
        expect(Field<ComboBox>(reopened, Localize(L"AIEagerness")).SelectedIndex()
            == static_cast<int>(folia::completion::Eagerness::Proactive));
        expect(Field<ToggleSwitch>(reopened, Localize(L"AIExplicitCache")).IsOn());
    };

    "explicit completion cache follows the selected route and requires a new opt-in"_test = [] {
        using namespace winrt::Folia;
        auto saveModel = [](char const* name, char const* endpoint, models::ApiProtocol protocol,
                            char const* providerType, char const* upstream) {
            models::ModelProfile provider{{}, name, endpoint, protocol};
            provider.providerType = providerType;
            provider.models.push_back({{}, name, {}, upstream});
            return models::SaveProfile(std::move(provider), std::nullopt);
        };
        auto responses = saveModel("Cache Responses fixture", "https://response.fixture.invalid/v1",
            models::ApiProtocol::Responses, "custom", "fixture");
        auto cleanupResponses = wil::scope_exit([&] { models::DeleteProfile(responses.id); });
        auto openAI = saveModel("Cache OpenAI fixture", "https://openai.fixture.invalid/v1",
            models::ApiProtocol::ChatCompletions, "openai", "gpt-5.6-fixture");
        auto cleanupOpenAI = wil::scope_exit([&] { models::DeleteProfile(openAI.id); });
        auto customChat = saveModel("Cache Custom Chat fixture", "https://chat.fixture.invalid/v1",
            models::ApiProtocol::ChatCompletions, "custom", "fixture");
        auto cleanupChat = wil::scope_exit([&] { models::DeleteProfile(customChat.id); });
        AppSettings initial;
        initial.completionModelId = responses.models.front().id;
        ModelSettingsPage fixture(SettingsView::Page::Completion, initial);
        auto model = Field<ComboBox>(fixture.page, Localize(L"AIModel"));
        auto cache = Field<ToggleSwitch>(fixture.page, Localize(L"AIExplicitCache"));
        if (!expect(model && cache)) return;
        expect(cache.Visibility() == Visibility::Visible && !cache.IsOn());
        cache.IsOn(true);
        expect(fatal(SelectChoice(model, L"Cache OpenAI fixture")));
        expect(cache.Visibility() == Visibility::Visible && !cache.IsOn());
        cache.IsOn(true);
        expect(fatal(SelectChoice(model, L"Cache Custom Chat fixture")));
        expect(cache.Visibility() == Visibility::Collapsed);
        InvokeAction(Action(fixture.page, Localize(L"Save")));
        Pump([&] { return fixture.applied.has_value(); });
        expect(fixture.applied->completionModelId == customChat.models.front().id);
        expect(!fixture.applied->completion.explicitPromptCache);
    };

    "saving a model survives leaving settings without saving the provider again"_test = [] {
        using namespace winrt::Folia;
        auto provider = models::SaveProfile({{}, "Model settings fixture", "https://fixture.invalid/v1"}, std::nullopt);
        auto cleanup = wil::scope_exit([&] { models::DeleteProfile(provider.id); });
        ModelSettingsPage fixture(SettingsView::Page::Providers);
        auto card = Action(fixture.page, L"Model settings fixture");
        if (!expect(card != nullptr)) return;
        expect(Description(card, L"fixture.invalid") != nullptr);
        expect(Description(card, L"MS") != nullptr);
        expect(Field<TextBox>(fixture.page, Localize(L"AIBaseUrl")) == nullptr);
        InvokeAction(card);
        Pump([&] { return Action(fixture.page, Localize(L"ChatAddModel")) != nullptr; });
        auto back = Crumb(fixture.root, Localize(L"ChatProviders"));
        auto providerName = Field<TextBox>(fixture.page, Localize(L"ChatProviderName"));
        auto providerProtocol = Field<ComboBox>(fixture.page, Localize(L"AIProtocol"));
        if (!expect(back && providerName && providerProtocol)) return;
        auto connection = providerName.Parent().as<Grid>().Parent().as<StackPanel>();
        auto protocolCard = providerProtocol.Parent().as<Grid>().Parent().as<Border>();
        expect(protocolCard.Parent() == connection);
        fixture.root.UpdateLayout();
        Pump([&] { return connection.ActualWidth() > 600; });
        expect(Grid::GetColumn(providerProtocol) == 2_i && Grid::GetRow(providerProtocol) == 0_i);
        auto base = Field<TextBox>(fixture.page, Localize(L"AIBaseUrl"));
        if (!expect(base != nullptr)) return;
        auto key = Field<PasswordBox>(fixture.page, Localize(L"AIKey"));
        expect(key && key.Parent().try_as<StackPanel>() && base.Parent().as<Grid>().Parent() == key.Parent());
        expect(std::abs(base.ActualWidth() - connection.ActualWidth()) < 1.) << "endpoint fills the plain form";
        auto fullUrl = Field<ToggleSwitch>(fixture.page, Localize(L"ChatUseFullUrl"));
        auto catalogUrl = Field<TextBox>(fixture.page, Localize(L"ChatCatalogUrl"));
        if (!expect(fullUrl && catalogUrl)) return;
        auto connectionFields = connection.Children();
        expect(connectionFields.GetAt(connectionFields.Size() - 2) == base.Parent());
        expect(connectionFields.GetAt(connectionFields.Size() - 1) == catalogUrl);
        expect(catalogUrl.Visibility() == Visibility::Visible && !catalogUrl.IsEnabled());
        expect(Description(fixture.page, Localize(L"ChatConnectionOptions")) != nullptr);
        expect(First<Expander>(fixture.page) == nullptr);
        fullUrl.IsOn(true);
        Pump([&] { return catalogUrl.IsEnabled(); });
        catalogUrl.Text(L"https://fixture.invalid/catalog");
        fullUrl.IsOn(false);
        Pump([&] { return !catalogUrl.IsEnabled(); });
        expect(catalogUrl.Visibility() == Visibility::Visible && catalogUrl.Text() == L"https://fixture.invalid/catalog");
        fixture.Resize(510, 740);
        Pump([&] { return connection.ActualWidth() < 490; });
        expect(Grid::GetColumn(providerProtocol) == 2_i && Grid::GetRow(providerProtocol) == 0_i);
        expect(std::abs(protocolCard.ActualWidth() - connection.ActualWidth()) < 1.);
        fixture.Resize(1024, 740);
        Pump([&] { return connection.ActualWidth() > 600; });
        InvokeAction(Action(fixture.page, Localize(L"ChatAddModel")));
        Pump([&] { return Field<TextBox>(fixture.page, Localize(L"ChatModelName")) != nullptr; });
        auto name = Field<TextBox>(fixture.page, Localize(L"ChatModelName"));
        auto upstream = Field<TextBox>(fixture.page, Localize(L"ChatUpstreamModel"));
        auto level = Field<ComboBox>(fixture.page, Localize(L"ChatDefaultEffort"));
        auto none = Effort(fixture.page, L"none");
        auto high = Effort(fixture.page, L"high");
        if (!expect(name && upstream && none && high && level)) return;
        expect(Field<TextBox>(fixture.page, Localize(L"AIBaseUrl")) == nullptr);
        expect(Crumb(fixture.root, L"Model settings fixture") != nullptr);
        name.Text(L"Manual model");
        upstream.Text(L"custom-model");
        expect(!none.IsChecked().GetBoolean() && !high.IsChecked().GetBoolean());
        expect(!level.IsEnabled());
        none.IsChecked(true);
        Pump([&] { return level.Items().Size() == 1 && level.IsEnabled(); });
        high.IsChecked(true);
        Pump([&] { return level.Items().Size() == 2; });
        expect(level.SelectedIndex() == -1);
        expect(std::wstring_view(level.PlaceholderText()).compare(Localize(L"AIReasoningDefault")) == 0);
        level.SelectedIndex(0);
        SaveSettingsImage(fixture.root, "provider-model.png");
        InvokeAction(Action(fixture.page, Localize(L"ChatSaveModel")));
        Pump([&] { return Description(fixture.page, L"custom-model · none, high") != nullptr; });
        fixture.view->Navigate(SettingsView::Page::General);
        fixture.view->Navigate(SettingsView::Page::Providers);
        fixture.root.UpdateLayout();
        fixture.page = fixture.view->PageContent().as<FrameworkElement>();
        auto configured = models::AvailableModels();
        auto found = std::ranges::find_if(configured, [&](auto const& choice) { return choice.provider.id == provider.id; });
        if (!expect(found != configured.end())) return;
        expect(found->model.upstream == "custom-model");
        expect(found->model.effort == "none");
        expect(found->model.ResolveEffort("high") == "high");
        expect(found->model.ResolveEffort("unsupported") == "none");
        Pump([&] { return Action(fixture.page, L"Model settings fixture") != nullptr; });
        auto reopened = Action(fixture.page, L"Model settings fixture");
        SaveSettingsImage(fixture.root, "provider-list.png");
        InvokeAction(reopened);
        Pump([&] { return Action(fixture.page, L"Manual model") != nullptr; });
        fixture.root.UpdateLayout();
        SaveSettingsImage(fixture.root, "provider-detail.png");
        auto toggle = Field<ToggleSwitch>(fixture.page, LocalizeFormat(L"ChatToggleModel", {L"Manual model"}));
        if (!expect(toggle && toggle.IsOn())) return;
        auto modelLink = Action(fixture.page, L"Manual model");
        expect(modelLink && modelLink.Parent() == toggle.Parent());
        if (!modelLink) return;
        auto modelRow = modelLink.Parent().as<Grid>();
        expect(Grid::GetColumnSpan(modelLink) == 4_i);
        expect(modelRow.Children().GetAt(modelRow.Children().Size() - 1) == toggle);
        expect(modelLink.IsTabStop() && toggle.IsTabStop());
        InvokeAction(modelLink);
        Pump([&] { return Field<TextBox>(fixture.page, Localize(L"ChatModelName")) != nullptr; });
        InvokeAction(Action(fixture.page, Localize(L"Cancel")));
        Pump([&] { return Action(fixture.page, L"Manual model") != nullptr; });
        toggle = Field<ToggleSwitch>(fixture.page, LocalizeFormat(L"ChatToggleModel", {L"Manual model"}));
        if (!expect(toggle && toggle.IsOn())) return;
        toggle.IsOn(false);
        InvokeCrumb(Crumb(fixture.root, Localize(L"ChatProviders")));
        Pump([&] { return Action(fixture.page, L"Model settings fixture") != nullptr; });
        expect(throws([&] { (void)models::Resolve(found->model.id); }));
        auto saved = records::Read(records::Path(AssetPath(L"ai-models") / L"providers", provider.id, L".json"));
        auto const& diskModel = saved.at("models").at(0);
        expect(diskModel.at("id").get<std::string>() == found->model.id);
        expect(diskModel.at("upstream").get<std::string>() == "custom-model");
        expect(!diskModel.at("enabled").get<bool>());
        auto allProviders = models::Profiles();
        auto stored = std::ranges::find(allProviders, provider.id, &models::ModelProfile::id);
        if (expect(stored != allProviders.end()) && expect(stored->models.size() == 1_u)) {
            expect(!stored->models.front().enabled);
            expect(stored->models.front().effort == "none");
        }
    };

    "model settings fill only metadata from the upstream model explicitly chosen by the user"_test = [] {
        using namespace winrt::Folia;
        const auto body = R"({"data":[
            {"id":"fixture-one","display_name":"First fixture","max_input_tokens":100000,"max_tokens":4096,
             "capabilities":{"image_input":{"supported":true},"server_tools":{"web_search":{"supported":true}},
             "effort":{"supported":true,"low":{"supported":true},"high":{"supported":true}}}},
            {"id":"fixture-two"}],"has_more":false})";
        completion_tests::Server server(body, 200, false, "application/json", {}, 512, {body});
        models::ModelProfile profile{{}, "Discovery settings fixture", server.baseUrl + "/custom/generate",
            folia::ai::ApiProtocol::AnthropicMessages};
        profile.fullUrl = true;
        profile.catalogUrl = server.baseUrl + "/custom/catalog";
        profile.allowWebSearch = true;
        auto provider = models::SaveProfile(std::move(profile), std::nullopt);
        auto cleanup = wil::scope_exit([&] { models::DeleteProfile(provider.id); });
        ModelSettingsPage fixture(SettingsView::Page::Providers);
        auto card = Action(fixture.page, L"Discovery settings fixture");
        if (!expect(card != nullptr)) return;
        InvokeAction(card);
        Pump([&] { return Action(fixture.page, Localize(L"ChatTestConnection")) != nullptr; });
        auto catalogUrl = Field<TextBox>(fixture.page, Localize(L"ChatCatalogUrl"));
        expect(catalogUrl && catalogUrl.IsEnabled() && catalogUrl.Visibility() == Visibility::Visible);
        SaveSettingsImage(fixture.root, "provider-advanced.png");
        auto test = Action(fixture.page, Localize(L"ChatTestConnection"));
        InvokeAction(test);
        Pump([&] { return server.receivedRequests.load() == 1 && test.IsEnabled(); });
        InvokeAction(Action(fixture.page, Localize(L"ChatAddModel")));
        Pump([&] { return Action(fixture.page, Localize(L"AIFetchModels")) != nullptr; });
        auto fetch = Action(fixture.page, Localize(L"AIFetchModels"));
        auto upstream = Field<TextBox>(fixture.page, Localize(L"ChatUpstreamModel"));
        auto name = Field<TextBox>(fixture.page, Localize(L"ChatModelName"));
        auto context = Field<TextBox>(fixture.page, Localize(L"ChatModelContextLimit"));
        auto output = Field<TextBox>(fixture.page, Localize(L"ChatModelOutputLimit"));
        auto vision = Field<ToggleSwitch>(fixture.page, Localize(L"ChatModelVision"));
        auto search = Field<ToggleSwitch>(fixture.page, Localize(L"ChatModelWebSearch"));
        auto catalog = Field<ComboBox>(fixture.page, Localize(L"ChatChooseUpstream"));
        if (!expect(upstream && name && context && output && vision && search && catalog)) return;
        auto fields = name.Parent().try_as<StackPanel>();
        expect(fields && upstream.Parent() == fields && context.Parent() == fields && output.Parent() == fields);
        InvokeAction(fetch);
        Pump([&] { return catalog.Items().Size() == 2; });
        expect(server.requests.size() == 2_u);
        for (auto const& request : server.requests) expect(request.starts_with("GET /custom/catalog HTTP/1.1"));
        expect(upstream.Text().empty());
        catalog.SelectedIndex(0);
        Pump([&] { return upstream.Text() == L"fixture-one"; });
        expect(name.Text() == L"First fixture");
        expect(context.Text() == L"100000");
        expect(output.Text() == L"4096");
        expect(vision.IsOn());
        expect(search.IsOn());
        expect(Effort(fixture.page, L"high").IsChecked().GetBoolean());
        expect(!Effort(fixture.page, L"max").IsChecked().GetBoolean());
        catalog.SelectedIndex(1);
        Pump([&] { return upstream.Text() == L"fixture-two"; });
        expect(name.Text().empty() && context.Text().empty() && output.Text().empty());
        expect(!vision.IsOn());
        expect(!search.IsOn());
        expect(!Effort(fixture.page, L"high").IsChecked().GetBoolean());
        auto defaultEffort = Field<ComboBox>(fixture.page, Localize(L"ChatDefaultEffort"));
        expect(fatal(defaultEffort != nullptr));
        expect(!defaultEffort.IsEnabled() && defaultEffort.Items().Size() == 0_u);
        catalog.SelectedIndex(0);
        InvokeAction(Action(fixture.page, Localize(L"ChatSaveModel")));
        Pump([&] { return Action(fixture.page, L"First fixture") != nullptr; });
        expect(Action(fixture.page, L"fixture-two") == nullptr);
        InvokeAction(Action(fixture.page, Localize(L"ChatSaveProvider")));
        Pump([&] { return Action(fixture.page, L"Discovery settings fixture") != nullptr; });
        auto providers = models::Profiles();
        auto saved = std::ranges::find(providers, provider.id, &models::ModelProfile::id);
        if (!expect(saved != providers.end()) || !expect(saved->models.size() == 1_u)) return;
        expect(saved->models.front().upstream == "fixture-one");
        expect(saved->models.front().efforts.size() == 2_u);
        expect(saved->models.front().maxInputTokens.value_or(0) == 100000_u);
        expect(saved->models.front().vision);
        expect(saved->models.front().webSearch);
        expect(saved->fullUrl && saved->allowWebSearch);
    };

    "provider catalog refresh preserves the chosen and manually edited model IDs"_test = [] {
        using namespace winrt::Folia;
        completion_tests::Server server(R"({"data":[{"id":"chosen","display_name":"Discovered model"}]})",
            200, false, "application/json", {}, 512, {R"({"data":[{"id":"other"}]})", R"({"data":[{"id":"manual-id"}]})"});
        auto provider = models::SaveProfile({{}, "Catalog refresh fixture", server.baseUrl,
            models::ApiProtocol::AnthropicMessages}, std::nullopt);
        auto cleanup = wil::scope_exit([&] { models::DeleteProfile(provider.id); });
        ModelSettingsPage fixture(SettingsView::Page::Providers);
        OpenModelForm(fixture, L"Catalog refresh fixture");
        auto fetch = Action(fixture.page, Localize(L"AIFetchModels"));
        auto catalog = Field<ComboBox>(fixture.page, Localize(L"ChatChooseUpstream"));
        auto upstream = Field<TextBox>(fixture.page, Localize(L"ChatUpstreamModel"));
        auto name = Field<TextBox>(fixture.page, Localize(L"ChatModelName"));
        if (!expect(fetch && catalog && upstream && name)) return;
        expect(!catalog.IsEnabled());
        RunModelRequest(fetch, server);
        expect(catalog.IsEnabled() && catalog.Items().Size() == 1_u && catalog.SelectedIndex() == -1);
        catalog.SelectedIndex(0);
        expect(upstream.Text() == L"chosen" && name.Text() == L"Discovered model");
        RunModelRequest(fetch, server, 2);
        expect(catalog.SelectedIndex() == -1 && upstream.Text() == L"chosen" && name.Text() == L"Discovered model");
        upstream.Text(L"manual-id");
        name.Text(L"Hand-edited name");
        RunModelRequest(fetch, server, 3);
        expect(catalog.SelectedIndex() == -1 && upstream.Text() == L"manual-id" && name.Text() == L"Hand-edited name");
        InvokeAction(Action(fixture.page, Localize(L"ChatSaveModel")));
        Pump([&] { return Action(fixture.page, L"Hand-edited name") != nullptr; });
        auto providers = models::Profiles();
        auto saved = std::ranges::find(providers, provider.id, &models::ModelProfile::id);
        if (!expect(saved != providers.end() && saved->models.size() == 1_u)) return;
        expect(saved->models.front().upstream == "manual-id");
    };

    "empty or failed model catalogs do not invent selectable models"_test = [] {
        using namespace winrt::Folia;
        for (auto status : {200, 503}) {
            completion_tests::Server server(R"({"data":[]})", status, false, "application/json", {}, 512,
                {R"({"data":[{"id":"available"}]})", R"({"data":[]})"}, {200, 200});
            auto provider = models::SaveProfile({{}, "Empty catalog fixture", server.baseUrl}, std::nullopt);
            auto cleanup = wil::scope_exit([&] { models::DeleteProfile(provider.id); });
            ModelSettingsPage fixture(SettingsView::Page::Providers);
            OpenModelForm(fixture, L"Empty catalog fixture");
            auto fetch = Action(fixture.page, Localize(L"AIFetchModels"));
            auto catalog = Field<ComboBox>(fixture.page, Localize(L"ChatChooseUpstream"));
            auto upstream = Field<TextBox>(fixture.page, Localize(L"ChatUpstreamModel"));
            if (!expect(fetch && catalog && upstream)) return;
            RunModelRequest(fetch, server);
            expect(catalog.Items().Size() == 0_u && !catalog.IsEnabled() && upstream.Text().empty());
            RunModelRequest(fetch, server, 2);
            expect(catalog.Items().Size() == 1_u && catalog.IsEnabled() && upstream.Text().empty());
            catalog.SelectedIndex(0);
            expect(upstream.Text() == L"available");
            RunModelRequest(fetch, server, 3);
            expect(catalog.Items().Size() == 0_u && !catalog.IsEnabled());
            expect(Description(fixture.page, Localize(L"AINoModels")) != nullptr);
            expect(upstream.Text() == L"available");
        }
    };

    "leaving the provider model page cancels pending catalog discovery"_test = [] {
        using namespace winrt::Folia;
        completion_tests::Server server({}, 200, true, "application/json");
        auto provider = models::SaveProfile({{}, "Cancel catalog fixture", server.baseUrl}, std::nullopt);
        auto cleanup = wil::scope_exit([&] { models::DeleteProfile(provider.id); });
        ModelSettingsPage fixture(SettingsView::Page::Providers);
        OpenModelForm(fixture, L"Cancel catalog fixture");
        auto fetch = Action(fixture.page, Localize(L"AIFetchModels"));
        InvokeAction(fetch);
        Pump([&] { return server.received.load() && !fetch.IsEnabled(); });
        fixture.view->Navigate(SettingsView::Page::Home);
        Pump([&] { return server.client.load() == INVALID_SOCKET && fetch.IsEnabled(); });
        expect(Action(fixture.view->PageContent(), Localize(L"AIFetchModels")) == nullptr);
    };

    "provider connection selects its web format and models declare tool capabilities"_test = [] {
        using namespace winrt::Folia;
        ModelSettingsPage fixture(SettingsView::Page::Providers);
        InvokeAction(Action(fixture.page, Localize(L"ChatAddProvider")));
        Pump([&] { return Field<ComboBox>(fixture.page, Localize(L"AIProviderType")) != nullptr; });
        auto type = Field<ComboBox>(fixture.page, Localize(L"AIProviderType"));
        auto protocol = Field<ComboBox>(fixture.page, Localize(L"AIProtocol"));
        auto name = Field<TextBox>(fixture.page, Localize(L"ChatProviderName"));
        auto address = Field<TextBox>(fixture.page, Localize(L"AIBaseUrl"));
        if (!expect(type && protocol && name && address)) return;
        expect(SelectChoice(type, L"Anthropic"));
        expect(!protocol.IsEnabled() && protocol.Items().Size() == 1_u && name.Text() == L"Anthropic");
        expect(address.Text() == L"https://api.anthropic.com/v1");
        expect(SelectChoice(type, L"Google Gemini"));
        expect(!Field<ToggleSwitch>(fixture.page, Localize(L"ChatAllowPageRead")) && !protocol.IsEnabled());
        expect(SelectChoice(type, L"DeepSeek"));
        expect(Field<ToggleSwitch>(fixture.page, Localize(L"ChatAllowPageRead")) && protocol.IsEnabled() && protocol.Items().Size() == 3_u);
        expect(name.Text() == L"DeepSeek");
        name.Text(L"Proxy settings fixture");
        address.Text(L"https://gateway.example.test/v1");
        expect(SelectChoice(type, L"OpenAI"));
        expect(SelectChoice(type, L"DeepSeek"));
        expect(name.Text() == L"Proxy settings fixture" && address.Text() == L"https://gateway.example.test/v1");
        auto format = Field<ComboBox>(fixture.page, Localize(L"AISearchFormat"));
        if (!expect(format != nullptr)) return;
        expect(format.Items().Size() == 3_u);
        expect(SelectChoice(format, Localize(L"AISearchFormatDeepSeek")));
        Field<ToggleSwitch>(fixture.page, Localize(L"ChatProviderWebSearch")).IsOn(true);
        Field<ToggleSwitch>(fixture.page, Localize(L"ChatAllowPageRead")).IsOn(true);
        fixture.root.UpdateLayout();
        SaveSettingsImage(fixture.root, "preset-connection.png");
        InvokeAction(Action(fixture.page, Localize(L"ChatAddModel")));
        Pump([&] { return Field<ToggleSwitch>(fixture.page, Localize(L"ChatModelWebSearch")) != nullptr; });
        auto search = Field<ToggleSwitch>(fixture.page, Localize(L"ChatModelWebSearch"));
        auto pages = Field<ToggleSwitch>(fixture.page, Localize(L"ChatModelPageRead"));
        if (!expect(search && pages)) return;
        expect(!Field<ComboBox>(fixture.page, Localize(L"AISearchFormat")));
        search.IsOn(true);
        pages.IsOn(true);
        Field<TextBox>(fixture.page, Localize(L"ChatUpstreamModel")).Text(L"aliased-model");
        InvokeAction(Action(fixture.page, Localize(L"ChatSaveModel")));
        Pump([&] { return Action(fixture.page, L"aliased-model") != nullptr; });
        InvokeCrumb(Crumb(fixture.root, Localize(L"ChatProviders")));
        Pump([&] { return Action(fixture.page, L"Proxy settings fixture") != nullptr; });
        auto configured = models::Profiles();
        auto saved = std::ranges::find(configured, "Proxy settings fixture", &models::ModelProfile::name);
        if (!expect(saved != configured.end())) return;
        auto cleanup = wil::scope_exit([&] { models::DeleteProfile(saved->id); });
        expect(saved->providerType == "deepseek" && saved->protocol == models::ApiProtocol::Responses);
        expect(saved->models.size() == 1_u && models::ResolveHostedTools(saved->models.front(), *saved).search == folia::ai::WebSearchDialect::DeepSeek);
        expect(models::ResolveHostedTools(saved->models.front(), *saved).pages == folia::ai::PageAccess::DeepSeek);
    };

    "provider connection check cancels when the configured credentials change"_test = [] {
        using namespace winrt::Folia;
        for (bool clear : {false, true}) {
            completion_tests::Server server({}, 200, true, "application/json");
            auto provider = models::SaveProfile({{}, "Credential cancellation fixture", server.baseUrl}, std::nullopt);
            auto cleanup = wil::scope_exit([&] { models::DeleteProfile(provider.id); });
            ModelSettingsPage fixture(SettingsView::Page::Providers);
            InvokeAction(Action(fixture.page, L"Credential cancellation fixture"));
            Pump([&] { return Action(fixture.page, Localize(L"ChatTestConnection")) != nullptr; });
            auto key = Field<PasswordBox>(fixture.page, Localize(L"AIKey"));
            auto test = Action(fixture.page, Localize(L"ChatTestConnection"));
            key.Password(L"fixture-key");
            InvokeAction(test);
            Pump([&] { return server.received.load() && !test.IsEnabled(); });
            if (clear) InvokeAction(Action(fixture.page, Localize(L"ChatClearProviderKey")));
            else key.Password(L"changed-key");
            Pump([&] { return server.client.load() == INVALID_SOCKET && test.IsEnabled(); });
        }
    };

    "provider connection check retires the previous service request when its address changes"_test = [] {
        using namespace winrt::Folia;
        completion_tests::Server original({}, 200, true, "application/json");
        completion_tests::Server replacement(R"({"data":[]})", 200, false, "application/json");
        ModelSettingsPage fixture(SettingsView::Page::Providers);
        InvokeAction(Action(fixture.page, Localize(L"ChatAddProvider")));
        Pump([&] { return Action(fixture.page, Localize(L"ChatTestConnection")) != nullptr; });
        auto address = Field<TextBox>(fixture.page, Localize(L"AIBaseUrl"));
        auto test = Action(fixture.page, Localize(L"ChatTestConnection"));
        address.Text(winrt::to_hstring(original.baseUrl));
        InvokeAction(test);
        Pump([&] { return original.received.load() && !test.IsEnabled(); });
        address.Text(winrt::to_hstring(replacement.baseUrl));
        Pump([&] { return original.client.load() == INVALID_SOCKET && test.IsEnabled(); });
        RunModelRequest(test, replacement);
        expect(original.receivedRequests.load() == 1_i);
    };

    "settings pages share typography and render AI forms without enclosing borders"_test = [] {
        auto provider = winrt::Folia::models::SaveProfile(
            {{}, "Theme settings fixture", "https://fixture.invalid/v1"}, std::nullopt);
        auto removeProvider = wil::scope_exit([&] { winrt::Folia::models::DeleteProfile(provider.id); });
        Window window; Grid root; window.Content(root); window.Title(L"Folia settings style test");
        ContentControl pageHost;
        auto view = std::make_shared<winrt::Folia::SettingsView>(pageHost, winrt::Folia::AppSettings{},
            std::make_shared<winrt::Folia::ThemeCatalog>(), std::make_shared<winrt::Folia::LatexCommandCatalog>(),
            folia::Theme::Light, nullptr, [](auto const&) -> std::optional<winrt::hstring> { return {}; });
        struct Cleanup { Window window; std::shared_ptr<winrt::Folia::SettingsView> view;
            ~Cleanup() { view->Detach(); window.Close(); } } cleanup{window, view};
        root.Children().Append(pageHost); window.Activate();
        Pump([&] { return root.IsLoaded(); });
        using Page = winrt::Folia::SettingsView::Page;
        for (auto category : {Page::Home, Page::General, Page::Themes, Page::Shortcuts, Page::Latex, Page::Completion, Page::Providers, Page::Licenses, Page::About}) {
            view->Navigate(category); root.UpdateLayout();
            auto page = view->PageContent().as<FrameworkElement>();
            auto heading = First<TextBlock>(page); expect(heading != nullptr);
            if (heading) expect(heading.FontSize() == 24.0) << "page " << static_cast<int>(category);
        }
        for (auto theme : {ElementTheme::Light, ElementTheme::Dark}) {
            auto profile = winrt::Folia::LoadThemeProfile(theme == ElementTheme::Light ? folia::Theme::Light : folia::Theme::Dark).profile;
            auto const& colors = profile.colors;
            auto brush = [&](wchar_t const* key, folia::Color color) {
                winrt::Windows::UI::Color value{color.a, color.r, color.g, color.b};
                auto resources = root.Resources();
                if (resources.HasKey(winrt::box_value(key))) resources.Lookup(winrt::box_value(key)).as<Media::SolidColorBrush>().Color(value);
                else resources.Insert(winrt::box_value(key), Media::SolidColorBrush(value));
            };
            brush(L"FoliaShellForegroundBrush", colors.shell_fg); brush(L"FoliaShellMutedForegroundBrush", colors.shell_muted_fg);
            brush(L"FoliaShellAccentBrush", colors.shell_accent); brush(L"FoliaShellLayerBrush", colors.shell_layer_bg);
            brush(L"FoliaShellBorderBrush", colors.shell_border);
            root.Resources().Insert(winrt::box_value(L"FoliaUiFontFamily"), Media::FontFamily(winrt::to_hstring(profile.typography.ui.family)));
            root.Resources().Insert(winrt::box_value(L"FoliaUiFontSize"), winrt::box_value(double(profile.typography.ui.size)));
            root.Resources().Insert(winrt::box_value(L"FoliaMonoFontFamily"), Media::FontFamily(winrt::to_hstring(profile.typography.ui_monospace.family)));
            root.Background(Media::SolidColorBrush({colors.shell_bg.a, colors.shell_bg.r, colors.shell_bg.g, colors.shell_bg.b}));
            root.RequestedTheme(theme);
            Pump([&] { return root.ActualTheme() == theme; }); root.UpdateLayout();
            view->Navigate(Page::Providers);
            for (int width : {1120, 720}) {
                HWND handle{}; winrt::check_hresult(window.as<::IWindowNative>()->get_WindowHandle(&handle));
                auto scale = double(GetDpiForWindow(handle)) / 96.;
                window.AppWindow().Resize({static_cast<int>(width * scale), static_cast<int>(900 * scale)});
                Pump([&] { return std::abs(root.ActualWidth() - width) < 20.; }); root.UpdateLayout();
                auto scroll = view->PageContent().as<ScrollViewer>();
                auto panel = First<StackPanel>(scroll.Content().as<UIElement>());
                for (auto child : panel.Children()) expect(!child.try_as<Border>()) << "AI sections must not use a page-sized frame";
                auto description = Description(panel, winrt::Folia::Localize(L"ChatProvidersDescription"));
                expect(description != nullptr);
                if (description) {
                    auto expected = root.Resources().Lookup(winrt::box_value(L"FoliaShellMutedForegroundBrush")).as<Media::SolidColorBrush>();
                    expect(description.Foreground().as<Media::SolidColorBrush>().Color() == expected.Color()) << "description theme brush";
                }
                auto add = Action(panel, winrt::Folia::Localize(L"ChatAddProvider"));
                expect(add && add.HorizontalAlignment() == HorizontalAlignment::Right);
                if (add) {
                    auto label = Description(add, winrt::Folia::Localize(L"ChatAddProvider"));
                    auto icon = First<Shapes::Path>(add);
                    if (expect(label && icon))
                        expect(label.Foreground().as<Media::SolidColorBrush>().Color() ==
                            icon.Stroke().as<Media::SolidColorBrush>().Color());
                }
                expect(Action(panel, L"Theme settings fixture") != nullptr);
                expect(Field<TextBox>(panel, winrt::Folia::Localize(L"AIBaseUrl")) == nullptr);
                auto name = std::string(theme == ElementTheme::Light ? "light-" : "dark-") + std::to_string(width) + ".png";
                SaveSettingsImage(root, name);
            }
        }
    };
};
}
