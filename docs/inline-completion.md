# Inline completion

## Contract

Inline completion and [agent chat](agent-chat.md) share the protocol adapters
under `src/ai/providers` and the Windows HTTP transport under
`src/platform/windows/ai`. Both choose models from the same provider catalog.

Input prediction selects a model from Folia's AI model catalog. The provider
record supplies the protocol, base URL and key. The transport
adds `/chat/completions`, `/responses` or `/messages` to that base path; a host-only
base uses `/v1`. Trailing slashes are normalized and query parameters are retained.
Path resolution and authentication depend only on the selected API protocol
and configured base URL. No provider domains or mounts are remapped.
Full request URL mode uses the configured generation URL directly. Discovery
can use a distinct model list URL.
Input prediction stores the selection as `completion.modelId`. Its trigger and
request budget settings are independent of chat. Keys use the Windows
credential store, separate from portable settings.
By default, the configured service receives bounded context from the active document.

Settings expose context size (1, 4, 7, 16, 32 or 64 KB, 1000 UTF-8 bytes per KB),
suggestion length (64, 128, 256 or 512 characters), suggestion frequency and
reasoning effort. Defaults are 7 KB, 512 characters, Balanced frequency and the
selected model's default effort. The length setting applies to the visible
suggestion. Conservative,
Balanced and Proactive select stable instruction variants; they do not change
the model's reasoning parameter or guarantee a suggestion.

From **AI providers**, open the provider and add or edit one of its models.
**Fetch models**
reads `GET /models` under the configured base URL without document content.
Chat Completions and Responses use Bearer headers. Messages uses the protocol's
API-key/version headers. Custom base paths and query parameters are retained
for every host. Select a result to fill the available model metadata.

In input prediction settings, select a saved model, then choose one of its
configured reasoning levels or leave **Model default** selected. Any override
is saved for input prediction only. When advertised metadata is incomplete,
check the supported preset levels in the model editor under its provider.

The OpenAI Models schema supplies model IDs but no reasoning-level discovery
field. Messages reads `max_input_tokens`, `max_tokens`,
`capabilities.image_input`, and the standard `capabilities.effort` object. Both the
feature and each offered level must explicitly declare support. The model
editor checks advertised levels and offers additional unchecked protocol presets.
Effort values use the selected protocol's `reasoning_effort`, `reasoning.effort`,
or `output_config.effort` field. The adapter checks
only token syntax (up to 32 ASCII letters, digits, underscores or hyphens), leaving
the vocabulary to the service. Blank or the service-default item omits the field.

Discovery is bounded to 1 MB per page, 16 pages and 4096 unique model IDs. Messages follows
its standard `has_more`/`last_id` pagination using encoded `after_id` cursors and
rejects repeated cursors. OpenAI's standard Models response is a single list.
Changes to the connection fields and leaving the provider editor cancel any
pending discovery request. Imported models become available after saving.

