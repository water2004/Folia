#include "pch.h"
#include "windows/ai/ModelHttpClient.h"
#include "settings/storage/ProviderPresets.h"
#include "settings/storage/ModelCatalog.h"
#include "support/CompletionPromptSettings.h"
#include "support/folia_test.hpp"
#include "windows/completion/CompletionHttpTransport.h"
#include "support/CompletionHttpServer.h"

import folia.ai.providers;

namespace {
using namespace boost::ut;
using namespace winrt::Folia;
using namespace folia::platform::completion;
using folia::ai::ApiProtocol;
using enum ApiProtocol;
using folia::platform::models::CatalogEndpoint;
using folia::platform::models::DiscoverModels;
using folia::platform::models::Endpoint;
using folia::platform::models::Route;
using completion_tests::Server;
constexpr std::array protocols{ChatCompletions, Responses, AnthropicMessages};
std::string const response = R"(data: {"choices":[{"index":0,"delta":{"content":" hello"},"finish_reason":null}]})" "\n\n"
    R"(data: {"choices":[{"index":0,"delta":{},"finish_reason":"stop"}]})" "\n\n"
    "data: [DONE]\n\n";
suite completion_http_tests = [] {
    "hosted search follows explicit provider and model choices at the same proxy address"_test = [] {
        using namespace folia::ai;
        using namespace winrt::Folia::models;
        ModelProfile profile{{}, "Gateway", "https://example.test/v1", ApiProtocol::Responses};
        ConfiguredModel model;
        model.upstream = "my-model";
        model.webSearch = true;
        ModelRequest request;
        request.model = model.upstream;
        request.messages.push_back({MessageRole::User, {{ContentKind::Text, "Find a public source"}}});
        request.tools.push_back({"list_open_tabs", "List tabs", Json{{"type","object"},{"properties",Json::object()}}});
        auto tools = [&] {
            auto format = ResolveHostedTools(model, profile).search;
            request.webSearch = format.has_value();
            return BuildRequest(profile.protocol, request, {format.value_or(WebSearchDialect::Standard)}).at("tools");
        };
        expect(tools().size() == 1_u);
        profile.allowWebSearch = true;
        profile.providerType = "openai";
        expect(tools().back() == Json{{"type", "web_search"}});
        profile.providerType = "deepseek";
        auto both = tools();
        expect(both.size() == 2_u && both.front().at("name") == "list_open_tabs");
        expect(both.back() == Json{{"type", "deepseek_web_search"}});
        model.searchFormat = WebSearchDialect::Standard;
        expect(tools().back() == Json{{"type", "web_search"}});
        model.searchFormat.reset();
        profile.protocol = ApiProtocol::AnthropicMessages;
        expect(tools().back() == Json{{"type", "deepseek_web_search"}, {"name", "deepseek_web_search"}});
        profile.protocol = ApiProtocol::ChatCompletions;
        profile.providerType = "openrouter";
        expect(tools().back() == Json{{"type", "openrouter:web_search"}});
        profile.providerType = "custom";
        expect(tools().size() == 1_u);
        model.searchFormat = WebSearchDialect::DeepSeek;
        expect(tools().back().at("type") == "deepseek_web_search");
        profile.providerType = "google-gemini";
        expect(tools().size() == 1_u);
        model.webSearch = false;
        profile.providerType = "deepseek";
        expect(tools().size() == 1_u);
    };

    "hosted page access follows the connection format, model capability and permission"_test = [] {
        using namespace folia::ai;
        using namespace winrt::Folia::models;
        ModelProfile profile;
        profile.providerType = "deepseek";
        ConfiguredModel model;
        model.webFetch = true;
        expect(ResolveHostedTools(model, profile).pages == PageAccess::None);
        profile.allowWebFetch = true;
        expect(ResolveHostedTools(model, profile).pages == PageAccess::DeepSeek && !ResolveHostedTools(model, profile).search);
        model.webFetch = false;
        expect(ResolveHostedTools(model, profile).pages == PageAccess::None);

        // Standard Responses opens pages as part of search. The connection selection also
        // resolves ambiguous gateway metadata for all of its models.
        model.searchFormat = WebSearchDialect::DeepSeek;
        profile.webFormat = WebSearchDialect::Standard;
        profile.allowWebSearch = model.webSearch = true;
        expect(ResolveHostedTools(model, profile).search == WebSearchDialect::Standard);
        expect(ResolveHostedTools(model, profile).pages == PageAccess::WithSearch);
        model.webSearch = false;
        expect(ResolveHostedTools(model, profile).pages == PageAccess::None);
        profile.providerType = "google-gemini";
        profile.protocol = ApiProtocol::ChatCompletions;
        model.webFetch = model.webSearch = true;
        expect(!ResolveHostedTools(model, profile).search && ResolveHostedTools(model, profile).pages == PageAccess::None);
    };

    "agent HTTP accepts final Responses updates without a retry or duplicate preview"_test = [] {
        using namespace folia::ai;
        using folia::platform::models::RequestChat;
        ModelRequest wire;
        wire.model = "fixture";
        wire.messages.push_back({MessageRole::User, {{ContentKind::Text, "hi"}}});
        Server server(
            R"(data: {"type":"response.output_text.delta","output_index":0,"content_index":0,"delta":"Hello"})" "\n\n"
            R"(data: {"type":"response.output_item.done","output_index":0,"item":{"type":"message","content":[{"type":"output_text","text":"Hello"}]}})" "\n\n"
            R"(data: {"type":"response.completed","response":{"status":"completed","output":[{"type":"message","content":[{"type":"output_text","text":"Hello!","annotations":[]}]}],"usage":{"output_tokens":2}}})" "\n\n"
            "data: [DONE]\n\n");
        std::string preview;
        auto result = RequestChat(server.baseUrl, ApiProtocol::Responses, wire, {}, {}, false, {},
            [&](auto const& event) { if (event.kind == StreamEventKind::TextDelta) preview += event.text; });
        expect(server.receivedRequests.load() == 1_i);
        expect(preview == "Hello" && PlainText(result.message) == "Hello!");
        expect(result.usage.outputTokens.value_or(0) == 2_u);
    };

    "agent HTTP retries transient failures before output and never replays a partial stream"_test = [] {
        using namespace folia::ai;
        using folia::platform::models::RequestChat;
        ModelRequest wire; wire.model = "fixture";
        wire.messages.push_back({MessageRole::User, {{ContentKind::Text, "hi"}}});
        Server recover("", 503, false, "text/event-stream", {}, 4096, {response}, {200});
        unsigned retries = 0;
        auto answer = RequestChat(recover.baseUrl, ApiProtocol::ChatCompletions, wire, {}, {}, false, {}, {}, [&](unsigned i) { retries = i; });
        expect(retries == 1_u && recover.receivedRequests.load() == 2_i);
        expect(PlainText(answer.message) == " hello");
        auto partial = response.substr(0, response.find("\n\n") + 2);
        Server interrupted(partial, 200, false, "text/event-stream", {}, 4096, {response});
        std::string received;
        expect(throws([&] { RequestChat(interrupted.baseUrl, ApiProtocol::ChatCompletions, wire, {}, {}, false, {},
            [&](auto const& e) { if (e.kind == StreamEventKind::TextDelta) received += e.text; }); }));
        expect(received == " hello" && interrupted.receivedRequests.load() == 1_i);
        Server denied("{}", 401, false, "application/json");
        expect(throws([&] { RequestChat(denied.baseUrl, ApiProtocol::ChatCompletions, wire, {}, {}, false, {}, {}); }));
        expect(denied.receivedRequests.load() == 1_i);
        std::stop_source stop;
        Server waiting("", 429);
        expect(throws([&] { RequestChat(waiting.baseUrl, ApiProtocol::ChatCompletions, wire, {}, stop.get_token(), false, {}, {},
            [&](unsigned) { stop.request_stop(); }); }));
        expect(waiting.receivedRequests.load() == 1_i);
    };

    "all protocols send one chronological document message with exact literal source"_test = [] {
        auto settings = LoadCompletionPromptSettings();
        settings.examples = {{"go ", "right", "<replace>left</replace>"}};
        const auto prefix = std::u32string_view(U"nearby context\n\nx_");
        const auto context = folia::completion::capture(std::u32string(prefix) + U"next\nmore", prefix.size());
        const auto prompt = folia::completion::make_prompt(context, settings, folia::completion::LineMode::SingleLine);
        for (const auto protocol : protocols) {
            Server server({}, 503);
            expect(throws([&] { (void)RequestCompletionHttp({true, server.baseUrl, "fixture", protocol}, prompt, {}, L"fixture-key"); }));
            auto body = server.request.substr(server.request.find("\r\n\r\n") + 4);
            auto json = winrt::Windows::Data::Json::JsonObject::Parse(winrt::to_hstring(body));
            expect(!json.HasKey(L"prompt_cache_options") && !body.contains("prompt_cache_breakpoint"));
            auto messages = json.GetNamedArray(protocol == Responses ? L"input" : L"messages");
            expect(messages.Size() == static_cast<unsigned>((protocol == AnthropicMessages ? 1 : 2) + prompt.examples.size() * 2));
            auto user = messages.GetObjectAt(messages.Size() - 1);
            expect(user.GetNamedString(L"role") == L"user");
            auto content = user.GetNamedValue(L"content");
            auto text = content.ValueType() == winrt::Windows::Data::Json::JsonValueType::String
                ? content.GetString() : content.GetArray().GetObjectAt(0).GetNamedString(L"text");
            expect(winrt::to_string(text) == settings.document_prefix + "nearby context\n\nx_"
                + settings.suffix_label + "<editable>next</editable>\nmore\n\nLine mode: single line");
            auto sampleAt = protocol == AnthropicMessages ? 0u : 1u;
            expect(messages.GetObjectAt(sampleAt).GetNamedString(L"role") == L"user");
            auto sampleReply = messages.GetObjectAt(sampleAt + 1);
            expect(sampleReply.GetNamedString(L"role") == L"assistant");
            auto replyContent = sampleReply.GetNamedValue(L"content");
            if (protocol == Responses) {
                expect(replyContent.ValueType() == winrt::Windows::Data::Json::JsonValueType::String);
                expect(content.GetArray().GetObjectAt(0).GetNamedString(L"type") == L"input_text");
            }
            auto replyText = replyContent.ValueType() == winrt::Windows::Data::Json::JsonValueType::String
                ? replyContent.GetString() : replyContent.GetArray().GetObjectAt(0).GetNamedString(L"text");
            expect(winrt::to_string(replyText) == prompt.examples[0].second);
        }
    };
    "explicit Responses cache marks stable context and preserves changing source in the same message"_test = [] {
        using winrt::Windows::Data::Json::JsonObject;
        auto captureRequest = [](folia::completion::Prompt const& prompt, ApiProtocol protocol) {
            Server server({}, 503);
            CompletionConfig config{true, server.baseUrl, "fixture", protocol};
            config.explicitPromptCache = true;
            expect(throws([&] { (void)RequestCompletionHttp(config, prompt, {}, L"fixture-key"); }));
            return server.request.substr(server.request.find("\r\n\r\n") + 4);
        };
        const auto before = U"Fixed earlier context.\n\nFirst line stays fixed.\n";
        auto promptFor = [&](std::u32string_view active) {
            auto source = std::u32string(before) + std::u32string(active) + U" next";
            return completion_tests::MakePrompt(folia::completion::capture(source, source.size() - 5, {}));
        };
        auto first = promptFor(U"x_");
        auto second = promptFor(U"x_{n");
        auto firstRequest = JsonObject::Parse(winrt::to_hstring(captureRequest(first, Responses)));
        auto secondRequest = JsonObject::Parse(winrt::to_hstring(captureRequest(second, Responses)));
        auto firstInput = firstRequest.GetNamedArray(L"input");
        auto secondInput = secondRequest.GetNamedArray(L"input");
        expect(firstInput.Size() == first.examples.size() * 2 + 2);
        expect(secondInput.Size() == firstInput.Size());
        for (unsigned index = 0; index + 1 < firstInput.Size(); ++index)
            expect(bool(firstInput.GetObjectAt(index).Stringify() == secondInput.GetObjectAt(index).Stringify()));
        auto parts = [](JsonObject const& request) {
            expect(request.GetNamedObject(L"prompt_cache_options").GetNamedString(L"mode") == L"explicit");
            auto input = request.GetNamedArray(L"input");
            auto user = input.GetObjectAt(input.Size() - 1);
            expect(user.GetNamedString(L"role") == L"user");
            auto content = user.GetNamedArray(L"content");
            expect(content.Size() == 2_u);
            return content;
        };
        auto a = parts(firstRequest);
        auto b = parts(secondRequest);
        expect(bool(a.GetObjectAt(0).Stringify() == b.GetObjectAt(0).Stringify()));
        expect(a.GetObjectAt(0).GetNamedObject(L"prompt_cache_breakpoint").GetNamedString(L"mode") == L"explicit");
        expect(a.GetObjectAt(0).GetNamedString(L"type") == L"input_text");
        expect(winrt::to_string(a.GetObjectAt(0).GetNamedString(L"text")) == first.stable_context);
        expect(winrt::to_string(a.GetObjectAt(1).GetNamedString(L"text")) == first.cursor_context);
        expect(winrt::to_string(b.GetObjectAt(1).GetNamedString(L"text")) == second.cursor_context);
        expect(first.cursor_context != second.cursor_context);
        expect(!a.GetObjectAt(1).HasKey(L"prompt_cache_breakpoint"));
        for (const auto protocol : {ChatCompletions, AnthropicMessages}) {
            auto other = captureRequest(first, protocol);
            expect(!other.contains("prompt_cache_options") && !other.contains("prompt_cache_breakpoint"));
        }
        first.stable_context.clear();
        auto withoutStableContext = captureRequest(first, Responses);
        expect(withoutStableContext.contains("prompt_cache_options") && !withoutStableContext.contains("prompt_cache_breakpoint"));
    };
    "completion timeout counts inactivity rather than total stream duration"_test = [] {
        const auto inactivity = std::chrono::milliseconds(400);
        std::string reasoning;
        for (int i = 0; i < 10; ++i)
            reasoning += R"(data: {"choices":[{"index":0,"delta":{"reasoning_content":"thinking"},"finish_reason":null}]})" "\n\n";
        Server server(reasoning + response, 200, false, "text/event-stream", std::chrono::milliseconds(60), 60);
        const auto begin = std::chrono::steady_clock::now();
        auto result = RequestCompletionHttp({true, server.baseUrl, "fixture", ChatCompletions}, completion_tests::MakePrompt({}), {}, L"fixture-key", inactivity);
        expect(bool(result.text == U" hello"));
        expect(std::chrono::steady_clock::now() - begin > inactivity * 2);
    };
    "completion terminal event completes without waiting for the connection to close"_test = [] {
        Server server(response, 200, true);
        const auto begin = std::chrono::steady_clock::now();
        auto result = RequestCompletionHttp({true, server.baseUrl, "fixture", ChatCompletions}, completion_tests::MakePrompt({}), {}, L"fixture-key", std::chrono::milliseconds(400));
        expect(bool(result.text == U" hello"));
        expect(std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));
    };
    "completion connection still times out when no response data arrives"_test = [] {
        Server server({}, 200, true);
        const auto begin = std::chrono::steady_clock::now();
        expect(throws([&] { (void)RequestCompletionHttp({true, server.baseUrl, "fixture", ChatCompletions}, completion_tests::MakePrompt({}), {}, L"fixture-key", std::chrono::milliseconds(200)); }));
        expect(std::chrono::steady_clock::now() - begin < std::chrono::seconds(1));
    };
    "completion model discovery does not require a selected model or valid generation budgets"_test = [] {
        for (const auto protocol : protocols) {
            Server server(R"({"data":[{"id":"fixture","effort":{"supported_levels":["low","high","max"]}}]})", 200, false, "application/json");
            auto endpoint = CatalogEndpoint(server.baseUrl + "/gateway/v2/?rev=1%2F2", protocol, false);
            auto models = DiscoverModels(endpoint, protocol, L"fixture-key", {});
            expect(models.size() == 1_u);
            expect(models[0].reasoningEfforts.empty());
            expect(server.request.starts_with("GET /gateway/v2/models?rev=1%2F2 HTTP/1.1\r\n"));
            expect(server.request.ends_with("\r\n\r\n"));
            expect(server.request.find(protocol == AnthropicMessages ? "x-api-key: fixture-key" : "Authorization: Bearer fixture-key") != std::string::npos);
        }
    };
    "completion paths depend on protocol and explicit base only for every hostname"_test = [] {
        for (auto host : {"https://api.deepseek.com", "https://api.example.com", "https://API.DEEPSEEK.COM:443"})
            for (auto prefix : {"", "/v1", "/anthropic", "/anthropic/v1"})
                for (const auto protocol : protocols) {
                    auto base = std::string(host) + prefix + "/?rev=2";
                    auto resolvedBase = std::string(host) + (std::string_view(prefix).empty() ? "/v1" : prefix);
                    expect(CatalogEndpoint(base, protocol, false) == resolvedBase + "/models?rev=2");
                    constexpr std::array<std::string_view, 3> paths{"/chat/completions", "/responses", "/messages"};
                    expect(Endpoint(base, protocol) == resolvedBase + std::string(paths[static_cast<std::size_t>(protocol)]) + "?rev=2");
                }
    };
    "provider full request URL is preserved and discovery has an independent route"_test = [] {
        const std::string address = "https://provider.example/custom/stream/?route=2";
        const std::string catalog = "https://provider.example/custom/models?route=2";
        expect(Endpoint(address, Responses, Route::Model, true) == address);
        expect(throws([&] { (void)CatalogEndpoint(address, Responses, true); }));
        expect(CatalogEndpoint(address, Responses, true, catalog) == catalog);
        expect(CatalogEndpoint("https://provider.example/api/responses?route=2", Responses, true)
            == "https://provider.example/api/models?route=2");
    };
    "completion model metadata cancellation releases a pending receive"_test = [] {
        Server server({}, 200, true, "application/json"); std::stop_source stop;
        auto result = std::async(std::launch::async, [&] {
            try { (void)DiscoverModels(CatalogEndpoint(server.baseUrl, ChatCompletions, false),
                ChatCompletions, L"fixture-key", stop.get_token()); }
            catch (std::exception const&) {} return true;
        });
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!server.received && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        expect(server.received.load()); stop.request_stop();
        expect(result.wait_for(std::chrono::milliseconds(1000)) == std::future_status::ready); expect(result.get());
    };
    "completion discovery follows declared pagination with encoded cursors and stable model identities"_test = [] {
        Server server(R"({"data":[{"id":"first"}],"has_more":true,"last_id":"model/a+b"})", 200, false,
            "application/json", {}, 37, {R"({"data":[{"id":"first"},{"id":"second","capabilities":{"effort":{"supported":true,"high":{"supported":true}}}}],"has_more":false})"});
        auto models = DiscoverModels(CatalogEndpoint(server.baseUrl + "/v1?rev=2", AnthropicMessages, false),
            AnthropicMessages, L"fixture-key", {});
        expect(models.size() == 2_u); expect(models[0].id == "first" && models[1].id == "second");
        expect(models[1].reasoningEfforts == std::vector<std::string>{"high"});
        expect(server.requests.size() == 2_u);
        expect(server.requests[1].starts_with("GET /v1/models?rev=2&after_id=model%2Fa%2Bb HTTP/1.1\r\n"));
        expect(server.requests[1].find("x-api-key: fixture-key") != std::string::npos);
    };
    "completion discovery rejects repeated pagination instead of looping"_test = [] {
        const auto page = R"({"data":[{"id":"a"}],"has_more":true,"last_id":"same"})";
        Server server(page, 200, false, "application/json", {}, 37, {page});
        expect(throws([&] { (void)DiscoverModels(CatalogEndpoint(server.baseUrl, AnthropicMessages, false),
            AnthropicMessages, L"fixture-key", {}); }));
        expect(server.requests.size() == 2_u);
    };
    "completion validates protocol reasoning choices and configurable request budgets"_test = [] {
        for (const auto protocol : protocols) {
            std::vector<std::string> efforts = protocol == AnthropicMessages ? std::vector<std::string>{"", "low", "medium", "high", "xhigh", "max"}
                : std::vector<std::string>{"", "none", "minimal", "low", "medium", "high", "xhigh", "max"};
            expect(!efforts.empty() && efforts.front().empty());
            for (auto const& effort : efforts) {
                CompletionConfig config{true, "https://service.example/v1", "fixture", protocol};
                config.reasoningEffort = effort; config.contextKB = 64; config.suggestionCharacters = 256;
                expect(ValidateCompletionConfig(config).empty());
            }
        }
        CompletionConfig config{true, "https://service.example", "fixture", AnthropicMessages};
        config.reasoningEffort = "custom_effort-2"; expect(ValidateCompletionConfig(config).empty());
        config.reasoningEffort = "bad value"; expect(!ValidateCompletionConfig(config).empty());
        config.reasoningEffort = ""; config.contextKB = 65; expect(!ValidateCompletionConfig(config).empty());
        config.contextKB = 7; config.suggestionCharacters = 513; expect(!ValidateCompletionConfig(config).empty());
        config.suggestionCharacters = 512; config.referenceDocumentCharacters = 100'001;
        expect(!ValidateCompletionConfig(config).empty());
    };
    "completion transport forwards reasoning effort and output limits for each protocol"_test = [] {
        for (const auto protocol : protocols) {
            Server server({}, 503);
            CompletionConfig config{true, server.baseUrl, "fixture", protocol};
            config.reasoningEffort = "custom_effort-2";
            config.suggestionCharacters = 64;
            config.modelOutputLimit = 8192;
            bool failed = false;
            try { (void)RequestCompletionHttp(config, completion_tests::MakePrompt({},
                folia::completion::make_budget(16000, config.suggestionCharacters)), {}, L""); }
            catch (std::exception const&) { failed = true; }
            expect(failed);
            auto field = protocol == ChatCompletions ? "\"reasoning_effort\":\"custom_effort-2\""
                : protocol == Responses ? "\"reasoning\":{\"effort\":\"custom_effort-2\"}" : "\"output_config\":{\"effort\":\"custom_effort-2\"}";
            expect(server.request.find(field) != std::string::npos);
            expect((server.request.find("\"reasoning_effort\"") != std::string::npos) == (protocol == ChatCompletions));
            expect((server.request.find("\"output_config\"") != std::string::npos) == (protocol == AnthropicMessages));
            expect(server.request.find(protocol == Responses ? "\"max_output_tokens\":8192" : "\"max_tokens\":8192") != std::string::npos);
            expect(server.request.find("at most 64 characters") != std::string::npos);
        }
    };
    "completion service default omits all effort fields on every protocol"_test = [] {
        for (const auto protocol : protocols) {
            Server server({}, 503);
            expect(throws([&] { (void)RequestCompletionHttp({true, server.baseUrl, "fixture", protocol},
                completion_tests::MakePrompt({}), {}, L"fixture-key"); }));
            for (auto field : {"\"reasoning_effort\"", "\"reasoning\"", "\"output_config\"", "\"thinking\""})
                expect(server.request.find(field) == std::string::npos);
        }
    };
    "completion transport preserves token-limit termination"_test = [] {
        auto limited = response; limited.replace(limited.find("stop"), 4, "length");
        Server server(limited);
        auto result = RequestCompletionHttp({true, server.baseUrl, "fixture", ChatCompletions}, completion_tests::MakePrompt({}), {}, L"");
        expect(result.truncated); expect(result.text == U" hello");
    };
    "completion base URL derives protocol paths and preserves base prefixes and queries"_test = [] {
        struct Example { std::string base, prefix, query; };
        for (auto example : {
            Example{"https://service.example", "https://service.example/v1", ""},
            Example{"https://service.example///", "https://service.example/v1", ""},
            Example{"https://service.example/v1/", "https://service.example/v1", ""},
            Example{"https://service.example/api/v2///?rev=a%2Fb", "https://service.example/api/v2", "?rev=a%2Fb"},
            Example{"https://service.example?rev=/x/", "https://service.example/v1", "?rev=/x/"},
            Example{"http://[::1]:8080/v1", "http://[::1]:8080/v1", ""}}) {
            std::array<std::string, 3> paths{"/chat/completions", "/responses", "/messages"};
            for (const auto protocol : protocols)
                expect(Endpoint(example.base, protocol) == example.prefix + paths[static_cast<std::size_t>(protocol)] + example.query);
        }
        for (auto base : {"", "https:///", "https://service.example/v1#fragment", "https://service.example/\n"})
            expect(!ValidateCompletionConfig({true, base, "fixture", ChatCompletions}).empty());
        expect(!ValidateCompletionConfig({true, "https://service.example", "fixture", static_cast<ApiProtocol>(3)}).empty());
    };
    "completion HTTP parses fragmented loopback response with bounded body"_test = [] {
        Server server(response);
        auto result = std::async(std::launch::async, [&] {
            return RequestCompletionHttp({true, server.baseUrl, "fixture", ChatCompletions}, completion_tests::MakePrompt({}), {}, L"fixture-key");
        });
        expect(result.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
        expect(result.get().text == U" hello");
        expect(server.request.starts_with("POST /v1/chat/completions HTTP/1.1\r\n"));
        expect(server.request.size() < 8192_u);
        expect(server.request.find("application/json") != std::string::npos);
        expect(server.request.find("\"max_tokens\":4096") != std::string::npos);
    };
    "completion HTTP uses the derived path for all three protocols"_test = [] {
        std::array<std::string, 3> paths{"/chat/completions", "/responses", "/messages"};
        for (const auto protocol : protocols) {
            Server server({}, 503);
            bool failed = false;
            try { (void)RequestCompletionHttp({true, server.baseUrl + "/gateway/v2/?rev=1%2F2", "fixture", protocol},
                completion_tests::MakePrompt({}), {}, L""); }
            catch (std::exception const& error) { failed = std::string(error.what()).find("503") != std::string::npos; }
            expect(failed);
            expect(server.request.starts_with("POST /gateway/v2" + paths[static_cast<std::size_t>(protocol)]
                + "?rev=1%2F2 HTTP/1.1\r\n"));
        }
    };
    "completion HTTP async cancellation completes before receive timeout"_test = [] {
        Server server({}, 200, true); std::stop_source stop;
        auto result = std::async(std::launch::async, [&] {
            try { (void)RequestCompletionHttp({true, server.baseUrl, "fixture", ChatCompletions}, completion_tests::MakePrompt({}), stop.get_token(), L""); }
            catch (std::exception const&) {} return true;
        });
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (!server.received && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
        expect(server.received.load()); stop.request_stop();
        expect(result.wait_for(std::chrono::milliseconds(1000)) == std::future_status::ready);
        expect(result.get());
    };
    "completion HTTP surfaces service errors without accepting a suggestion"_test = [] {
        Server server({}, 503);
        bool failed = false;
        try { (void)RequestCompletionHttp({true, server.baseUrl, "fixture", ChatCompletions}, completion_tests::MakePrompt({}), {}, L""); }
        catch (std::exception const& error) { failed = std::string(error.what()).find("503") != std::string::npos; }
        expect(failed);
        expect(!ValidateCompletionConfig({true, "http://localhost:80@remote.example/", "fixture", ChatCompletions}).empty());
        expect(!ValidateCompletionConfig({true, "http://remote.example/", "fixture", ChatCompletions}).empty());
    };
    "completion HTTP reports structured error details without echoing the response message"_test = [] {
        for (auto const& [body, expected] : std::array<std::pair<std::string, std::string>, 3>{
            std::pair{R"({"error":{"type":"invalid_request_error","code":"invalid_value","param":"input[2].content[0].type","message":"private fixture text"}})",
                " (type: invalid_request_error, code: invalid_value, param: input[2].content[0].type)"},
            std::pair{R"({"error":{"code":null,"param":"invalid field","message":"private fixture text"}})", ""},
            std::pair{std::string(8193, ' '), ""},
        }) {
            Server server(body, 400, false, "application/json");
            std::string error;
            try { (void)RequestCompletionHttp({true, server.baseUrl, "fixture", Responses}, completion_tests::MakePrompt({}), {}, L"fixture-key"); }
            catch (std::exception const& failure) { error = failure.what(); }
            expect(error == "Completion service returned HTTP 400" + expected);
        }
    };
};
}
