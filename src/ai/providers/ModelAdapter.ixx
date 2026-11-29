export module folia.ai.providers:protocol;
import std;
import folia.ai.model;
import :sse;

export namespace folia::ai {
class IResponseDecoder {
  public:
    virtual ~IResponseDecoder() = default;
    virtual std::vector<StreamEvent> OnEvent(SseEvent const& event) = 0;
    virtual bool Complete() const noexcept = 0;
    // Missing terminal events or incomplete tool arguments fail closed.
    virtual ModelResult Finish() = 0;
};
Json BuildRequest(ApiProtocol protocol, ModelRequest const& request, ProviderRequestOptions = {});
using RequestHeaders = std::vector<std::pair<std::string, std::string>>;
RequestHeaders BuildHeaders(ApiProtocol protocol, std::string_view apiKey);
ModelResult ParseResponse(ApiProtocol protocol, Json const& response);
ModelCatalogPage ParseModelCatalogPage(std::string_view json, ApiProtocol protocol,
    ModelCatalogSchema = ModelCatalogSchema::Protocol);
std::unique_ptr<IResponseDecoder> CreateStreamDecoder(ApiProtocol protocol);
bool SupportsCacheBreakpoints(CacheDialect dialect, ApiProtocol protocol, std::string_view model,
                              bool explicitOptIn = false) noexcept;
} // namespace folia::ai
