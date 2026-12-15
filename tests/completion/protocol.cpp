#include "support/folia_test.hpp"

import folia.ai.providers;

namespace {
using namespace boost::ut;
using namespace folia::ai;
std::string text(ModelResult const& result) {
    std::string out;
    for (auto const& part : result.message.content) if (part.kind == ContentKind::Text) out += part.text;
    return out;
}
suite completion_protocol_tests = [] {
    "model discovery uses the selected catalog schema for an aliased OpenRouter model"_test = [] {
        auto payload = R"({"data":[{"id":"alias","name":"Alias via gateway","context_length":64000,
            "top_provider":{"max_completion_tokens":4096},"architecture":{"input_modalities":["text","image"]}},
            {"id":"text-only"}]})";
        auto catalog = ParseModelCatalogPage(payload, ApiProtocol::Responses, ModelCatalogSchema::OpenRouter);
        auto const& model = catalog.models.front();
        expect(model.name == "Alias via gateway" && model.vision);
        expect(model.maxInputTokens.value_or(0) == 64000_u && model.maxOutputTokens.value_or(0) == 4096_u);
        expect(model.reasoningEfforts.empty() && !model.webSearch);
        expect(!catalog.models.back().maxInputTokens && !catalog.models.back().vision);
        expect(ParseModelCatalogPage(payload, ApiProtocol::Responses).models.front().name.empty());
    };
    "OpenAI model discovery never infers reasoning capabilities from IDs or private fields"_test = [] {
        for (const auto protocol : {ApiProtocol::ChatCompletions, ApiProtocol::Responses}) {
            auto page = ParseModelCatalogPage(R"({"data":[{"id":"reasoning-high-model","owned_by":"fixture",
                "effort":{"supported_levels":["low","high"]},"capabilities":{"effort":{"supported":true,"high":{"supported":true}}}}]})", protocol);
            expect(page.models.size() == 1_u);
            expect(page.models[0].id == "reasoning-high-model");
            expect(page.models[0].reasoningEfforts.empty());
            expect(ParseModelCatalogPage(R"({"data":[{"id":"fixture"}]})", protocol).models[0].reasoningEfforts.empty());
            expect(ParseModelCatalogPage(R"({"data":[]})", protocol).models.empty());
        }
    };
    "Anthropic model discovery reads only explicitly supported capabilities"_test = [] {
        auto page = ParseModelCatalogPage(R"({"data":[{"id":"fixture","display_name":"Fixture Claude",
            "max_input_tokens":128000,"max_tokens":8192,"capabilities":{"image_input":{"supported":false},"server_tools":{"web_fetch":{"supported":true},"web_search":{"supported":false}},
            "effort":{"supported":true,"low":{"supported":true},"medium":{"supported":false},"max":{"supported":true}}}}],
            "has_more":true,"last_id":"model/a+b"})", ApiProtocol::AnthropicMessages);
        expect(page.next == "model/a+b"); expect(page.models[0].name == "Fixture Claude");
        expect(page.models[0].reasoningEfforts == std::vector<std::string>{"low", "max"});
        expect(page.models[0].maxInputTokens.value_or(0) == 128000_u);
        expect(page.models[0].maxOutputTokens.value_or(0) == 8192_u);
        expect(!page.models[0].vision && page.models[0].webFetch && !page.models[0].webSearch);
        auto unspecified = ParseModelCatalogPage(R"({"data":[{"id":"fixture","max_tokens":null}]})", ApiProtocol::AnthropicMessages).models.front();
        expect(!unspecified.webFetch && unspecified.name.empty() && !unspecified.vision && !unspecified.maxInputTokens && !unspecified.maxOutputTokens);
        expect(ParseModelCatalogPage(R"({"data":[{"id":"a"},{"id":"a"}]})", ApiProtocol::ChatCompletions).models.size() == 1_u);
        for (auto json : {R"({"data":[{}]})", R"({"data":[{"id":42}]})", R"({"data":{}})",
             R"({"data":[],"has_more":true})", R"({"data":[{"id":"a"}],"has_more":true})"})
            expect(throws([&] { (void)ParseModelCatalogPage(json, ApiProtocol::AnthropicMessages); }));
    };
    "conversation cache boundaries follow the provider and the model in both OpenAI formats"_test = [] {
        ModelRequest request;
        request.model = "gpt-5.6";
        request.cacheSession = "opaque-chat-123";
        request.messages = {{MessageRole::System, {{ContentKind::Text, "stable"}}},
                            {MessageRole::User, {{ContentKind::Text, "current question"}}}};
        request.messages.front().content.front().cacheBoundary = true;
        for (auto protocol : {ApiProtocol::Responses, ApiProtocol::ChatCompletions}) {
            const char* history = protocol == ApiProtocol::Responses ? "input" : "messages";
            request.model = "gpt-5.6";
            auto body = BuildRequest(protocol, request, {.cache = CacheDialect::OpenAI});
            expect(body["prompt_cache_options"]["mode"] == "implicit" && body["prompt_cache_key"] == request.cacheSession);
            expect(body[history][0]["role"] == "developer");
            expect(body[history][0]["content"][0].contains("prompt_cache_breakpoint"));
            expect(!body[history][1].dump().contains("prompt_cache_breakpoint"));
            request.model = "gpt-5.5";
            body = BuildRequest(protocol, request, {.cache = CacheDialect::OpenAI});
            expect(body.contains("prompt_cache_key") && !body.dump().contains("prompt_cache_breakpoint") && !body.contains("prompt_cache_options"));
            for (auto route : {CacheDialect::Automatic, CacheDialect::Custom}) {
                auto implicit = BuildRequest(protocol, request, {.cache = route});
                expect(!implicit.dump().contains("prompt_cache") && !implicit.contains("cache_control"));
            }
            expect(BuildRequest(protocol, request, {.cache = CacheDialect::RoutingKey})["prompt_cache_key"] == request.cacheSession);
            request.model = "anthropic/claude-test";
            auto router = BuildRequest(protocol, request, {.cache = CacheDialect::OpenRouter});
            expect(router["session_id"] == request.cacheSession && router["cache_control"]["type"] == "ephemeral");
        }
        auto claude = BuildRequest(ApiProtocol::AnthropicMessages, request, {.cache = CacheDialect::Anthropic});
        expect(claude["cache_control"]["type"] == "ephemeral");
        request.cacheSession.clear();
        expect(!BuildRequest(ApiProtocol::AnthropicMessages, request, {.cache = CacheDialect::Anthropic}).contains("cache_control"));
    };
    "completion protocol requests contain no tools and enforce output budgets"_test = [] {
        ModelRequest request; request.model = "fixture"; request.maxOutputTokens = 128;
        Message message; message.content.push_back({ContentKind::Text, "before cursor"});
        request.messages.push_back(message);
        for (auto protocol : {ApiProtocol::ChatCompletions, ApiProtocol::Responses, ApiProtocol::AnthropicMessages}) {
            auto body = BuildRequest(protocol, request);
            expect(!body.contains("tools") || body["tools"].empty()); expect(body["stream"].get<bool>());
            expect(body[protocol == ApiProtocol::Responses ? "max_output_tokens" : "max_tokens"].get<int>() == 128_i);
            expect(body["model"].get<std::string>() == "fixture");
        }
    };
    "completion protocol handles fragmented UTF8 chat stream with actual cache usage"_test = [] {
        std::string stream = R"(data: {"id":"one","choices":[{"index":0,"delta":{"content":" 世界"},"finish_reason":null}]})" "\n\n"
            R"(data: {"id":"one","choices":[{"index":0,"delta":{},"finish_reason":"stop"}]})" "\n\n"
            R"(data: {"choices":[],"usage":{"prompt_tokens":50,"completion_tokens":2,"total_tokens":52,"prompt_tokens_details":{"cached_tokens":32}}})" "\n\n"
            "data: [DONE]\n\n";
        StreamResponse decoder(ApiProtocol::ChatCompletions);
        expect(!decoder.Complete());
        for (auto c : stream) (void)decoder.Feed(std::string_view(&c, 1));
        expect(decoder.Complete());
        auto result = decoder.Finish();
        expect(text(result) == " 世界"); expect(result.usage.cachedInputTokens.value() == 32_u);
        expect(result.usage.inputTokens.value() == 50_u);
    };
    "completion protocol consumes terminal Responses snapshot without extra text"_test = [] {
        std::string stream = R"(event: response.completed
data: {"type":"response.completed","response":{"id":"r","status":"completed","output":[{"type":"message","role":"assistant","content":[{"type":"output_text","text":" next"}]}],"usage":{"input_tokens":10,"output_tokens":1,"total_tokens":11}}}

)";
        StreamResponse decoder(ApiProtocol::Responses);
        expect(!decoder.Complete());
        for (std::size_t start = 0; start < stream.size(); start += 7) (void)decoder.Feed(std::string_view(stream).substr(start, 7));
        expect(decoder.Complete());
        auto result = decoder.Finish(); expect(text(result) == " next");
        expect(!result.usage.cachedInputTokens.has_value());
    };
    "Responses streaming accepts enriched output items and uses the final citations"_test = [] {
        StreamResponse decoder(ApiProtocol::Responses);
        auto events = decoder.Feed(
            R"(data: {"type":"response.output_item.added","output_index":0,"item":{"type":"message","id":"m"}})" "\n\n"
            R"(data: {"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"Answer"})" "\n\n"
            R"(data: {"type":"response.output_item.done","output_index":0,"item":{"type":"message","id":"m","content":[{"type":"output_text","text":"Answer"}]}})" "\n\n"
            R"(data: {"type":"response.completed","response":{"status":"completed","output":[{"type":"message","id":"m","status":"completed","content":[{"type":"output_text","text":"Answer","annotations":[{"type":"url_citation","title":"Source","url":"https://example.org/"}]}]}]}})" "\n\n");
        expect(fatal(!events.empty()));
        expect(events.front().kind == StreamEventKind::TextDelta && events.front().text == "Answer");
        auto result = decoder.Finish();
        expect(text(result) == "Answer");
        expect(fatal(result.citations.size() == 1_u));
        expect(result.citations.front().title == "Source");
    };
    "Responses streaming allows revised previews and a trailing marker in any network chunk"_test = [] {
        std::string stream =
            R"(data: {"type":"response.reasoning_summary_text.delta","delta":"Checking"})" "\n\n"
            R"(data: {"type":"response.reasoning_summary_text.done","text":"Checked"})" "\n\n"
            R"(data: {"type":"response.output_text.delta","output_index":1,"content_index":0,"delta":"draft"})" "\n\n"
            R"(data: {"type":"response.output_text.done","output_index":1,"content_index":0,"text":"revised"})" "\n\n"
            R"(data: {"type":"response.completed","response":{"status":"completed","output":[{"type":"message","content":[{"type":"output_text","text":"final"}]},{"type":"reasoning","summary":[{"type":"summary_text","text":"Done"}],"content":null}],"usage":{"input_tokens":42,"input_tokens_details":null}}})" "\n\n"
            "data: [DONE]\n\n";
        for (auto chunk : {std::size_t{1}, stream.size() - 3, stream.size()}) {
            StreamResponse decoder(ApiProtocol::Responses);
            std::string preview, summary;
            for (std::size_t start = 0; start < stream.size(); start += chunk)
                for (auto const& event : decoder.Feed(std::string_view(stream).substr(start, chunk))) {
                    if (event.kind == StreamEventKind::TextDelta) preview += event.text;
                    if (event.kind == StreamEventKind::ReasoningDelta) summary += event.text;
                }
            auto result = decoder.Finish();
            expect(preview == "draft" && summary == "Checking");
            expect(text(result) == "final" && result.message.reasoning.summary == "Done");
            expect(result.usage.inputTokens.value_or(0) == 42_u && !result.usage.cachedInputTokens);
        }
    };
    "Responses streaming dispatches only complete terminal calls even when previews differ"_test = [] {
        StreamResponse decoder(ApiProtocol::Responses);
        (void)decoder.Feed(
            R"(data: {"type":"response.output_item.added","output_index":1,"item":{"id":"fc","type":"function_call","call_id":"c","name":"read"}})" "\n\n"
            R"(data: {"type":"response.function_call_arguments.delta","output_index":1,"item_id":"fc","delta":"{\"n\":"})" "\n\n"
            R"(data: {"type":"response.function_call_arguments.done","output_index":1,"item_id":"fc","arguments":"{\"n\": 2}"})" "\n\n"
            R"(data: {"type":"response.completed","response":{"status":"completed","output":[{"type":"function_call","id":"fc","call_id":"c","name":"read","arguments":"{\"n\":2}"}]}})" "\n\n");
        auto result = decoder.Finish();
        expect(result.finish == FinishReason::ToolCalls);
        expect(fatal(result.message.toolCalls.size() == 1_u));
        expect(result.message.toolCalls.front().arguments == R"({"n":2})");
        expect(result.message.providerState["responses_output"].size() == 1_u);

        StreamResponse partial(ApiProtocol::Responses);
        (void)partial.Feed(
            R"(data: {"type":"response.incomplete","response":{"status":"incomplete","incomplete_details":{"reason":"max_output_tokens","extra":true},"output":[{"type":"message","content":[{"type":"output_text","text":"partial"}]},{"type":"function_call","call_id":"c","name":"read","arguments":"{"}]}})" "\n\n");
        auto truncated = partial.Finish();
        expect(truncated.finish == FinishReason::Truncated && truncated.message.toolCalls.empty());
        expect(text(truncated) == "partial");
    };
    "Responses streaming rejects failure, missing output and invalid executable calls"_test = [] {
        for (auto event : {
            R"({"type":"response.failed","response":{"status":"failed"}})",
            R"({"type":"response.completed","response":{"status":"completed"}})",
            R"({"type":"response.completed","response":{"status":"completed","output":[{"type":"function_call","name":"read","call_id":"c","arguments":"{"}]}})",
            R"({"type":"response.completed","response":{"status":"completed","output":[{"type":"function_call","name":"read","call_id":"c","arguments":"{}"},{"type":"function_call","name":"read","call_id":"c","arguments":"{}"}]}})"}) {
            bool threw = false;
            try {
                StreamResponse decoder(ApiProtocol::Responses);
                (void)decoder.Feed(std::string("data: ") + event + "\n\n");
                (void)decoder.Finish();
            } catch (ProtocolError const&) { threw = true; }
            expect(threw);
        }
    };
    "Chat streaming merges incremental usage and replays long text as one part"_test = [] {
        StreamResponse decoder(ApiProtocol::ChatCompletions);
        (void)decoder.Feed(R"(data: {"choices":[],"usage":{"prompt_tokens":12,"completion_tokens":0}})" "\n\n");
        for (int i = 0; i < 80; ++i)
            (void)decoder.Feed(R"(data: {"choices":[{"index":0,"delta":{"content":"a"}}]})" "\n\n");
        (void)decoder.Feed(
            R"(data: {"choices":[{"index":0,"delta":{"tool_calls":[{"index":0,"id":"c","type":"function","function":{"name":"read","arguments":"{}"}}]},"finish_reason":"tool_calls"}]})" "\n\n"
            R"(data: {"choices":[],"usage":{"completion_tokens":80,"prompt_tokens_details":null}})" "\n\n"
            "data: [DONE]\n\n");
        auto result = decoder.Finish();
        expect(result.usage.inputTokens.value_or(0) == 12_u && result.usage.outputTokens.value_or(0) == 80_u);
        expect(result.message.content.size() == 1_u && text(result) == std::string(80, 'a'));
        ModelRequest next;
        next.model = "test";
        next.messages.push_back(result.message);
        auto body = BuildRequest(ApiProtocol::ChatCompletions, next);
        expect(body["messages"][0]["content"] == std::string(80, 'a'));
    };
    "completion protocol consumes Anthropic streaming text and terminal usage"_test = [] {
        std::string stream = R"(data: {"type":"message_start","message":{"id":"m","type":"message","role":"assistant","usage":{"input_tokens":10,"cache_creation_input_tokens":40,"cache_read_input_tokens":80}}}

data: {"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}

data: {"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":" hello"}}

data: {"type":"content_block_stop","index":0}

data: {"type":"message_delta","delta":{"stop_reason":null},"usage":{"output_tokens":0}}

data: {"type":"message_delta","delta":{"stop_reason":"end_turn"},"usage":{"output_tokens":1}}

data: {"type":"message_stop"}

)";
        StreamResponse decoder(ApiProtocol::AnthropicMessages);
        expect(!decoder.Complete());
        (void)decoder.Feed(stream);
        expect(decoder.Complete());
        auto result = decoder.Finish(); expect(text(result) == " hello");
        expect(result.usage.outputTokens.value() == 1_u);
        expect(result.usage.inputTokens.value() == 130_u && result.usage.cachedInputTokens.value() == 80_u && result.usage.totalTokens.value() == 131_u);
    };
    "truncated tool input never executes or invalidates an otherwise complete stream"_test = [] {
        StreamResponse chat(ApiProtocol::ChatCompletions);
        (void)chat.Feed(
            R"(data: {"choices":[{"index":0,"delta":{"content":"Wait","tool_calls":[{"index":0,"id":"c","function":{"name":"read","arguments":"{"}}]},"finish_reason":"length"}]})" "\n\n"
            "data: [DONE]\n\n");
        StreamResponse messages(ApiProtocol::AnthropicMessages);
        (void)messages.Feed(
            R"(data: {"type":"message_start","message":{"id":"m","type":"message","role":"assistant"}})" "\n\n"
            R"(data: {"type":"content_block_start","index":0,"content_block":{"type":"text","text":"Wait"}})" "\n\n"
            R"(data: {"type":"content_block_stop","index":0})" "\n\n"
            R"(data: {"type":"content_block_start","index":1,"content_block":{"type":"tool_use","id":"c","name":"read","input":{}}})" "\n\n"
            R"(data: {"type":"content_block_delta","index":1,"delta":{"type":"input_json_delta","partial_json":"{"}})" "\n\n"
            R"(data: {"type":"content_block_stop","index":1})" "\n\n"
            R"(data: {"type":"message_delta","delta":{"stop_reason":"max_tokens"}})" "\n\n"
            R"(data: {"type":"message_stop"})" "\n\n");
        for (auto decoder : {&chat, &messages}) {
            auto result = decoder->Finish();
            expect(result.finish == FinishReason::Truncated);
            expect(text(result) == "Wait" && result.message.toolCalls.empty());
        }
    };
    "completion protocol rejects truncated streams instead of accepting a partial response"_test = [] {
        for (auto protocol : {ApiProtocol::ChatCompletions, ApiProtocol::Responses, ApiProtocol::AnthropicMessages}) {
            bool threw = false;
            try { StreamResponse decoder(protocol); (void)decoder.Finish(); } catch (std::exception const&) { threw = true; }
            expect(threw);
        }
    };
};
}
