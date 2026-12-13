# Agent chat

Open **Conversations** from the left rail. Select **+** to start a chat in a
kept tab. Single-clicking an existing conversation reuses the active group's
preview tab, shared with the file browser. Double-click a session to keep it.
Typing a draft, adding an image, changing its settings, or sending a message
also keeps the tab. Each conversation has one tab across the application's
windows. Closing the tab preserves its messages.
Right-click a conversation to rename it or delete its local history.

Open **Settings → AI providers** and select or add a provider. In its editor,
configure the connection and add the models you want to use. The model page
holds its upstream ID, display name, token limits, available and default
reasoning levels, and model capabilities. Save the provider to publish its
pending changes.
Chat and inline prediction select from the same model catalog. Open the model
chip in chat to choose a reasoning level supported by the current model. Select
the model name to switch to another enabled model. The context indicator shows
the input tokens reported for the latest request to that model and its configured
window. Hover over the indicator for exact counts, including cached input tokens
when the provider reports them.

Press Enter to send or Shift+Enter for a new line. The + menu attaches images or inserts a reference. Type `@` to select an open
Markdown document or a path inside the selected workspace. Use the arrow keys
to choose a suggestion and Tab or Enter to insert it. Selecting an open tab grants
access to that specific tab for this turn. Paste a screenshot or copied image
into a chat with a vision-enabled model. You can remove individual thumbnails
before sending. A message accepts up to four images.

## Working with documents

The access menu controls which tabs and folder the agent can read. The agent
can use an outline, search a folder recursively, or read a long document in
sections. Folder search covers Markdown and plain text files. When you grant
access to an open document, the agent sees its unsaved changes. Workspace
paths are relative to the selected folder. Folia checks the resolved path
on the file handle it reads. Text returned by these tools goes to your model
provider.

## Editing beside a document

**Edit with Agent** is available in the document toolbar and the editor context
menu. **Open Agent to the side** (Ctrl+Alt+I) keeps the source in its group
and opens a regular chat tab beside it. Folia reuses a chat in the opposite
group when available. Other tabs and an existing split ratio stay in place.
The visible `@` mention references the current document. Remove it before
sending to leave the document out of this request, unless you have granted
broader access in the conversation.

Choose the editing permission in the conversation.

- **Read only** disables editing and draft creation.
- **Review edits** collects suggestions under the conversation while the agent
  continues its work. Open a file in the list to see each change. Select a
  change to locate it in the document, or choose **Revise** to refine it there.
  A follow-up request can revise a pending draft if the conversation still
  has access to the document.
- **Allow edits until this chat tab closes** applies edits directly to
  documents in the editor. Changing the tab or folder access or moving the
  chat to another window restores review.

**Keep** applies the chosen change to the editable document. **Revert**
discards that suggestion. You can decide one change at a time, a whole file,
or the entire list. F7 and Shift+F7 move between suggestions. After a partial
acceptance Folia relocates the remaining changes against the new revision.
A conflict stops a batch at that file and leaves the rest available for review.

Each accepted batch is one undo step per affected document. A new document
opens as an unsaved tab. **Save the document yourself** to write it to disk.
Stopping generation leaves existing suggestions available. The conversation
records the tool history. Pending suggestions belong to the open tab, and
closing it asks before discarding them.

## Inline editing

Select text in the rendered editor or source view, then press Alt+I.
Enter submits the instruction and Shift+Enter adds a line. The model receives
the selected Markdown. With an empty selection, the current line provides
context for an insertion at the caret. The model in the opposite chat is used
when available. Otherwise Folia uses the first enabled chat model.

Review the original and revised excerpts, switch to Markdown source, or open
**Compare** for a larger view. Refine the same suggestion by typing a follow-up.
Esc stops generation, exits comparison or hides the editor. Alt+I reopens a
pending edit. **Continue in the sidebar** transfers the suggestion to the chat
review list and leaves the next message for you to send. Both surfaces use
the same decisions and document undo history. If the source changed during
review, reselect the intended passage before requesting a new suggestion.

## Reading and managing a conversation

The conversation opens on the four most recent turns. The page controls retrieve
earlier turns from disk. While a reply is streaming, scrolling up holds your
place. Select the down arrow to return to the latest output. The toolbar
can open a document alongside the conversation. Selecting a document citation
opens or focuses that document at the cited location.

Markdown is rendered as the response arrives. Between text passages, one line
shows the current activity and then summarizes that group. Expand it for the
individual actions and their details. A single action opens its details directly.
A reasoning caption uses an explicit provider summary when available. Other
thinking text stays in the disclosure. Folia does not request an extra summary
for the activity line. The effort track and the send and stop buttons follow `colors.shellAccent` in the active theme.
Right-click a message to copy it. A connection failure appears below the affected
reply. Transient failures before output can retry automatically. After partial
output, Retry starts a new attempt and preserves the interrupted reply.
If the interrupted turn already produced edits, **Retry read-only** lets the
agent finish answering without repeating those actions. Send a new message
to request more changes.

If Folia cannot save a reply to the conversation, the reply and its document
links remain in the tab. **Retry saving conversation** retries the local write
without contacting the model. Closing the tab or window also retries the save.
If it still fails, you can cancel or discard the reply. Discarding a reply
does not undo document edits.
The configured maximum output applies independently to each model request.

Type `/` for conversation commands, including model selection and access settings.
Use `/compact` to summarize completed turns for the next request. The original
messages remain in chat history. Compaction, automatic titles and isolated web
requests use the first level in the model's configured reasoning order, or the
service default if the list is empty. They use the model's configured output
allowance up to the space left in its context window.
After the first successful reply, Folia requests a short title from the configured
model. Renaming the conversation takes precedence over the generated title.

The provider editor offers DeepSeek, OpenAI, Anthropic, Google Gemini, OpenRouter,
xAI, and custom connections. The provider type supplies the available protocols,
default address and hosted tool formats. Proxy addresses and model aliases work
with the same presets. Existing untyped connections open as Custom.

Search requires a connection that allows it, a configured model with search
enabled, and permission in the current conversation. Models inherit the route's
search format or can select an alternative in their model settings. For example,
a DeepSeek Responses profile can use DeepSeek search for Flash and standard
Responses search for Pro. DeepSeek's hosted search accepts local functions in
thinking mode. With thinking off and local tools available, Folia exposes a search
function to the agent. Each invocation sends just the public query through the
same model and endpoint and returns the cited result to the turn. Google Gemini
uses its OpenAI-compatible chat endpoint. Its native Search grounding tool
requires Google's native API.

Folia renders the provider's actual search events and citation URLs in the
transcript. The Sources menu opens a URL on selection. Markdown replies use
Folia's native renderer with automatic remote image fetching disabled.
