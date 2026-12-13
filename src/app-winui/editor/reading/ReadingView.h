#pragma once

#include "editor/interaction/EditorAnimationController.h"
#include "workspace/WorkspaceEditorGroups.h"
#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Microsoft.UI.Xaml.Media.Animation.h>

namespace winrt::Folia
{
    struct ReadingDocument
    {
        folia::RenderModel model;
        std::wstring baseDirectory;
    };

    // A read-only presentation of one workspace view. Layout preparation
    // publishes compact geometry on the UI thread. The viewport, input and
    // rendering resources always stay in their original apartment.
    class ReadingView final : public std::enable_shared_from_this<ReadingView>
    {
    public:
        struct Callbacks
        {
            std::function<std::shared_ptr<const ReadingDocument>()> capture;
            std::function<std::string(folia::TextPosition)> linkAt;
            std::function<void(std::string)> openLink;
            std::function<std::string(folia::TextSelection)> copy;
            std::function<void(WorkspaceViewport const&, folia::RenderModel const&, bool atEnd)> viewportChanged;
            std::function<void()> activate;
            std::function<void()> exit;
        };

        static std::shared_ptr<ReadingView> Create(WorkspaceViewport viewport, Callbacks callbacks);
        ~ReadingView();
        Microsoft::UI::Xaml::Controls::Grid Element() const { return root_; }
        void Update(std::uint64_t sourceRevision, std::wstring_view directory, std::uint64_t themeRevision,
            folia::ThemeProfile const& theme, TextLayoutOptions const& text, MediaDisplaySettings const& media);
        void SetAdjusting(bool value);
        void QueueViewportUpdate();
        WorkspaceViewport Viewport() const;
        void ScrollTo(folia::TextPosition position, EditorScrollAlignment alignment);
        void RevealSelection(folia::TextSelection const& selection);
        void SetSearchHighlights(std::span<const detail::EditorSearchHighlight> highlights);
        void Focus();

    private:
        using Grid = Microsoft::UI::Xaml::Controls::Grid;
        using Visibility = Microsoft::UI::Xaml::Visibility;

        struct Configuration
        {
            std::uint64_t source = 0;
            std::uint64_t theme = 0;
            std::wstring directory;
            TextLayoutOptions text;
            MediaDisplaySettings media;
            bool operator==(Configuration const&) const = default;
        };
        struct Size
        {
            double width = 0, height = 0, scale = 1;
        };
        struct JobResult;
        enum class Phase { Settling, Preparing, Ready, Failed };

        ReadingView(WorkspaceViewport viewport, Callbacks callbacks);
        void Build();
        void BindEvents();
        void BindInput();
        void Schedule(bool settingsChanged = false);
        void Begin();
        static fire_and_forget Prepare(std::weak_ptr<ReadingView> weak,
            Microsoft::UI::Dispatching::DispatcherQueue queue, std::uint64_t ticket,
            std::shared_ptr<const ReadingDocument> source, EditorLayoutPreparationContext context,
            std::stop_token stop);
        void Finish(std::uint64_t ticket, JobResult& result);
        void Reveal();
        void Fail(hstring const& message);
        void Render(bool resize = false);
        void ShowVeil(bool show);
        void UpdateOverlayContent(hstring const& error = {});
        void CopySelection();

        Grid root_, surface_, veil_;
        Microsoft::UI::Xaml::Controls::Primitives::ScrollBar scrollbar_;
        Microsoft::UI::Xaml::Controls::StackPanel statusPanel_;
        Microsoft::UI::Xaml::Controls::Image logo_;
        Microsoft::UI::Xaml::Controls::ProgressRing progress_;
        Microsoft::UI::Xaml::Controls::TextBlock status_;
        Microsoft::UI::Xaml::Controls::Button retry_;
        Microsoft::UI::Xaml::Media::Animation::Storyboard fade_{nullptr};
        Microsoft::UI::Dispatching::DispatcherQueueTimer timer_{nullptr};
        Microsoft::UI::Xaml::XamlRoot::Changed_revoker rootChanged_;
        std::unique_ptr<EditorSurfaceRenderer> renderer_;
        EditorScrollController scroll_;
        EditorAnimationController animation_;
        Callbacks callbacks_;
        Phase phase_ = Phase::Settling;
        Configuration desired_, applied_;
        Size target_;
        float measuredWidth_ = 0;
        folia::ThemeProfile theme_;
        std::shared_ptr<const ReadingDocument> snapshot_;
        Configuration snapshotConfig_;
        std::uint64_t ticket_ = 0;
        std::stop_source stop_;
        bool workerActive_ = false;
        bool viewportUpdatePending_ = false;
        bool veilShown_ = true;
        bool adjusting_ = false;
        WorkspaceViewport anchor_;
        std::optional<std::pair<folia::TextPosition, EditorScrollAlignment>> jump_;
        folia::TextSelection selection_{};
        std::vector<detail::EditorSearchHighlight> search_;
        std::optional<folia::TextPosition> pressed_;
        std::string pressedLink_;
        Windows::Foundation::Point pressPoint_{};
        bool dragging_ = false;
        std::optional<Microsoft::UI::Input::InputSystemCursorShape> cursor_;
        std::uint32_t pointer_ = 0;
    };
}
