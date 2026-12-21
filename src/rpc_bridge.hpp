#pragma once

#include "hakoniwa/pdu/rpc/rpc_client_endpoint.hpp"
#include "hakoniwa/pdu/rpc/rpc_server_endpoint.hpp"
#include "hakoniwa/pdu/rpc/rpc_services_mux_server.hpp"

#include <deque>
#include <optional>

namespace hakoniwa::pdu::rpc {

class RpcBridge {
public:
    RpcBridge(IRpcServerEndpoint& server, IRpcClientEndpoint& client);
    RpcBridge(RpcServicesMuxServer& server, IRpcClientEndpoint& client, std::size_t max_pending);
    // A shared listener is polled once by its owner and dispatches requests here by service name.
    void receive(ServerEventType event, RpcMuxRequest request);
    void poll();

private:
    struct PendingRequest {
        RpcMuxRequest incoming;
        bool cancel_requested = false;
        bool cancel_sent = false;
    };

    void receive_response();
    void forward_request();
    void send_reply(const RpcMuxRequest& request, const PduData& pdu, bool canceled);
    void reply_with_result(const RpcMuxRequest& request, Hako_int32 result,
                           Hako_uint8 status = HAKO_SERVICE_STATUS_ERROR);

    IRpcServerEndpoint* server_ = nullptr;
    RpcServicesMuxServer* mux_server_ = nullptr;
    IRpcClientEndpoint& client_;
    std::size_t max_pending_ = 0;
    std::deque<PendingRequest> pending_;
    // The configured downstream client can carry one request at a time.
    std::optional<Hako_uint32> outgoing_id_;
};

} // namespace hakoniwa::pdu::rpc
