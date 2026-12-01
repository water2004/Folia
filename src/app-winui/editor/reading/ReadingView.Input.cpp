#include "pch.h"

import std;

#include "editor/reading/ReadingView.h"
#include "localization/Localization.h"

#include <winrt/Microsoft.UI.Input.h>
#include <winrt/Windows.ApplicationModel.DataTransfer.h>
#include <winrt/Windows.UI.Core.h>

namespace winrt::Folia
{
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;
    namespace NativeInput = Microsoft::UI::Input;

    void ReadingView::BindInput()
    {
        auto weak = weak_from_this();
        surface_.PointerWheelChanged([weak](auto const&, Input::PointerRoutedEventArgs const& args) {
            auto self = weak.lock();
            if (!self || self->phase_ != Phase::Ready) return;
            auto properties = args.GetCurrentPoint(self->surface_).Properties();
            if (properties.IsHorizontalMouseWheel()) return;
            auto delta = -static_cast<float>(properties.MouseWheelDelta());
            if (args.Pointer().PointerDeviceType() == NativeInput::PointerDeviceType::Touchpad)
                self->scroll_.ScrollPreciselyBy(delta);
            else
                self->scroll_.QueueScrollBy(delta);
            args.Handled(true);
        });
        surface_.PointerPressed([weak](auto const&, Input::PointerRoutedEventArgs const& args) {
            auto self = weak.lock();
            if (!self || self->phase_ != Phase::Ready) return;
            auto point = args.GetCurrentPoint(self->surface_);
            if (!point.Properties().IsLeftButtonPressed()) return;
            self->Focus();
            self->pressPoint_ = point.Position();
            auto [x, y] = self->pressPoint_;
            self->pressed_ = self->renderer_->HitTest(x, y);
            self->pressedLink_.clear();
            if (auto onText = self->renderer_->HitTestTextUnit(x, y))
                self->pressedLink_ = self->callbacks_.linkAt(*onText);
            self->dragging_ = false;
            self->selection_ = {};
            if (self->surface_.CapturePointer(args.Pointer())) self->pointer_ = args.Pointer().PointerId();
            self->Render();
            args.Handled(true);
        });
        surface_.PointerMoved([weak](auto const&, Input::PointerRoutedEventArgs const& args) {
            auto self = weak.lock();
            if (!self || self->phase_ != Phase::Ready) return;
            auto [x, y] = args.GetCurrentPoint(self->surface_).Position();
            using Shape = NativeInput::InputSystemCursorShape;
            auto shape = Shape::Arrow;
            if (auto text = self->renderer_->HitTestTextUnit(x, y))
                shape = self->callbacks_.linkAt(*text).empty() ? Shape::IBeam : Shape::Hand;
            if (std::exchange(self->cursor_, shape) != shape)
                self->surface_.as<IUIElementProtected>().ProtectedCursor(NativeInput::InputSystemCursor::Create(shape));
            if (args.Pointer().PointerId() != self->pointer_ || !self->pressed_) return;
            if (!self->dragging_)
                self->dragging_ = std::abs(x - self->pressPoint_.X) + std::abs(y - self->pressPoint_.Y) > 4;
            if (!self->dragging_) return;
            if (auto end = self->renderer_->HitTest(x, y))
            {
                self->selection_ = {*self->pressed_, *end};
                self->Render();
            }
            args.Handled(true);
        });
        surface_.PointerReleased([weak](auto const&, Input::PointerRoutedEventArgs const& args) {
            auto self = weak.lock();
            if (!self || self->phase_ != Phase::Ready || args.Pointer().PointerId() != self->pointer_) return;
            auto href = std::exchange(self->pressedLink_, {});
            bool follow = !self->dragging_ && !href.empty();
            self->pointer_ = 0;
            self->pressed_.reset();
            self->surface_.ReleasePointerCapture(args.Pointer());
            if (follow)
            {
                auto [x, y] = args.GetCurrentPoint(self->surface_).Position();
                if (auto target = self->renderer_->HitTestTextUnit(x, y); target && self->callbacks_.linkAt(*target) == href)
                    self->callbacks_.openLink(std::move(href));
            }
            self->callbacks_.activate();
            args.Handled(true);
        });
        surface_.PointerCaptureLost([weak](auto const&, Input::PointerRoutedEventArgs const&) {
            if (auto self = weak.lock()) { self->pointer_ = 0; self->pressed_.reset(); }
        });
        root_.GotFocus([weak](auto const&, auto const&) {
            if (auto self = weak.lock(); self && self->root_.FocusState() == FocusState::Keyboard)
                self->root_.DispatcherQueue().TryEnqueue([weak] {
                    if (auto view = weak.lock()) view->callbacks_.activate();
                });
        });
        root_.KeyDown([weak](auto const&, Input::KeyRoutedEventArgs const& args) {
            auto self = weak.lock();
            if (!self) return;
            using Windows::System::VirtualKey;
            using Windows::UI::Core::CoreVirtualKeyStates;
            auto key = args.Key();
            if (key == VirtualKey::Escape)
            {
                args.Handled(true);
                self->callbacks_.exit();
                return;
            }
            if (self->phase_ != Phase::Ready) return;
            auto control = NativeInput::InputKeyboardSource::GetKeyStateForCurrentThread(VirtualKey::Control);
            if (key == VirtualKey::C && (control & CoreVirtualKeyStates::Down) != CoreVirtualKeyStates::None)
                self->CopySelection();
            else if (key == VirtualKey::PageUp || key == VirtualKey::PageDown)
                self->scroll_.QueueScrollBy(self->renderer_->ViewportHeight() * (key == VirtualKey::PageDown ? .9f : -.9f));
            else if (key == VirtualKey::Down || key == VirtualKey::Up)
                self->scroll_.QueueScrollBy(key == VirtualKey::Down ? 36.f : -36.f);
            else if (key == VirtualKey::Home || key == VirtualKey::End)
            {
                self->scroll_.Stop();
                self->renderer_->SetScrollOffset(key == VirtualKey::Home ? 0.f : self->renderer_->MaximumScrollOffset());
                self->Render();
            }
            else return;
            args.Handled(true);
        });
        MenuFlyout menu;
        MenuFlyoutItem copy;
        copy.Text(Localize(L"Copy"));
        copy.Click([weak](auto const&, auto const&) { if (auto self = weak.lock()) self->CopySelection(); });
        menu.Items().Append(copy);
        menu.Opening([weak, copy](auto const&, auto const&) {
            if (auto self = weak.lock()) copy.IsEnabled(self->phase_ == Phase::Ready && !self->selection_.is_caret());
        });
        surface_.ContextFlyout(menu);
    }

    void ReadingView::CopySelection()
    {
        if (selection_.is_caret()) return;
        auto text = callbacks_.copy(selection_);
        if (text.empty()) return;
        using namespace Windows::ApplicationModel::DataTransfer;
        DataPackage data;
        data.SetText(to_hstring(text));
        Clipboard::SetContent(data);
    }
}
