#include "hakoniwa/pdu/endpoint_container.hpp"
#include "hakoniwa/pdu/rpc/rpc_service_helper.hpp"
#include "hakoniwa/pdu/rpc/rpc_services_client.hpp"
#include <hako_srv_msgs/pdu_cpptype_conv_AddTwoIntsRequestPacket.hpp>
#include <hako_srv_msgs/pdu_cpptype_conv_AddTwoIntsResponsePacket.hpp>
#include <hako_srv_msgs/pdu_cpptype_conv_SystemControlRequestPacket.hpp>
#include <hako_srv_msgs/pdu_cpptype_conv_SystemControlResponsePacket.hpp>

#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

using namespace std::chrono_literals;
using namespace hakoniwa::pdu::rpc;
namespace fs = std::filesystem;
constexpr std::array<const char*, 4> services{"Service/Add", "Service/Add2", "Service/Add3", "Service/Opcode"};
constexpr const char* caller = "BridgeCaller_0";

void require(bool condition, const std::string& message)
{
    if (!condition) throw std::runtime_error(message);
}

class TcpClient {
public:
    TcpClient(const fs::path& directory, const std::string& node)
        : endpoints_(std::make_shared<hakoniwa::pdu::EndpointContainer>(node, (directory / "endpoints.json").string())),
          rpc_(node, caller, (directory / "rpc-client-services.json").string()) {}

    ~TcpClient() { stop(); }

    void start()
    {
        require(endpoints_->initialize() == HAKO_PDU_ERR_OK, "client endpoint init failed");
        require(rpc_.initialize_services(endpoints_), "client RPC init failed");
        require(endpoints_->start_all() == HAKO_PDU_ERR_OK, "client endpoint start failed");
        require(rpc_.start_all_services(), "client RPC start failed");
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!endpoints_->is_running_all()) {
            require(std::chrono::steady_clock::now() < deadline, "client connection timeout");
            std::this_thread::sleep_for(1ms);
        }
    }

    void stop()
    {
        (void)endpoints_->stop_all();
        rpc_.stop_all_services();
    }

    Hako_uint32 add(const std::string& service, Hako_int64 a, Hako_int64 b)
    {
        HakoRpcServiceServerTemplateType(AddTwoInts) wire;
        HakoCpp_AddTwoIntsRequest body{};
        body.a = a;
        body.b = b;
        PduData pdu;
        require(wire.set_request_body(rpc_, service, body, pdu), "build request failed: " + service);
        HakoCpp_AddTwoIntsRequestPacket packet{};
        require(hako::pdu::msgs::hako_srv_msgs::AddTwoIntsRequestPacket{}.pdu2cpp(
                    reinterpret_cast<char*>(pdu.data()), packet), "request decode failed");
        require(rpc_.call(service, pdu, 8'000'000), "call failed: " + service);
        return packet.header.request_id;
    }

    Hako_uint32 opcode(Hako_uint32 value)
    {
        HakoRpcServiceServerTemplateType(SystemControl) wire;
        HakoCpp_SystemControlRequest body{};
        body.opcode = value;
        PduData pdu;
        require(wire.set_request_body(rpc_, services[3], body, pdu), "build opcode failed");
        HakoCpp_SystemControlRequestPacket packet{};
        require(hako::pdu::msgs::hako_srv_msgs::SystemControlRequestPacket{}.pdu2cpp(
                    reinterpret_cast<char*>(pdu.data()), packet), "opcode decode failed");
        require(rpc_.call(services[3], pdu, 8'000'000), "call opcode failed");
        return packet.header.request_id;
    }

    void cancel(const std::string& service)
    {
        require(rpc_.send_cancel_request(service), "cancel failed: " + service);
    }

    RpcResponse wait_next(ClientEventType expected = ClientEventType::RESPONSE_IN)
    {
        const auto deadline = std::chrono::steady_clock::now() + 9s;
        while (std::chrono::steady_clock::now() < deadline) {
            std::string response_service;
            RpcResponse response;
            const auto event = rpc_.poll(response_service, response);
            if (event == ClientEventType::NONE) {
                std::this_thread::sleep_for(1ms);
                continue;
            }
            require(event == expected, "unexpected RPC event: " + response_service);
            require(response.header.service_name == response_service && response.header.client_name == caller,
                    "response identity mismatch: " + response_service);
            return response;
        }
        throw std::runtime_error("response wait timed out");
    }

    RpcResponse wait(const std::string& service, Hako_uint32 request_id,
                     ClientEventType expected = ClientEventType::RESPONSE_IN)
    {
        auto response = wait_next(expected);
        require(response.header.service_name == service && response.header.request_id == request_id,
                "wrong response for " + service);
        return response;
    }

    void expect_add(const std::string& service, Hako_uint32 request_id, Hako_int64 expected_sum,
                    bool canceled = false)
    {
        auto response = wait(service, request_id,
                             canceled ? ClientEventType::RESPONSE_CANCEL : ClientEventType::RESPONSE_IN);
        check_add_response(response, expected_sum, canceled);
    }

    void check_add_response(RpcResponse& response, Hako_int64 expected_sum, bool canceled = false)
    {
        HakoRpcServiceServerTemplateType(AddTwoInts) wire;
        HakoCpp_AddTwoIntsResponse body{};
        require(response.header.result_code == (canceled ? HAKO_SERVICE_RESULT_CODE_CANCELED : HAKO_SERVICE_RESULT_CODE_OK)
                && wire.get_response_body(response, body) && body.sum == expected_sum,
                "wrong Add response: " + response.header.service_name);
    }

    void expect_opcode(Hako_uint32 request_id, Hako_uint32 expected)
    {
        auto response = wait(services[3], request_id);
        HakoRpcServiceServerTemplateType(SystemControl) wire;
        HakoCpp_SystemControlResponse body{};
        require(response.header.result_code == HAKO_SERVICE_RESULT_CODE_OK
                && wire.get_response_body(response, body) && body.status_code == expected,
                "wrong Opcode response");
    }

    void clear_instances() { rpc_.clear_all_instances(); }