See the [OpenAI Models schema](https://developers.openai.com/api/reference/resources/models/methods/list)
and [Anthropic Models schema](https://platform.claude.com/docs/en/api/models/list).

Context and length use dropdowns. A saved context size between presets remains
selectable. Closed setting choices do not
use the mouse wheel to change selection; the page keeps scrolling. Open lists
retain native scrolling and keyboard selection.

The status bar runs a native progress ring only during a request. Completion,
an empty suggestion, token-limit exhaustion and request errors have distinct
states. Cancellation, focus loss and document changes stop that indicator;
late responses cannot restore it. Empty token-limited responses are not cached.

Tab accepts the visible AI proposal, Ctrl+Right accepts its next word, and Escape
dismisses it. Automatic TeX lists and snippet sessions do not block AI requests,
delivery or preview. When both suggestions are visible, arrows navigate the TeX
list and Enter inserts its selected command; Tab and Ctrl+Right accept AI.
Without an AI proposal, Tab accepts the TeX candidate or advances a snippet.
Shift+Tab retains backward snippet navigation. Escape dismisses AI first, then
the TeX list, then the snippet session on subsequent presses.
One deterministic key policy assigns each gesture to the TeX list, snippet or
AI proposal, taking modifiers and IME composition into account. Shift+Tab never
accepts a TeX item. A snippet releases Tab as soon as it reaches its final `$0`.
The TeX list's hint follows the visible proposal, so its acceptance instructions
match the action Tab will perform. Accepting AI closes the old command list;
accepting a TeX command cancels obsolete AI results through the ordinary edit flow.
Typing over selected text, including a snippet argument, schedules predictions
just like typing at a caret. An AI edit confined to the active argument retains
snippet navigation; an edit crossing that argument retires the outdated tab stops.
Partial acceptance and matching typed prefixes consume the existing proposal;
they do not issue a request per word. New proposals follow ordinary idle typing.
Partial acceptance uses ICU word segmentation, including Chinese words, emoji
sequences and combining marks.

## Context and edit proposals

Each request contains the Markdown before and after the caret, including the
rest of its current line, and optional reference excerpts. Both views send
the same source at the same position. Newlines, blank lines, indentation,
markup, and spaces immediately before the caret are retained. The current
line's right tail also determines the local replacement range.

### Code ownership

- `folia.ai.completion` owns the context budget and cache, prompt composition,
  line-mode classification, and conversion of replies to edit proposals.
- The WinUI editor session supplies Markdown source and the current position.
  The completion controller schedules requests and passes the same line mode
  to prompt composition and proposal preparation. The editor's source patch
  pipeline applies accepted edits and records history.
- The Windows completion service runs cancelable jobs. The shared AI transport
  owns HTTP and model discovery. Provider adapters decode catalog metadata
  and encode model requests.

The active document budget is UTF-8 bytes. About 15% is reserved for the
following source, with unused capacity available to the other side. The rich
editor uses the Markdown serializer on a bounded range of the block tree. This
retains the document's markers, nesting, separators and fences. The source
editor reads the corresponding range directly. Recent edits can supply additional
excerpts. The closest source remains in the prompt when older context is
trimmed, and optional references are selected as whole excerpts by priority.

**Use other open documents** permits relevant excerpts from
loaded Markdown tabs in the current workspace. It starts off. Folia ranks
candidate files by the overlap of unique words between the last 60 lines of
captured prefix and sliding 60-line windows in each file. It considers the
20 most recently used eligible tabs. **Candidate document size limit** controls
the largest text searched per tab, with presets from 1,000 to 100,000 characters
and a default of 10,000. The best window per file can contribute to the four
excerpts offered to the prompt. Explicitly referenced paths are prioritized.
On each new request, the UI captures changed candidate source in bounded
snapshots. The completion worker builds the in-memory index once per document
revision and ranks the windows before sending the request.

A plain response inserts Markdown at the caret. Folia trims verbatim source
copied at the splice or from the following line. The prompt marks the
captured right-hand text on the current line with `<editable>` and
`</editable>`. A response of `<replace>new source</replace>` explicitly
replaces that span. An empty replacement deletes it. The replacement is
validated when the response finishes.

The rich editor crops a table suggestion at an unescaped pipe or a line
break to keep the edit inside the current cell. The preview shows the same
source edit that Tab applies. The source patch updates the affected document
region and records undo history. The model supplies any Markdown prefixes
and indentation needed on new lines.

The first completed line or Markdown unit of an insertion can be published
from the stream. In multiline mode, further units in the same response can
be offered after acceptance. A cached or pending result can be reused when
typed text agrees with its continuation and the surrounding source agrees.
Document or selection changes invalidate unrelated proposals.

## Single-line and multiline requests

Both views use the same line-mode policy. A fenced block can start with
multiple lines. At other positions a gradient-boosted tree reads source
lengths, indentation, boundary characters, and Markdown structure at the
caret. Its suffix features use the following lines, as in the training
data. The request includes the current line's right-hand source and the
chosen line mode.

The initial model comes from structural replay of authored Markdown. The
labels indicate the size of a completed source unit. Actual acceptance
statistics are a separate signal. Documents are held out by identity, and the
export contains numerical tree parameters only.

To train from an external labelled JSONL file, install LightGBM 4.6.0 for
Python and run the trainer. The optional collector prepares baseline replay
labels from a Markdown directory and requires a dataset path outside this
repository.

```powershell
python tools/completion/collect_bootstrap.py --corpus <external-markdown-folder> --output <external-labels.jsonl>
python tools/completion/train_multiline.py --input <external-labels.jsonl> --output src/ai/completion/multiline_model.inc
```

## Prompt configuration

[Assets/completion.json](../src/app-winui/Assets/completion.json) supplies the
default instructions, frequency policies, and optional examples.
A custom `completion.prompt` in settings uses the same format. Examples contain
`prefix`, `suffix`, and the `response`. The two input labels are
`documentPrefix` and `suffixLabel`. Instruction placeholders are `${policy}`
and `${max_characters}`. Prompt overrides can use the same insertion and
replacement protocol as the bundled instructions.

Configuration is validated before requests. The bundled prompt applies by
default, and saved overrides are stored separately. Restart Folia after manually
editing the file.

## Request behavior

Typing, newline insertion, Backspace, Delete, and an IME commit schedule
completion at an editable caret. The pause after the last edit is 450 ms,
and successive requests are at least 1.5 seconds apart.

Requests use bounded document context. The API generation budget uses the
configured model's maximum output or 4,096 tokens when the model has no
configured maximum. It can include reasoning, depending on the API. The local
length limit applies after normalizing the visible edit and is measured in
Unicode scalars. Errors do not retry automatically, and late results cannot
replace the current proposal.

For a Responses service and model that support explicit breakpoints, enable
**Explicit prompt caching** in completion settings and save. It defaults to off;
Folia places a breakpoint after stable context and uses explicit-only mode. The
service controls its token threshold and billing. Changing the base URL clears
the opt-in. Other protocols use the ordinary message format. See the
[Responses cache rules](https://developers.openai.com/api/docs/guides/prompt-caching).

Context reference: [GitHub Copilot input processing](https://docs.github.com/en/copilot/responsible-use/inline-suggestions).

Edit reference: [VS Code inline completion ranges](https://code.visualstudio.com/api/references/vscode-api#InlineCompletionItem).

Streaming reference: [WinHTTP available-data reads](https://learn.microsoft.com/en-us/windows/win32/api/winhttp/nf-winhttp-winhttpquerydataavailable).

Interaction reference: [VS Code inline suggestions](https://code.visualstudio.com/docs/editing/ai-powered-suggestions).
