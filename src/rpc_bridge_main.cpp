#include "rpc_bridge.hpp"

#include "hakoniwa/pdu/endpoint_container.hpp"
#include "hakoniwa/pdu/rpc/rpc_client_endpoint_impl.hpp"
#include "hakoniwa/pdu/rpc/rpc_server_endpoint_impl.hpp"
#include "hakoniwa/pdu/rpc/shm_rpc_client_endpoint.hpp"

#include <nlohmann/json.hpp>
#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <tuple>

namespace {

namespace fs = std::filesystem;
using nlohmann::json;
using hakoniwa::pdu::Endpoint;
using hakoniwa::pdu::EndpointContainer;
using namespace hakoniwa::pdu::rpc;

volatile std::sig_atomic_t stop_requested = 0;

void request_stop(int)
{
    stop_requested = 1;
}

json read_config(const fs::path& path)
{
    std::ifstream input(path);
    if (!input) throw std::runtime_error("Cannot open configuration: " + path.string());
    return json::parse(input);
}

struct EndpointSpec {
    fs::path path;
    HakoPduEndpointDirectionType direction = HAKO_PDU_ENDPOINT_DIRECTION_INOUT;
    std::size_t expected_clients = 0;
};

// The bridge opens only its ordinary endpoints; mux listeners own their own endpoints.
class BridgeEndpoints {
public:
    BridgeEndpoints(const fs::path& config_path, const std::string& node)
        : direct_(node, config_path.string())
    {
        const auto config = read_config(config_path);
        for (const auto& entry : config) {
            if (entry.at("nodeId") != node) continue;
            for (const auto& endpoint : entry.at("endpoints")) {
                const auto id = endpoint.at("id").get<std::string>();
                EndpointSpec spec;
                spec.path = (config_path.parent_path() / endpoint.at("config_path").get<std::string>()).lexically_normal();
                const auto direction = endpoint.value("direction", json{});
                if (direction == "in") spec.direction = HAKO_PDU_ENDPOINT_DIRECTION_IN;
                else if (direction == "out") spec.direction = HAKO_PDU_ENDPOINT_DIRECTION_OUT;

                const auto endpoint_config = read_config(spec.path);
                if (endpoint_config.contains("comm") && !endpoint_config.at("comm").is_null()) {
                    const auto comm_path = spec.path.parent_path() / endpoint_config.at("comm").get<std::string>();
                    const auto comm = read_config(comm_path);
                    if (comm.value("protocol", "") == "tcp" && comm.contains("expected_clients")) {
                        const auto count = comm.at("expected_clients").get<std::int64_t>();
                        if (count <= 0) throw std::runtime_error("Invalid mux expected_clients: " + id);
                        spec.expected_clients = static_cast<std::size_t>(count);
                    }
                }
                if (!specs_.emplace(id, std::move(spec)).second) {
                    throw std::runtime_error("Duplicate endpoint id: " + id);
                }
            }
            return;
        }
        throw std::runtime_error("No PDU endpoints configured for bridge node " + node);
    }

    ~BridgeEndpoints() { stop_all(); }

    const EndpointSpec& spec(const std::string& id) const
    {
        const auto found = specs_.find(id);
        if (found == specs_.end()) throw std::runtime_error("Missing PDU endpoint: " + id);
        return found->second;
    }

    std::shared_ptr<Endpoint> open(const std::string& id)
    {
        if (auto endpoint = direct_.ref(id)) return endpoint;
        const auto& config = spec(id);
        if (config.expected_clients) throw std::runtime_error("Mux requires a server route: " + id);
        auto endpoint = std::make_shared<Endpoint>(id, config.direction);
        if (endpoint->open(config.path.string()) != HAKO_PDU_ERR_OK) {
            (void)endpoint->close();
            throw std::runtime_error("Failed to open PDU endpoint: " + id);
        }
        direct_.add_opened_endpoint(id, endpoint);
        has_direct_endpoints_ = true;
        return endpoint;
    }

    void start_all()
    {
        if (has_direct_endpoints_ && direct_.start_all() != HAKO_PDU_ERR_OK) {
            throw std::runtime_error(direct_.last_error());
        }
    }

