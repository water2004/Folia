#include "pch.h"
#include "agent/EditSession.h"
#include "agent/EditResolution.h"

namespace winrt::Folia::chat {
    namespace {
        bool SameDocument(EditProposal const& left, EditProposal const& right) {
            if (left.tab.documentId && right.tab.documentId)
                return left.tab.documentId == right.tab.documentId;
            if (!left.tab.document.path.empty() || !right.tab.document.path.empty())
                return left.tab.document.path == right.tab.document.path;
            return left.creating && right.creating && left.title == right.title;
        }
    }

    void EditSession::Notify() {
        if (auto notify = changed) notify();
    }

    void EditSession::SetGenerating(bool value) {
        if (generating_ == value) return;
        generating_ = value;
        if (value) error_.clear();
        Notify();
    }

    void EditSession::Normalize() {
        if (files_.empty()) { file_ = change_ = 0; return; }
        file_ = (std::min)(file_, files_.size() - 1);
        change_ = (std::min)(change_, files_[file_].plan.changes.size() - 1);
    }

    void EditSession::Stage(EditProposal proposal) {
        auto it = std::ranges::find_if(files_, [&](auto const& p) { return SameDocument(p, proposal); });
        if (proposal.plan.changes.empty()) {
            if (it == files_.end()) return;
            if (file_ > static_cast<std::size_t>(it - files_.begin())) --file_;
            files_.erase(it);
        } else if (it == files_.end()) {
            files_.push_back(std::move(proposal));
        } else *it = std::move(proposal);
        Normalize();
        error_.clear();
        Notify();
    }

    bool EditSession::Incorporate(EditSession& other) {
        if (this == &other) return true;
        if (Busy() || other.Busy()) return false;
        if (!other.Pending()) return true;
        for (auto const& incoming : other.files_)
            if (std::ranges::any_of(files_, [&](auto const& open) { return SameDocument(open, incoming); }))
                return false;
        files_.reserve(files_.size() + other.files_.size());
        file_ = files_.size() + other.file_;
        change_ = other.change_;
        for (auto& proposal : other.files_) files_.push_back(std::move(proposal));
        other.files_.clear();
        other.Normalize();
        error_.clear();
        Notify();
        return true;
    }

    bool EditSession::Select(std::size_t file, std::size_t change) {
        if (file >= files_.size()) return false;
        if (change == all) change = 0;
        if (change >= files_[file].plan.changes.size()) return false;
        file_ = file;
        change_ = change;
        Notify();
        return true;
    }

    void EditSession::Step(int direction) {
        if (!Pending()) return;
        auto file = file_, index = change_;
        if (direction < 0) {
            if (index == 0) {
                file = file ? file - 1 : files_.size() - 1;
                index = files_[file].plan.changes.size();
            }
            --index;
        } else if (++index == files_[file].plan.changes.size()) {
            file = (file + 1) % files_.size();
            index = 0;
        }
        Select(file, index);
    }

    void EditSession::Resolve(std::size_t file, std::size_t change, bool keep) {
        if (Busy() || !Pending() || (file != all && file >= files_.size())) return;
        if (file == all) change = all;
        ResolveAsync(file, change, keep);
    }

    fire_and_forget EditSession::ResolveAsync(std::size_t file, std::size_t change, bool keep) {
        auto lifetime = shared_from_this();
        apartment_context ui;
        cancel_ = {};
        const auto stop = cancel_.get_token();
        running_ = resolving_ = true;
        error_.clear();
        Notify();
        // Resolve all in document order. A conflict leaves that file and every
        // subsequent file pending. Never replay a successful commit.
        const auto index = file == all ? 0 : file;
        while (index < files_.size() && !stop.stop_requested()) {
            auto proposal = files_[index];
            co_await resume_background();
            auto result = ResolveEdit(proposal, change, keep, stop);
            co_await ui;
            if (result.remaining) files_[index] = std::move(*result.remaining);
            else {
                files_.erase(files_.begin() + index);
                if (file_ > index) --file_;
                else if (file_ == index) change_ = 0;
            }
            Normalize();
            if (!result.error.empty()) {
                error_ = to_hstring(result.error);
                break;
            }
            if (file != all) break;
        }
        running_ = resolving_ = false;
        Notify();
    }
}
