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

Settings expose context size (1–64 KB, 1000 UTF-8 bytes per KB), maximum output
tokens (16–4096), suggestion frequency and reasoning effort. Defaults are 7 KB,
128 tokens, Balanced frequency and the selected model's default effort. Conservative,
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

Budget fields are ordinary integer text inputs. Closed setting choices do not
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

Each request has a source prefix, a suffix from the next source line, and
optional reference excerpts. The current line's right tail stays with the
editor for coverage. A request is eligible at a line end or before a tail
consisting of closing syntax and punctuation. The existing Markdown and
TeX source structure supplies scope and delimiter information.

The active document budget is UTF-8 bytes. About 15% is reserved for the
following source, with unused capacity available to the other side. Context
collection uses the maintained block order and local source views. Markdown
structure, the current heading, and text near recent edit positions can supply
labelled excerpts. The closest source remains in the prompt when older context
is trimmed. Optional references are selected as whole excerpts by priority.

**Use open documents for predictions** also permits relevant excerpts from
loaded Markdown tabs in the current workspace. It starts off. Folia ranks
those excerpts by overlapping words, with a boost for explicitly referenced
paths. The excerpt index is held in memory for matching.

The response is literal continuation text. The editor computes line-tail
coverage from the original source and the generated text. The unconsumed tail
stays in the document. Exact matching suffixes keep their source mapping and
caret behavior. Leading space, indentation, TeX backslashes, and meaningful
line breaks are kept. When the cursor ends an opening fence, the body starts on
the next line. The preview uses existing native diff and selection logic. A
proposal is applied through the original semantic paste transaction so source
and rich editing share the same undo contract.

The source and rich views resolve editing scope from the same document tree.
Scope, line mode and delimiter ownership travel alongside the source prefix and
suffix. The HTTP adapters format these fields for the chat-style APIs using the
shared prompt template. They place changing scope data after the cacheable prefix.

Before a formula proposal is shown, the cutter parses the bounded formula
prefix followed by the reply with the existing TeX editing grammar. It also
uses the Markdown line recognizer for fences. A new outer wrapper discards the
candidate. A repeated closer stops the proposal at the existing boundary, and
source after it stays outside the formula. Text commands retain their own inline
math tokens. Streamed and final proposals use the same cutter.

The first completed line or Markdown unit can be published from the stream.
In multiline mode, further units in the same response can be offered after
acceptance. A cached or pending result can be reused when typed text agrees with
its continuation and the surrounding source still agrees. Document or selection
changes invalidate unrelated proposals.

## Single-line and multiline requests

Block openings and inline boundaries are supplied by the editor. Start with
the block's structural decision, then use a trained gradient-boosted tree for
ambiguous positions. The classifier reads Unicode prefix and suffix lengths,
indentation, boundary characters, and Markdown scope. Its only output is the
request mode. Local stream trimming and edit coverage are independent.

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
`prefix`, `suffix`, and the literal `response`. The two input labels are
`documentPrefix` and `suffixLabel`. Instruction placeholders are `${policy}`
and `${max_characters}`. Existing custom prompt overrides using the earlier
tagged edit format need to be updated to the continuation format.

Configuration is validated before requests. The bundled prompt applies by
default, and saved overrides are stored separately. Restart Folia after manually
editing the file.

## Request behavior

Requests use bounded document context. The default context budget
is 7 KB of UTF-8 and the output budget defaults to 128 tokens; suggestions are
capped at 512 Unicode scalars. These are size limits, not a model-specific token
estimate, and output tokens may include reasoning. Errors do not retry
automatically, and late results cannot replace the current proposal.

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
