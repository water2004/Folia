module folia.ai.providers;
import std;
import :dispatch;
import :responses;

namespace folia::ai {
using namespace responses;

ModelResult ParseResponsesResponse(Json const& response) {
    return ParseTerminal(response);
}
} // namespace folia::ai
