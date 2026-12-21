#include "rpc_bridge.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <utility>

namespace hakoniwa::pdu::rpc {
namespace {

using RequestHeader = hako::pdu::msgs::hako_srv_msgs::ServiceRequestHeader;
using ResponseHeader = hako::pdu::msgs::hako_srv_msgs::ServiceResponseHeader;

template<class WireHeader, class Converter, class Header>
bool replace_header(PduData& pdu, Header& header)
{
    constexpr size_t base_off = HAKO_PDU_META_DATA_SIZE();
    constexpr size_t aligned_header_size = HAKO_ALIGN_SIZE(sizeof(WireHeader), HAKO_ALIGNMENT_SIZE);
    std::array<char, base_off + aligned_header_size> encoded_header;
    // Only the scratch buffer needs alignment. A compact body may follow the header immediately.
    if (pdu.size() < base_off + sizeof(WireHeader)
        || pdu.size() > static_cast<size_t>(std::numeric_limits<int>::max())) return false;
    HakoPduMetaDataType metadata{};
    std::memcpy(&metadata, pdu.data(), sizeof(metadata));
    if (metadata.base_off != base_off
        || Converter{}.cpp2pdu(header, encoded_header.data(), encoded_header.size()) < 0) return false;
    // The standalone encoder writes metadata and trailing padding. Copy only the embedded header.
    std::memcpy(pdu.data() + base_off, encoded_header.data() + base_off, sizeof(WireHeader));
    return true;
}

} // namespace

RpcBridge::RpcBridge(IRpcServerEndpoint& server, IRpcClientEndpoint& client)
    : server_(&server), client_(client)
{
}

RpcBridge::RpcBridge(RpcServicesMuxServer& server, IRpcClientEndpoint& client, std::size_t max_pending)
    : mux_server_(&server), client_(client), max_pending_(max_pending)
{
}

void RpcBridge::poll()
{
    if (server_) {
        RpcRequest request{};
        const auto event = server_->poll(request);
        receive(event, {0, std::move(request)});
    }
    if (outgoing_id_) receive_response();
    if (!outgoing_id_ && !pending_.empty()) forward_request();
    if (outgoing_id_) {
        auto& active = pending_.front();
        if (active.cancel_requested && !active.cancel_sent) {
            active.cancel_sent = client_.send_cancel_request();
        }
    }
}

void RpcBridge::receive(ServerEventType event, RpcMuxRequest request)
{
    if (event == ServerEventType::NONE) return;

    const auto& header = request.request.header;
    const auto found = std::find_if(pending_.begin(), pending_.end(), [&](const auto& pending) {
        return pending.incoming.connection_id == request.connection_id
            && pending.incoming.request.header.client_name == header.client_name;
    });
    if (event == ServerEventType::REQUEST_CANCEL) {
        if (found == pending_.end() || found->incoming.request.header.request_id != header.request_id) return;
        if (outgoing_id_ && found == pending_.begin()) {
            found->cancel_requested = true;
        } else {
            // The request is still owned by the bridge. Complete its cancellation locally.
            auto canceled = std::move(found->incoming);
            pending_.erase(found);
            reply_with_result(canceled, HAKO_SERVICE_RESULT_CODE_CANCELED, HAKO_SERVICE_STATUS_DONE);
        }
    } else if (found != pending_.end()) {
        reply_with_result(request, HAKO_SERVICE_RESULT_CODE_BUSY, HAKO_SERVICE_STATUS_DOING);
    } else if (max_pending_ > 0 && pending_.size() >= max_pending_) {
        // This request was admitted by its session's server, so finish it and release that state.
        reply_with_result(request, HAKO_SERVICE_RESULT_CODE_BUSY);
    } else {
        pending_.push_back({std::move(request)});
    }
}

void RpcBridge::forward_request()
{
    auto& incoming = pending_.front().incoming;
    auto& request = incoming.request;
    PduData header_buffer;
    HakoCpp_ServiceRequestHeader outgoing{};
    client_.create_request_buffer(HAKO_SERVICE_OPERATION_CODE_REQUEST, false, header_buffer);
    if (!header_buffer.empty()
        && RequestHeader{}.pdu2cpp(reinterpret_cast<char*>(header_buffer.data()), outgoing)
        && replace_header<Hako_ServiceRequestHeader, RequestHeader>(request.pdu, outgoing)
        && client_.call(request.pdu, 0)) {
        outgoing_id_ = outgoing.request_id;
        request.pdu.clear();
        return;
    }
    reply_with_result(incoming, HAKO_SERVICE_RESULT_CODE_ERROR);
    pending_.pop_front();
}

void RpcBridge::receive_response()
{
    RpcResponse response{};
    const auto event = client_.poll(response);
    if (event != ClientEventType::RESPONSE_IN && event != ClientEventType::RESPONSE_CANCEL) return;
    auto& header = response.header;
    if (header.request_id != *outgoing_id_ || header.client_name != client_.get_client_name()
        || header.service_name != client_.get_service_name() || is_interim_response(header.status, header.result_code)) return;

    const auto& active = pending_.front();
    const auto& original = active.incoming.request.header;
    header.request_id = original.request_id;
    header.client_name = original.client_name;
    header.service_name = original.service_name;
    if (!replace_header<Hako_ServiceResponseHeader, ResponseHeader>(response.pdu, header)) {
        reply_with_result(active.incoming, HAKO_SERVICE_RESULT_CODE_ERROR);
    } else {
        send_reply(active.incoming, response.pdu,
                   active.cancel_requested && header.result_code == HAKO_SERVICE_RESULT_CODE_CANCELED);
    }
    pending_.pop_front();
    outgoing_id_.reset();
}

void RpcBridge::send_reply(const RpcMuxRequest& request, const PduData& pdu, bool canceled)
{
    if (mux_server_) {
        if (canceled) mux_server_->send_cancel_reply(request, pdu);
        else mux_server_->send_reply(request, pdu);
    } else if (canceled) {
        server_->send_cancel_reply(request.request.header.client_name, pdu);
    } else {
        server_->send_reply(request.request.header.client_name, pdu);
    }
}

void RpcBridge::reply_with_result(const RpcMuxRequest& request, Hako_int32 result, Hako_uint8 status)
{
    PduData reply;
    if (mux_server_) {
        if (!mux_server_->create_reply_buffer(request, status, result, reply)) return;
    } else {
        server_->create_reply_buffer(request.request.header, status, result, reply);
    }
    send_reply(request, reply, result == HAKO_SERVICE_RESULT_CODE_CANCELED);
}

} // namespace hakoniwa::pdu::rpc
