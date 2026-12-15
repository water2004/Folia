#pragma once

#include <winrt/Microsoft.UI.Xaml.Data.h>
#include <winrt/Windows.UI.Xaml.Interop.h>

namespace winrt::Folia::ui {
    // WinUI compares boxed strings by value when reusing automation peers.
    // Equal labels can then point NextSibling back to a previous row. Give
    // each occurrence its own identity, including empty lines and headings.
    struct TextListItem : implements<TextListItem, Windows::Foundation::IStringable,
        Microsoft::UI::Xaml::Data::ICustomPropertyProvider> {
        explicit TextListItem(hstring text) : text_(std::move(text)) {}
        hstring ToString() const { return text_; }

        // XAML's default content presenter and {Binding} ask the property
        // provider for the string representation of a native object.
        using TypeName = Windows::UI::Xaml::Interop::TypeName;
        using Property = Microsoft::UI::Xaml::Data::ICustomProperty;
        hstring GetStringRepresentation() const { return text_; }
        TypeName Type() const { return {L"Folia.TextListItem", Windows::UI::Xaml::Interop::TypeKind::Custom}; }
        Property GetCustomProperty(hstring const&) const { return nullptr; }
        Property GetIndexedProperty(hstring const&, TypeName const&) const { return nullptr; }

    private:
        hstring text_;
    };
}