    void stop_all()
    {
        if (has_direct_endpoints_) {
            (void)direct_.stop_all();
            has_direct_endpoints_ = false;
        }
    }

private:
    std::map<std::string, EndpointSpec> specs_;
    EndpointContainer direct_;
    bool has_direct_endpoints_ = false;
};

struct Route {
    std::shared_ptr<IRpcServerEndpoint> server;
    std::shared_ptr<IRpcClientEndpoint> client;
    std::unique_ptr<RpcBridge> bridge;
    RpcServicesMuxServer* mux = nullptr;
};

struct MuxListener {
    std::unique_ptr<RpcServicesMuxServer> server;
    json definition;
};

std::size_t mux_pending_limit(const json& service, std::size_t connections)
{
    // maxClients in a bridge definition belongs to Core; the TCP client list is independent.
    const auto clients = service.value("dynamicClient", false)
        ? service.at("maxClients").get<std::size_t>() : service.at("clients").size();
    const auto count = std::max<std::size_t>(1, clients);
    if (connections > std::numeric_limits<std::size_t>::max() / count) {
        throw std::runtime_error("RPC bridge pending request limit overflow");
    }
    return connections * count;
}

int run(const fs::path& config_path, const std::string& node)
{
    const auto definition = read_config(config_path);
    const auto metadata_size = definition.value("pduMetaDataSize", 24);
    if (!definition.at("services").is_array()) throw std::runtime_error("Expected a services array");

    BridgeEndpoints endpoints(config_path.parent_path() / "endpoints.json", node);

    using AssetConfig = std::tuple<std::string, std::string, uint64_t>;
    std::optional<AssetConfig> asset_config;
    std::shared_ptr<ShmRpcAsset> asset;
    std::map<std::string, MuxListener> listeners;
    std::map<std::string, Route> routes;
    for (const auto& service : definition.at("services")) {
        const auto name = service.at("name").get<std::string>();
        const json* server_ref = nullptr;
        const json* outgoing = nullptr;
        auto incoming_service = service;
        incoming_service["clients"] = json::array();
        const auto server_specs = service.value("server_endpoints", json::array());
        const auto client_specs = service.value("clients", json::array());
        for (const auto& server : server_specs) {
            if (server.at("nodeId") != node) continue;
            if (server_ref) throw std::runtime_error("Duplicate bridge server for " + name);
            server_ref = &server;
        }
        for (const auto& client : client_specs) {
            const auto& ref = client.at("client_endpoint");
            if (ref.at("nodeId") == node) {
                if (outgoing) throw std::runtime_error("Duplicate bridge client for " + name);
                outgoing = &client;
            } else if (ref.value("protocol", "") != "shm") {
                incoming_service["clients"].push_back(client);
            }
        }
        if (!server_ref && !outgoing) continue;
        if (!server_ref || !outgoing || routes.contains(name)) {
            throw std::runtime_error("Expected one bridge server and one bridge client for " + name);
        }
        if (server_ref->value("protocol", "") == "shm") {
            throw std::runtime_error("SHM RPC server is not supported for " + name);
        }
        Route route;
        const auto server_id = server_ref->at("endpointId").get<std::string>();
        const auto& server_spec = endpoints.spec(server_id);
        if (server_spec.expected_clients) {
            auto [it, inserted] = listeners.try_emplace(server_id);
            auto& listener = it->second;
            if (inserted) {
                listener.server = std::make_unique<RpcServicesMuxServer>(
                    node, "RpcServerEndpointImpl", config_path.string(), server_spec.path.string(), 1000);
                listener.definition = {{"pduMetaDataSize", metadata_size}, {"services", json::array()}};
            }
            listener.definition["services"].push_back(incoming_service);
            route.mux = listener.server.get();
        } else {
            route.server = std::make_shared<RpcServerEndpointImpl>(name, 0, endpoints.open(server_id), nullptr);
            if (!route.server->initialize(incoming_service, metadata_size)) {
                throw std::runtime_error("Failed to initialize bridge server for " + name);
            }
        }

        const auto client_name = outgoing->at("name").get<std::string>();
        const auto& ref = outgoing->at("client_endpoint");
        if (ref.value("protocol", "") == "shm") {
            const auto step = ref.value("deltaTimeUsec", int64_t{1000});
            const auto asset_name = ref.at("assetName").get<std::string>();
            const auto core_config = ref.value("coreConfig", std::string{});
            if (asset_name.empty() || step <= 0) {
                throw std::runtime_error("SHM requires assetName and a positive deltaTimeUsec for " + name);
            }
            const AssetConfig requested{asset_name, core_config, static_cast<uint64_t>(step)};
            if (!asset) {
                asset_config = requested;
                asset = std::make_shared<ShmRpcAsset>(asset_name, core_config, config_path.string(), step);
            } else if (asset_config != requested) {
                throw std::runtime_error("All SHM routes must share the same asset configuration");
            }
            auto shm = std::make_shared<ShmRpcClientEndpoint>(name, client_name, step, asset);
            if (!shm->initialize_without_start(service, metadata_size)) {
                throw std::runtime_error("Failed to initialize bridge client for " + name);
            }
            route.client = std::move(shm);
        } else {
            route.client = std::make_shared<RpcClientEndpointImpl>(
                name, client_name, 0, endpoints.open(ref.at("endpointId").get<std::string>()), nullptr);
            if (!route.client->initialize(service, metadata_size)) {
                throw std::runtime_error("Failed to initialize bridge client for " + name);
            }
        }
        if (route.mux) {
            route.bridge = std::make_unique<RpcBridge>(
                *route.mux, *route.client, mux_pending_limit(incoming_service, server_spec.expected_clients));
        } else {
            route.bridge = std::make_unique<RpcBridge>(*route.server, *route.client);
        }
        routes.emplace(name, std::move(route));
    }
    if (routes.empty()) throw std::runtime_error("No services configured for bridge node " + node);

    for (auto& [id, listener] : listeners) {
        if (!listener.server->initialize(listener.definition)) {
            throw std::runtime_error("Failed to initialize bridge mux listener " + id);
        }
    }
    if (asset && !asset->start()) throw std::runtime_error("Failed to start bridge SHM asset");
    endpoints.start_all();
    for (auto& [id, listener] : listeners) {
        if (!listener.server->start()) throw std::runtime_error("Failed to start bridge mux listener " + id);
    }
    std::cout << "rpc-bridge ready: " << node << " (" << routes.size() << " services)" << std::endl;
    while (!stop_requested) {
        for (auto& [id, listener] : listeners) {
            // Service count bounds the ingress work per tick, leaving time for downstream replies.
            for (std::size_t i = 0; i < listener.definition["services"].size(); ++i) {
                RpcMuxRequest request;
                const auto event = listener.server->poll(request);
                if (event == ServerEventType::NONE) break;
                const auto route = routes.find(request.request.header.service_name);
                if (route != routes.end() && route->second.mux == listener.server.get()) {
                    route->second.bridge->receive(event, std::move(request));
                }
            }
        }
        for (auto& [name, route] : routes) route.bridge->poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (auto& [id, listener] : listeners) listener.server->stop();
    endpoints.stop_all();
    if (asset) asset->stop();
    for (const auto& [name, route] : routes) {
        if (auto client = std::dynamic_pointer_cast<RpcClientEndpointImpl>(route.client)) {
            client->clear_all_instances();
        }
    }
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    fs::path config_path;
    std::string node;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string option = argv[i];
        if (option == "--rpc-config") config_path = argv[i + 1];
        if (option == "--node") node = argv[i + 1];
    }
    if (argc != 5 || config_path.empty() || node.empty()) {
        std::cerr << "Usage: rpc-bridge --rpc-config <RPC definition> --node <bridge node id>\n";
        return 2;
    }
    std::signal(SIGINT, request_stop);
    std::signal(SIGTERM, request_stop);
    try {
        return run(fs::absolute(config_path), node);
    } catch (const std::exception& error) {
        std::cerr << "rpc-bridge: " << error.what() << '\n';
        return 1;
    }
}
