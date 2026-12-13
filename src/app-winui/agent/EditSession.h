#pragma once

#include "agent/ChatTools.h"

namespace winrt::Folia::chat {
    struct EditTarget {
        EditProposal document;
        std::size_t firstByte{}, lastByte{};
    };

    struct EditModel {
        std::string id, effort;
    };

    // One UI-thread owner for both the conversation's change list and the
    // document's inline controls. Only immutable snapshots leave this thread.
    class EditSession : public std::enable_shared_from_this<EditSession> {
    public:
        static constexpr auto all = std::string::npos;

        std::span<EditProposal const> Files() const noexcept { return files_; }
        std::size_t File() const noexcept { return file_; }
        std::size_t Change() const noexcept { return change_; }
        bool Pending() const noexcept { return !files_.empty(); }
        bool Resolving() const noexcept { return resolving_; }
        bool Generating() const noexcept { return generating_; }
        bool Busy() const noexcept { return running_ || generating_; }
        hstring const& Error() const noexcept { return error_; }
        void SetGenerating(bool value);
        void Stop() noexcept { cancel_.request_stop(); }

        void Stage(EditProposal);
        bool Incorporate(EditSession& other);
        bool Select(std::size_t file, std::size_t change);
        void Step(int direction);
        void Resolve(std::size_t file, std::size_t change, bool keep);
        void Rewrite(EditModel, std::string instruction, std::optional<EditTarget> initial = {});
        std::function<void()> changed;

    private:
        void Notify();
        void Normalize();
        fire_and_forget ResolveAsync(std::size_t file, std::size_t change, bool keep);
        fire_and_forget RewriteAsync(EditModel, std::string instruction, EditTarget, std::size_t index);

        std::vector<EditProposal> files_;
        std::size_t file_{}, change_{};
        bool running_{}, generating_{}, resolving_{};
        std::stop_source cancel_;
        hstring error_;
    };
}
