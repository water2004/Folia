module folia.ai.providers;
import std;

namespace folia::ai {

StreamResponse::StreamResponse(ApiProtocol protocol) : decoder_(CreateStreamDecoder(protocol)) {}

std::vector<StreamEvent> StreamResponse::Feed(std::string_view bytes) {
    if (finished_)
        throw ProtocolError("Stream is already finished");
    if (Complete()) return {};
    std::vector<StreamEvent> output;
    for (auto const& event : parser_.Feed(bytes)) {
        auto decoded = decoder_->OnEvent(event);
        output.insert(output.end(), std::make_move_iterator(decoded.begin()),
                      std::make_move_iterator(decoded.end()));
        // A transport read may also include all or part of a trailing [DONE].
        // Stop at the same event regardless of how the network split the data.
        if (Complete()) break;
    }
    return output;
}

ModelResult StreamResponse::Finish() {
    if (finished_)
        throw ProtocolError("Stream is already finished");
    finished_ = true;
    if (!Complete()) parser_.Finish();
    return decoder_->Finish();
}

} // namespace folia::ai