private:
    std::shared_ptr<hakoniwa::pdu::EndpointContainer> endpoints_;
    RpcServicesClient rpc_;
};

void wait_for_server(const fs::path& log, const std::string& marker)
{
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < deadline) {
        std::ifstream input(log);
        std::string line;
        while (std::getline(input, line)) if (line.find(marker) != std::string::npos) return;
        std::this_thread::sleep_for(1ms);
    }
    throw std::runtime_error("Timed out waiting for SHM server: " + marker);
}

void run(const fs::path& directory, bool shared)
{
    auto node = [shared](std::size_t index) { return shared ? std::string("ros") : "ros_" + std::to_string(index); };
    std::array<std::unique_ptr<TcpClient>, 4> clients;
    std::array<Hako_uint32, 4> ids{};
    for (std::size_t i = 0; i < clients.size(); ++i) {
        clients[i] = std::make_unique<TcpClient>(directory, node(i));
        clients[i]->start();
        // Send as soon as TCP connects, with no delay for mux session setup.
        ids[i] = i == 3 ? clients[i]->opcode(1) : clients[i]->add(services[i], 10 + i, 20);
    }
    for (std::size_t i = 0; i < 3; ++i) clients[i]->expect_add(services[i], ids[i], 30 + i + 1000 * i);
    clients[3]->expect_opcode(ids[3], 1);
    std::cout << "PASS four parallel services\n";

    if (shared) {
        // A single accepted TCP connection can also carry overlapping RPCs for different services.
        const auto add2 = clients[0]->add(services[1], 21, 30);
        const auto add3 = clients[0]->add(services[2], 42, 50);
        bool received_add2 = false;
        bool received_add3 = false;
        for (int i = 0; i < 2; ++i) {
            auto response = clients[0]->wait_next();
            if (response.header.service_name == services[1]) {
                require(!received_add2 && response.header.request_id == add2, "wrong Add2 identity");
                clients[0]->check_add_response(response, 1051);
                received_add2 = true;
            } else {
                require(!received_add3 && response.header.service_name == services[2]
                        && response.header.request_id == add3, "wrong Add3 identity");
                clients[0]->check_add_response(response, 2092);
                received_add3 = true;
            }
        }
        require(received_add2 && received_add3, "missing shared-connection response");
        std::cout << "PASS multiple services on the same connection\n";
    }

    const auto never = clients[0]->add(services[0], -1000, 9);
    Hako_uint32 queued = 0;
    if (shared) queued = clients[1]->add(services[0], 20, 22);
    const auto independent = clients[2]->add(services[2], 7, 8);
    clients[2]->expect_add(services[2], independent, 2015);
    clients[0]->cancel(services[0]);
    clients[0]->expect_add(services[0], never, -991, true);
    if (shared) clients[1]->expect_add(services[0], queued, 42);
    std::cout << "PASS independent service, cancel, queued request\n";

    if (shared) {
        // A is executing in Core. B must be canceled locally while it is waiting for A.
        const auto active = clients[0]->add(services[0], -1000, 33);
        wait_for_server(directory / "server.log", "SERVER request a=-1000 b=33");
        const auto canceled = clients[1]->add(services[0], 54321, 12345);
        const auto probe = clients[1]->opcode(1);
        clients[1]->expect_opcode(probe, 1);
        clients[1]->cancel(services[0]);
        const auto reply = clients[1]->wait(services[0], canceled, ClientEventType::RESPONSE_CANCEL);
        require(reply.header.status == HAKO_SERVICE_STATUS_DONE
                && reply.header.result_code == HAKO_SERVICE_RESULT_CODE_CANCELED,
                "queued request must complete locally as DONE / CANCELED");

        // The canceled session is reusable even before the active request has completed.
        const auto reuse = clients[1]->add(services[0], 5, 27);
        clients[0]->cancel(services[0]);
        clients[0]->expect_add(services[0], active, -967, true);
        clients[1]->expect_add(services[0], reuse, 32);
        std::ifstream log(directory / "server.log");
        require(log.is_open(), "Core server log unavailable");
        for (std::string line; std::getline(log, line);) {
            require(line.find("SERVER request a=54321 b=12345") == std::string::npos,
                    "canceled queued request reached Core");
        }
        std::cout << "PASS queued cancellation without executing in Core\n";
    }

    std::vector<std::unique_ptr<TcpClient>> disconnected;
    const auto reconnect = [&](std::size_t index) {
        clients[index]->stop();
        disconnected.push_back(std::move(clients[index]));
        clients[index] = std::make_unique<TcpClient>(directory, node(index));
        clients[index]->start();
    };
    if (shared) {
        // Both sessions use the same logical client name. Disconnect with a request in Core,
        // then reuse the name and request-ID sequence on a newly accepted connection.
        const auto old = clients[3]->add(services[0], -2000, 13);
        wait_for_server(directory / "server.log", "SERVER request a=-2000 b=13");
        reconnect(3);
        const auto next = clients[3]->add(services[0], 101, 9);
        require(old == next, "reconnect test must reuse the same request ID");
        clients[3]->expect_add(services[0], next, 110);
        std::cout << "PASS disconnect/reconnect without stale reply\n";

        // Fill the four-request bridge queue for Add, keeping one request active in Core.
        const auto held = clients[0]->add(services[0], -1000, 77);
        wait_for_server(directory / "server.log", "SERVER request a=-1000 b=77");
        std::array<Hako_uint32, 3> queued_ids{};
        for (std::size_t i = 1; i < clients.size(); ++i) {
            queued_ids[i - 1] = clients[i]->add(services[0], 100 * i, 77);
            // The independent request on the same socket follows Add and proves its admission was polled.
            const auto probe = clients[i]->opcode(1);
            clients[i]->expect_opcode(probe, 1);
        }
        reconnect(3);
        const auto overflow = clients[3]->add(services[0], 99, 1);
        const auto busy = clients[3]->wait(services[0], overflow);
        require(busy.header.status == HAKO_SERVICE_STATUS_ERROR
                && busy.header.result_code == HAKO_SERVICE_RESULT_CODE_BUSY,
                "full queue must return terminal ERROR / BUSY");
        clients[0]->cancel(services[0]);
        clients[0]->expect_add(services[0], held, -923, true);
        clients[1]->expect_add(services[0], queued_ids[0], 177);
        clients[2]->expect_add(services[0], queued_ids[1], 277);
        wait_for_server(directory / "server.log", "SERVER reply result=0 sum=377");
        const auto reuse = clients[3]->add(services[0], 99, 1);
        clients[3]->expect_add(services[0], reuse, 100);
        std::cout << "PASS full queue, terminal BUSY, and recovery\n";
    } else {
        reconnect(3);
        const auto next = clients[3]->opcode(1);
        clients[3]->expect_opcode(next, 1);
        std::cout << "PASS legacy port reconnect\n";
    }

    for (std::size_t i = 0; i < 3; ++i) {
        const auto request = clients[i]->add(services[i], 5, 6);
        clients[i]->expect_add(services[i], request, 11 + 1000 * i);
    }
    const auto opcode_request = clients[3]->opcode(0);
    clients[3]->expect_opcode(opcode_request, 0);
    std::cout << "PASS sequential reuse\n";

    for (auto& client : clients) client->stop();
    clients[0]->clear_instances();
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::cerr << "Usage: " << argv[0] << " <config-directory> <mux|four-port|four-port-mux>\n";
        return 2;
    }
    std::cout << std::unitbuf;
    try {
        run(argv[1], std::string_view(argv[2]) == "mux");
        std::cout << "PASS bridge " << argv[2] << "\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ERROR: " << error.what() << '\n';
        return 1;
    }
}
