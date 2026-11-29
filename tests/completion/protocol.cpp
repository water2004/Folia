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
    "completion protocol consumes Anthropic streaming text and terminal usage"_test = [] {
        std::string stream = R"(data: {"type":"message_start","message":{"id":"m","type":"message","role":"assistant","usage":{"input_tokens":10,"cache_creation_input_tokens":40,"cache_read_input_tokens":80}}}

data: {"type":"content_block_start","index":0,"content_block":{"type":"text","text":""}}

data: {"type":"content_block_delta","index":0,"delta":{"type":"text_delta","text":" hello"}}

data: {"type":"content_block_stop","index":0}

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
    "completion protocol rejects truncated streams instead of accepting a partial response"_test = [] {
        for (auto protocol : {ApiProtocol::ChatCompletions, ApiProtocol::Responses, ApiProtocol::AnthropicMessages}) {
            bool threw = false;
            try { StreamResponse decoder(protocol); (void)decoder.Finish(); } catch (std::exception const&) { threw = true; }
            expect(threw);
        }
    };
};
}
