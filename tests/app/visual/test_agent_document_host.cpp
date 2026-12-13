#include "pch.h"
#include "support/folia_test.hpp"
#include "../support/DocumentControllerFixture.h"
#include "agent/ChatView.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"

namespace winrt::Folia::implementation {
    struct AgentDocumentHostTestAccess {
        Microsoft::UI::Xaml::Window window = App::Current()->CreateMainWindow();
        MainWindow* shell = get_self<MainWindow>(window.as<winrt::Folia::MainWindow>());
        chat::ViewHost host;
        std::vector<std::string> createdChats;

        AgentDocumentHostTestAccess() {
            window.Activate();
            document_tests::Pump([&] { return window.Content().as<Microsoft::UI::Xaml::FrameworkElement>().IsLoaded(); });
            shell->BindChatDocuments(host, Active());
        }
        ~AgentDocumentHostTestAccess() {
            shell->closeApproved = true;
            window.Close();
            for (auto const& id : createdChats) chat::DeleteConversation(id);
        }
        auto Find(std::uint64_t id) const { return shell->workspaceDocuments.Find(id); }
        void RefreshPath(std::uint64_t id) const { shell->workspaceDocuments.RefreshPath(id); }
        std::uint64_t Active() const { return shell->workspaceDocuments.Active()->id; }
        void Activate(std::uint64_t id) const { shell->ActivateDocument(id); }
        void Split() const { shell->SplitEditor(); }
        std::size_t Views(std::uint64_t id) const { return shell->editorGroups.ViewCount(id); }
        std::size_t Tabs() const { return shell->workspaceDocuments.Items().size(); }
        std::uint64_t Other() const {
            auto& groups = shell->editorGroups;
            auto view = groups.Find(groups.Selected(OtherEditorGroup(groups.ActiveGroup())));
            return view ? view->document : 0;
        }
        double& Ratio() const { return shell->splitFraction; }
        void BeginInline() const { shell->BeginInlineEdit(); }
        auto Beside() {
            auto before = Tabs();
            auto page = shell->OpenAgentBeside();
            if (page && Tabs() > before) createdChats.push_back(Find(Active())->chatId);
            return page;
        }
        bool Reveal(std::uint64_t chat, std::uint64_t id, std::uint64_t revision, std::size_t first, std::size_t last) const {
            return shell->RevealAgentEdit(chat, id, revision, first, last);
        }
        void ActivateIn(EditorGroup group, std::uint64_t id) const {
            shell->ActivateView(shell->editorGroups.ViewFor(group, id));
        }
        bool MergeChatIntoLeft() const {
            return shell->MoveEditorView(shell->SelectedEditorView(), EditorGroup::Left, shell->editorGroups.Views(EditorGroup::Left).size());
        }
        bool ExternalChangeVisible() const { return shell->ExternalChangeInfoBar().IsOpen(); }
        void Transfer(std::uint64_t id, AgentDocumentHostTestAccess const& other, bool keepSource) const {
            shell->workspaceDocuments.TransferTo(id, other.shell->workspaceDocuments, 0, keepSource);
            other.shell->editorGroups.Add(EditorGroup::Left, id);
            other.shell->RefreshDocumentTabs();
            if (!keepSource) shell->RefreshDocumentTabs();
        }
        void Follow(std::string const& key) const {
            shell->OpenChatDocument(Active(), key, {}, {EditorSourceLocation::Kind::Utf8Byte, 1});
        }
        void Minimize() const { ::ShowWindow(shell->WindowHandle(), SW_MINIMIZE); }
        bool Minimized() const { return ::IsIconic(shell->WindowHandle()) != FALSE; }
        bool Undo() const { return shell->ExecuteEditorCommand(folia::Command{folia::CommandKind::Undo}); }
    };
}

namespace {
    using namespace boost::ut;
    using namespace folia::ai::agent;
    using Window = winrt::Folia::implementation::AgentDocumentHostTestAccess;

    // The same worker/UI hand-off as a real turn, without a model or API key.
    template<class Action>
    auto OnWorker(Action action) {
        auto result = std::async(std::launch::async, [action = std::move(action)] {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            auto release = wil::scope_exit([] { winrt::uninit_apartment(); });
            return action();
        });
        document_tests::Pump([&] { return result.wait_for(std::chrono::milliseconds(0)) == std::future_status::ready; });
        return result.get();
    }

    suite agent_document_host = [] {
        "Agent entry points and previously acquired tools wait for a reload"_test = [] {
            Window fixture;
            auto tab = fixture.host.tabs().at(0);
            auto before = tab.read({});
            auto document = fixture.Find(tab.documentId);
            auto kept = document->kept;
            document->editor->opening = true;
            fixture.BeginInline();
            expect(document->kept == kept);
            expect(!fixture.Beside());
            expect(fixture.Tabs() == 1_u);
            expect(throws([&] { (void)tab.read({}); }));
            expect(throws([&] { tab.apply(before.revision, std::array{DocumentChange{0, 0, "text"}}, {}); }));
            document->editor->opening = false;
            expect(tab.read({}).text == before.text && tab.revision({}) == before.revision);
        };

        "Saving a draft as plain text withdraws it from both agent reads and edits"_test = [] {
            document_tests::TestDirectory directory;
            auto path = directory.path / L"private.txt";
            std::ofstream(path, std::ios::binary) << "outside the tab grant";
            auto file = document_tests::Await(winrt::Windows::Storage::StorageFile::GetFileFromPathAsync(path.native()));
            Window fixture;
            auto tab = fixture.host.tabs().at(0);
            auto snapshot = tab.read({});
            fixture.Find(tab.documentId)->editor->session.SaveAs(file);
            fixture.RefreshPath(tab.documentId);
            expect(fixture.host.tabs().empty());
            expect(throws([&] { (void)tab.revision({}); }));
            expect(throws([&] { (void)tab.read({}); }));
            expect(throws([&] { tab.apply(snapshot.revision, std::array{DocumentChange{0, 0, "text"}}, {}); }));
        };

        "Agent edits pin previews, survive tab changes and reject stale or cancelled writes"_test = [] {
            Window fixture;
            auto tab = fixture.host.tabs().at(0);
            auto document = fixture.Find(tab.documentId);
            auto before = OnWorker([&] { return tab.read({}); });
            expect(OnWorker([&] { return tab.revision({}); }) == before.revision);
            auto draft = OnWorker([&] {
                return fixture.host.stageDocument({}, {}, "Outline.md", std::array{DocumentChange{0, 0, "# Outline"}}, {});
            });
            auto created = fixture.Find(draft.documentId);
            expect(created->kept && created->IsModified() && !created->editor->session.HasFile());
            expect(draft.title == "Outline.md" && created->path.empty());
            expect(draft.read({}).text == "# Outline");
            expect(fixture.Active() == tab.documentId);
            fixture.Activate(draft.documentId);
            expect(OnWorker([&] { return tab.revision({}); }) == before.revision);
            const std::array changes{DocumentChange{0, 0, "New text"}};
            OnWorker([&] { tab.apply(before.revision, changes, {}); });
            auto changed = OnWorker([&] { return tab.revision({}); });
            auto after = tab.read({});
            expect(changed == after.revision);
            expect(after.text == "New text" + before.text && after.revision != before.revision);
            expect(document->kept && document->IsModified());
            expect(fixture.Active() == draft.documentId);
            expect(throws([&] { tab.apply(before.revision, changes, {}); }));
            std::stop_source stopped;
            stopped.request_stop();
            expect(throws([&] { (void)tab.revision(stopped.get_token()); }));
            expect(throws([&] { tab.apply(after.revision, changes, stopped.get_token()); }));
            expect(tab.read({}).text == after.text);
            fixture.Activate(tab.documentId);
            expect(fixture.Undo());
            expect(OnWorker([&] { return tab.revision({}); }) == before.revision);
            expect(tab.read({}).text == before.text && !document->IsModified());
        };

        "Two split views expose one agent target and share one undo transaction"_test = [] {
            Window fixture;
            auto tab = fixture.host.tabs().at(0);
            auto before = tab.read({});
            fixture.Split();
            expect(fixture.Views(tab.documentId) == 2_u && fixture.host.tabs().size() == 1_u);
            OnWorker([&] {
                tab.apply(before.revision, std::array{DocumentChange{0, 0, "Split test"}}, {});
            });
            expect(tab.read({}).text == "Split test" + before.text);
            expect(fixture.Undo());
            expect(tab.read({}).text == before.text && !fixture.Find(tab.documentId)->IsModified());
        };

        "Agent beside preserves the source preview and reveals only the reviewed revision"_test = [] {
            Window fixture;
            auto tab = fixture.host.tabs().at(0);
            auto before = tab.read({});
            auto page = fixture.Beside();
            expect(fatal(bool(page)));
            const auto chat = fixture.Active();
            expect(fixture.Tabs() == 2_u && fixture.Other() == tab.documentId && fixture.Find(chat)->kept);
            expect(fixture.Ratio() >= .5 && fixture.Ratio() < 1.);
            tab.apply(before.revision, std::array{DocumentChange{0, 0, "甲 abc"}}, {});
            expect(!fixture.Reveal(chat, tab.documentId, before.revision, 0, 0));
            expect(fixture.Active() == chat);
            const auto revision = tab.revision({});
            expect(fixture.Reveal(chat, tab.documentId, revision, 4, 7));
            expect(fixture.Find(tab.documentId)->editor->session.SelectedDisplayText() == "abc");
            expect(fixture.Active() == tab.documentId && fixture.Other() == chat);
            expect(fixture.Beside() == page);
            expect(fixture.Tabs() == 2_u && fixture.Active() == chat);
            expect(fixture.MergeChatIntoLeft());
            expect(fixture.Other() == 0_u && fixture.Active() == chat);
            expect(fixture.Views(tab.documentId) == 1_u && fixture.Views(chat) == 1_u);
            expect(fixture.Reveal(chat, tab.documentId, revision, 4, 7));
            expect(fixture.Views(tab.documentId) == 1_u && fixture.Views(chat) == 1_u && fixture.Other() == chat);
        };

        "Agent beside reuses an inactive chat across a custom split without replacing either view"_test = [] {
            Window fixture;
            auto tab = fixture.host.tabs().at(0);
            fixture.Split();
            fixture.Ratio() = .43;
            auto page = fixture.Beside();
            expect(fatal(bool(page)));
            auto chat = fixture.Active();
            expect(fixture.Views(tab.documentId) == 2_u && fixture.Other() == tab.documentId);
            fixture.ActivateIn(winrt::Folia::EditorGroup::Left, tab.documentId);
            fixture.ActivateIn(winrt::Folia::EditorGroup::Right, tab.documentId);
            expect(fixture.Beside() == page);
            expect(fixture.Active() == chat);
            expect(fixture.Tabs() == 2_u && fixture.Views(tab.documentId) == 2_u && fixture.Ratio() == .43);
        };

        "Agent reveal follows a moved document and leaves its chat in place"_test = [] {
            Window receiver;
            Window sender;
            auto tab = sender.host.tabs().at(0);
            auto snapshot = tab.read({});
            tab.apply(snapshot.revision, std::array{DocumentChange{0, 0, "moved"}}, {});
            auto revision = tab.revision({});
            expect(fatal(bool(sender.Beside())));
            auto chat = sender.Active();
            sender.Transfer(tab.documentId, receiver, false);
            receiver.Minimize();
            expect(sender.Reveal(chat, tab.documentId, revision, 0, 5));
            expect(!receiver.Minimized() && receiver.Active() == tab.documentId && sender.Active() == chat);
            expect(receiver.Find(tab.documentId)->editor->session.SelectedDisplayText() == "moved");
        };

        "Agent links prefer a local split over a shared tab in an earlier window"_test = [] {
            Window first;
            auto tab = first.host.tabs().at(0);
            Window second;
            second.Split();
            first.Transfer(tab.documentId, second, true);
            first.Minimize();
            second.Follow(tab.document.tabKey);
            expect(second.Active() == tab.documentId && second.Views(tab.documentId) == 1_u);
            expect(first.Minimized());
        };

        "Agent links restore a minimized window if it is the only owner"_test = [] {
            Window first;
            auto tab = first.host.tabs().at(0);
            Window second;
            auto original = second.Active();
            first.Minimize();
            expect(first.Minimized());
            second.Follow(tab.document.tabKey);
            expect(!first.Minimized());
            expect(first.Active() == tab.documentId && second.Active() == original && !second.Find(tab.documentId));
        };

        "A changed file behind a background tab must be resolved before another edit"_test = [] {
            document_tests::TestDirectory directory;
            auto path = directory.path / L"chapter.md";
            std::ofstream(path, std::ios::binary) << "before";
            Window fixture;
            auto tab = OnWorker([&] {
                return fixture.host.stageDocument(path, "before", {}, std::array{DocumentChange{0, 6, "local"}}, {});
            });
            auto reviewed = tab.read({});
            expect(fixture.Active() != tab.documentId && reviewed.text == "local");
            std::ofstream(path, std::ios::binary | std::ios::trunc) << "external change";
            auto apply = [&] {
                OnWorker([&] { tab.apply(reviewed.revision, std::array{DocumentChange{0, 5, "approved"}}, {}); });
            };
            expect(throws(apply));
            expect(tab.read({}).text == "local" && tab.revision({}) == reviewed.revision);
            fixture.Activate(tab.documentId);
            document_tests::Pump([&] { return fixture.ExternalChangeVisible(); });
            expect(throws(apply));
            fixture.Find(tab.documentId)->editor->controller.KeepLocalVersion();
            expect(!fixture.ExternalChangeVisible());
            reviewed = tab.read({});
            apply();
            expect(tab.read({}).text == "approved");
            expect(fixture.Undo() && tab.read({}).text == "local");
            std::ifstream file(path, std::ios::binary);
            std::string disk{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            expect(disk == "external change");
        };

        "Agent opens a BOM workspace document as one undoable edit and never overwrites disk"_test = [] {
            document_tests::TestDirectory directory;
            auto path = directory.path / L"chapter.md";
            const std::string source = "# 章节\r\n\r\none two\r\n";
            const auto bytes = "\xef\xbb\xbf" + source;
            std::ofstream(path, std::ios::binary) << bytes;
            auto plan = PlanDocumentEdit(source, std::array{
                DocumentReplacement{"one", "first"}, DocumentReplacement{"two", "second"}});
            Window fixture;
            const auto original = fixture.Active();
            auto open = [&] { return fixture.host.stageDocument(path, bytes, {}, plan.changes, {}); };
            auto tab = OnWorker(open);
            auto document = fixture.Find(tab.documentId);
            expect(document->kept && document->IsModified() && document->editor->session.HasFile());
            expect(document->editor->session.Encoding().byteOrderMark == folia::encoding::DocumentByteOrderMark::Utf8);
            expect(fixture.Active() == original);
            expect(tab.read({}).text == "# 章节\r\n\r\nfirst second\r\n");
            expect(throws([&] { (void)OnWorker(open); }));
            expect(fixture.host.tabs().size() == 2_u);
            fixture.Activate(tab.documentId);
            expect(fixture.Undo());
            expect(tab.read({}).text == source && !document->IsModified());
            std::ifstream file(path, std::ios::binary);
            std::string disk{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            expect(disk == bytes);
        };
    };
}
