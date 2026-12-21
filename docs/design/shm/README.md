# SHM RPC Endpoints (hakoniwa-core-pro services)

Status: design, 2026-11-26 (rev. 2). Tracks hakoniwalab/hakoniwa-pdu-rpc#85.

## 1. Goal

Make hakoniwa-core-pro RPC services (shared memory) reachable through
hakoniwa-pdu-rpc, in both directions, with the existing PDU-RPC API and the
existing RPC definition files:

- ROS 2 → Hakoniwa: ROS 2 users call Hakoniwa services — for example
  hakoniwa-robot-runtime's `CarService/AckermannStep/<car>`,
  `PersonService/PersonStep/<person>` and, later, robot-arm services — through
  hakoniwa-pdu-ros.
- Hakoniwa → ROS 2 (later): Hakoniwa assets call a service implemented on the
  PDU-RPC side (for example a ROS 2 service exposed by hakoniwa-pdu-ros).

## 2. Decisions

| # | Decision | Why |
|---|---|---|
| D1 | **SHM is an endpoint protocol of PDU-RPC.** `ShmRpcServerEndpoint` (implements `IRpcServerEndpoint`) and `ShmRpcClientEndpoint` (implements `IRpcClientEndpoint`) are added to the hakoniwa-pdu-rpc library, selected by `"protocol": "shm"` in the endpoint configuration, next to `tcp` / `tcp_mux` | Applications and the RPC definition files stay as they are; only an endpoint's protocol changes |
| D2 | The SHM endpoints do **not** go through hakoniwa-pdu-endpoint, on every entry: the C++ API, the C API (`hako_pdu_rpc_client_create` and the server create) and the Python cffi binding. With `shm`, no `EndpointContainer` is built and no pdu-endpoint configuration is read; a pdu-endpoint container is built only for the non-shm endpoints of the same process (decided 2026-11-26 after S3 step 1) | The Endpoint package is a PDU pub/sub transport. RPC semantics (request, reply, cancel, BUSY, progress) belong to core-pro's service protocol, so the SHM endpoints talk to core-pro's service API directly |
| D3 | **Dependency on core-pro by a build option**, linked dynamically in the ordinary way (`.so` / `.dylib` / `.dll`), **no `dlopen`**. CMake option `HAKO_PDU_RPC_ENABLE_SHM` (default `OFF`): `OFF` builds without core-pro and rejects protocol `shm` with a clear message; `ON` links the core-pro shared libraries | hakoniwa-pdu-rpc keeps building without core-pro by default; with SHM the OS loader resolves core-pro. A thin function table (`CoreProServiceApi`) remains only as a seam for tests (fake core-pro) |
| D4 | **A generic RPC bridge, wired by the existing RPC definition file** (section 6). The bridge connects, per service, the endpoint where it is a server to the endpoint where it is a client; both protocols come from the configuration | Like hakoniwa-pdu-bridge-core does for topics, but with RPC semantics instead of topic transfer policies (ticker / throttle / immediate do not fit RPC). One bridge covers tcp→shm (docker-host), shm→tcp (Hakoniwa → ROS), tcp→tcp |
| D5 | **One class library everywhere**: hakoniwa-pdu-ros (through `libhakoniwa_pdu_rpc`), the RPC bridge and any other PDU-RPC application use the same SHM endpoints, with the same threading and locking | One implementation, one set of tests |
| D6 | **Hakoniwa time runs on its own asset thread** (core-pro polling-asset loop: `get_event`, time advanced with `notify_simtime`), separated from the RPC side's real time (section 4) | A process that waits for a reply must never hold Hakoniwa time; otherwise a lockstep service deadlocks (seen in hakoniwa-robot-runtime stage P2) |
| D7 | **All core-pro calls happen on the asset thread only** | core-pro reuses one request and one response buffer per client / server; calls from two threads would race |
| D8 | Client endpoint first, server endpoint next (stages, section 10) | ROS 2 → Hakoniwa is the direction needed now |

## 3. Routes

```text
docker-only (ROS 2 and Hakoniwa on the same Linux / in one container)

  ROS 2 client -> hakoniwa-pdu-ros -> PDU-RPC client endpoint (shm)
               -> core-pro service -> server (e.g. Robot Runtime)

docker-host (ROS 2 in Docker, Hakoniwa on the host, e.g. macOS)

  [Docker] ROS 2 client -> hakoniwa-pdu-ros -> PDU-RPC client endpoint (tcp)
                                                    | TCP
  [Host]   RPC bridge:  server endpoint (tcp) -> client endpoint (shm)
                                                    -> core-pro service -> server

Hakoniwa -> ROS 2 (later)

  Hakoniwa asset (core-pro client) -> core-pro service
           -> RPC bridge: server endpoint (shm) -> client endpoint (tcp)
           -> hakoniwa-pdu-ros (PDU-RPC server) -> ROS 2 service
```

core-pro's shared memory (the mmap file) is visible only inside one OS. Docker
on macOS runs in a Linux VM, so the host's mmap is out of reach and the
docker-host route crosses the boundary over TCP.

## 4. Classes, threads and locking

```text
IRpcClientEndpoint ─┬─ RpcClientEndpointImpl     existing (tcp, tcp_mux, ... over hakoniwa-pdu-endpoint)
                    └─ ShmRpcClientEndpoint      new, protocol "shm": core-pro service client
IRpcServerEndpoint ─┬─ RpcServerEndpointImpl     existing
                    └─ ShmRpcServerEndpoint      new, protocol "shm": core-pro service server
                              │ both use
                              ▼
                        ShmRpcAsset              one per process: registers the Hakoniwa asset,
                              │                  runs the asset thread, owns the mailboxes
                              ▼
                        CoreProServiceApi        thin function table over core-pro's C API (test seam)
```

```text
RPC side (real time)                          Asset thread (Hakoniwa time, polling-asset loop)
------------------------------------          ------------------------------------------------
client endpoint                               every Hakoniwa step:
  call(): copy request into the outbox          client side:
  poll(): read the inbox                          - queued request -> get_request_buffer, copy, call_request
  send_cancel_request(): set cancel flag          - pending cancel -> cancel_request, retried every step
                                                    until core-pro accepts it
server endpoint                                   - busy client    -> client_poll; RESPONSE_IN / CANCEL_DONE /
  poll(): read the inbox (requests, cancels)        TIMEOUT -> copy the reply into the inbox
  send_reply / send_cancel_reply: copy the      server side:
    reply into the outbox                         - server_poll; REQUEST_IN / REQUEST_CANCEL -> copy into the inbox
                                                  - queued reply -> get_response_buffer, copy body, put_response
                                                - advance its own time (get_worldtime / notify_simtime);
                                                  never waits for a reply
        └──── per-endpoint mailbox: outbox + inbox, one mutex ────┘
```

- **Mailbox**: one per endpoint, one mutex. Data is copied in and out under the
  lock; nothing else is done under the lock (copy inside, convert outside).
- **The asset thread never waits for a reply.** It advances its own time every
  step and never holds world time. A lockstep service (Robot Runtime) holds the
  world time itself until its requests arrive; the asset thread then simply
  cannot run ahead of world time.
- **Cancel is retried until core-pro accepts it.** core-pro writes a cancel into
  the same channel as the request and refuses it while the server has not read
  the previous request yet; the client stays DOING, so retrying on a later step
  is allowed. The endpoint keeps the cancel as `none -> pending -> sent` and
  retries every step (found in S2, round 4). Each refusal prints
  `ERROR: put_request() failed` from core-pro; during a retry this is expected,
  not a failure. A failed first request send is reported to the RPC side as an
  error.
- **The RPC side never touches core-pro.** Real-time timeouts stay with the
  caller, as today.
- The asset thread uses core-pro's **polling** asset API, not the callback API
  (`hako_asset_register` / `hako_asset_start` / `hako_asset_usleep` block and
  belong to callback assets). Order, following core-pro `examples/service_polling`:
  `hakoniwa_asset_init` → `hakoniwa_simevent_init` → `hakoniwa_asset_register_polling`
  → `hako_asset_service_initialize` while the simulation is Stopped → loop on
  `hakoniwa_asset_get_event` (start, stop, reset) → once running, wait for
  `is_pdu_created` before `client_create` → each step advance time with
  `notify_simtime`, bounded by `get_worldtime`. On reset, in-flight requests are
  dropped and reported as errors to the RPC side, and the asset time returns to 0.

## 5. Endpoint configuration

An SHM client endpoint is configured **in the RPC definition file**, on the
client's `client_endpoint` (changed in S3, 2026-11-26: it used to be a
pdu-endpoint comm file; since D2 forbids pdu-endpoint for shm, no endpoint
configuration file is read for shm):

```json
"clients": [
  { "name": "pdu-ros-Car-1",
    "client_endpoint": {
      "nodeId": "pdu-ros",
      "protocol": "shm",
      "assetName": "pdu-ros-shm",
      "deltaTimeUsec": 1000,
      "coreConfig": "/path/to/cpp_core_config.json" } }
]
```

- `protocol: "shm"` selects the SHM endpoint; without it, `endpointId` names a
  pdu-endpoint endpoint as before (tcp and the other protocols), and only then
  is the pdu-endpoint configuration read.
- `assetName`: the Hakoniwa asset this process registers as. One asset per
  process; every SHM endpoint in the process shares it.
- `deltaTimeUsec`: the asset thread's step.
- `coreConfig` (optional): core-pro's configuration; otherwise taken from the
  environment (`HAKO_CONFIG_PATH`).
- The C API and the Python binding accept an empty pdu-endpoint configuration
  path when every endpoint of the node is shm.

**One RPC definition file** (decided 2026-11-26). core-pro's service loader
(`hako_pro_data_service.cpp`) reads only `pduMetaDataSize` and
`services[].name / type / maxClients / pduSize` and ignores every other key, so
the PDU-RPC RPC definition file is a superset of core-pro's `service.json`. The
SHM endpoints pass the same file they loaded to `hako_asset_service_initialize`;
no separate core-pro service file is needed. Robot Runtime's
`tools/gen_rpc_service_config.py` can emit the PDU-RPC file by adding the wiring
(`server_endpoints`, `clients`).

`maxClients` means the number of client channel pairs core-pro creates. With a
bridge, core-pro sees the bridge as one client: wire each bridged service so
that the bridge's shm client endpoint is the service's core-pro client.

## 6. RPC bridge (wired by the RPC definition file)

The bridge reads the existing RPC definition file. For each service, the
bridge's node appears once in `server_endpoints` (where callers reach it) and
once in `clients[].client_endpoint` (where it calls the real server):

```json
{
  "pduMetaDataSize": 24,
  "services": [
    {
      "name": "CarService/AckermannStep/Car-1",
      "type": "hako_srv_msgs/AckermannStep",
      "maxClients": 1,
      "pduSize": { "server": { "baseSize": 320, "heapSize": 0 },
                   "client": { "baseSize": 408, "heapSize": 0 } },
      "server_endpoints": [ { "nodeId": "rpc-bridge", "endpointId": "tcp-from-docker" } ],
      "clients": [
        { "name": "hakoniwa_pdu_ros_car_1_0", "requestChannelId": 0, "responseChannelId": 1,
          "client_endpoint": { "nodeId": "pdu-ros", "endpointId": "tcp-to-host" } },
        { "name": "BridgeClient",
          "client_endpoint": { "nodeId": "rpc-bridge", "protocol": "shm",
                               "assetName": "RpcBridgeShm", "deltaTimeUsec": 1000,
                               "coreConfig": "/path/to/cpp_core_config.json" } }
      ]
    }
  ]
}
```

Run it as `rpc-bridge --rpc-config <this file> --node rpc-bridge`. The first
client entry is the caller (the ROS side, with its request and response channel
ids); the second is the bridge's own shm client in the §5 form. The bridge looks
`tcp-from-docker` up in the `endpoints.json` next to the RPC definition file.
Core-pro and the bridge read the same RPC definition; `maxClients: 1` counts
the bridge's one registered Core client.

There are two supported TCP transport layouts:

- A separate ordinary Endpoint per service, with `protocol: tcp`,
  `direction: inout`, `role: server` and its own `local` port. This preserves
  the original four-port topology.
- A shared Endpoint ID and TCP listening port for multiple services. Use the
  mux transport that the PDU-RPC service config generator emits, for example:

  ```json
  {
    "protocol": "tcp",
    "name": "tcp-from-docker",
    "direction": "inout",
    "comm_raw_version": "v2",
    "local": { "address": "127.0.0.1", "port": 54000 },
    "expected_clients": 4
  }
  ```

  All four `server_endpoints` entries refer to `tcp-from-docker`. The presence
  of `expected_clients` selects mux reception, including configurations that
  also specify `role: server`. The bridge
  creates one `RpcServicesMuxServer` for that endpoint, with a per-session RPC
  server exposing the services assigned to the listener. Each service still
  has its own Core SHM client; the listener dispatches on `service_name` and
  the bridge remembers the original connection, client name and request ID
  for the reply. The Endpoint dependency must provide
  `EndpointCommMultiplexer::take_opened_endpoints()` so the RPC server can
  register callbacks and PDU definitions before incoming bytes are read.

For a shared listener, `expected_clients` bounds the number of active RPC
connections. An additional connection is closed when all slots are occupied.
Multiple services can use a single connection, and separate connections can
use the same logical client name and request ID. The bridge retains at most
`expected_clients` × the number of configured incoming client slots per
service (or its dynamic client limit), including the one request currently
forwarded to Core. A further request receives a terminal `ERROR / BUSY` reply.
A request canceled before forwarding is removed from this queue immediately
and the bridge returns a terminal `DONE / CANCELED` reply to its session.
A disconnected session cannot receive a reply, even if a new connection uses
the same client name and request ID. Requests already admitted by the bridge
remain queued or in progress until a cancellation or Core completion;
disconnecting alone does not cancel an operation. Other services
have independent queues and can continue while a service is busy.

The receive callbacks in `RpcServerEndpointImpl` maintain a separate queue of
incoming frames awaiting RPC polling. Its size is currently unbounded. The
bridge limit applies to admitted requests after the RPC server emits a request
event. Handling sustained ingress overload, including preserving cancel
delivery while applying backpressure, remains a separate transport concern.

The reverse direction (shm in, tcp out) uses the same wiring with the two sides
swapped, once the shm server endpoint exists (S5 in §10). The bridge itself knows no protocol and no
time. Unlike hakoniwa-pdu-bridge-core, whose transfer policies (ticker,
throttle) are timed and therefore need a time source (Hakoniwa time or real
time), the RPC bridge is event-driven: a request, reply or cancel arrives and is
forwarded. Every clock stays inside an endpoint (tcp: the existing
`ITimeSource`; shm: the asset thread's Hakoniwa time); the bridge's poll loop
only paces itself. It applies the forwarding rules:

| Rule | Bridge behaviour |
|---|---|
| One request in, one request out | an admitted request is forwarded once unless canceled before dispatch; new requests that exceed the mux queue limit receive BUSY |
| Request identity | the bridge keeps the mapping from the incoming request to the outgoing one and sends the reply back to the right caller |
| Cancel | a queued request is removed and answered locally with DONE / CANCELED; cancellation of a dispatched request is forwarded to the client side |
| One outstanding request per client | a second request while one is in progress is answered BUSY on the server side, not forwarded |
| Timeouts | owned by the original caller, in the caller's clock (real time for ROS). The bridge **never times out on its own** and forwards requests to the other side **with no deadline**; passing the caller's timeout on would mix clocks (a real-time 2 s would become 2 s of Hakoniwa time on the shm side). A cancel from the caller completes locally for a queued request or is forwarded for a dispatched request |
| Interim replies (BUSY, progress) | never end a request (hakoniwa-core-pro#123) |

With `HAKO_PDU_RPC_ENABLE_SHM=ON` and tests enabled, run the TCP/SHM
integration tests for both layouts:

```sh
ctest --test-dir build -R 'hakoniwa_pdu_rpc_bridge_.*_integration' --output-on-failure
```

## 7. Message mapping

PDU-RPC and core-pro use the same generated headers from hakoniwa-pdu-registry
(`HakoCpp_ServiceRequestHeader`, `HakoCpp_ServiceResponseHeader`), the same
status and result-code values and the same body layout, so bodies pass through
unchanged (#85, "Facts checked"). core-pro writes its own request id and client
name into the request header; the SHM endpoints keep the mapping between the
PDU-RPC request id and the Core one. Both sides must use the same
hakoniwa-pdu-registry revision.

## 8. Known constraint: one client at a time per Core service

core-pro's service server reads only the current client's channel and moves to
the next client only after it sends the final reply (round-robin;
hakoniwalab/hakoniwa-core-pro#115). When several clients (shm endpoints or
direct Core clients) share one server, a client that does not send its request
holds up the others: their requests stay unread. Found in S2 (the compare
test deadlocked when the clients called out of client-id order). Kept as a
constraint (Mori, 2026-11-26): with several clients on one service, call in
client-id order, or give each caller its own service. The bridge (section 6)
is one client per service, so it is not affected.

## 9. Open points

No open points remain for stages S1–S5.

Decided on 2026-11-26:

- Asset thread = core-pro polling-asset loop (`get_event`, `notify_simtime`; corrected after S2, the callback API's `hako_asset_usleep` blocks); core-pro linked dynamically by a build
  option (no `dlopen`).
- The bridge is a generic RPC bridge in hakoniwa-pdu-rpc wired by the RPC
  definition file, not a part of hakoniwa-pdu-bridge-core (its topic transfer
  policies do not fit RPC).
- (O1) One RPC definition file for PDU-RPC and core-pro (section 5).
- (O2) The bridge executable is **`rpc-bridge`** in hakoniwa-pdu-rpc, started as
  `rpc-bridge --rpc-config <RPC definition file> --node <bridge node id>`. It
  pairs, per service, the endpoint where that node is a server with the one where
  it is a client. One process per definition file; the launcher starts it next to
  hakoniwa-pdu-bridge-core (topics) with one more asset entry.
- The bridge has no time of its own and never times out (section 6).
- (O3) **Out of scope: actions and progress.** core-pro has service progress
  (DOING with a percentage) but no actions; PDU-RPC has actions (goal,
  feedback, result) but its services carry no progress and treat long work as
  an action, not as a slow service. So SHM endpoints and `rpc-bridge` carry
  services only: the SHM client asks for no progress (poll interval 0) and treats
  an interim DOING only as "not finished", without surfacing it. Actions stay on
  the existing transports (tcp). When a Hakoniwa service needs action-like
  behaviour (for example "send a trajectory and report until arrival"), design
  it then: actions in core-pro, or another shape on the Robot Runtime side.

## 10. Stages

| Stage | Content | Done when |
|---|---|---|
| S1 | `CoreProServiceApi` (+ fake), `ShmRpcAsset`, the mailbox, `ShmRpcClientEndpoint`; `HAKO_PDU_RPC_ENABLE_SHM` | Unit tests with the fake core-pro: request, reply, cancel, timeout, one outstanding request, the asset thread never blocks on a reply; `OFF` build rejects `shm` |
| S2 | **Real core-pro with PDU-RPC only** (no Robot Runtime): a PDU-RPC client with an shm endpoint calls a Core service served by a test server asset. Quality gate before any Robot Runtime test | On Linux and macOS: OK / INVALID / CANCELED replies byte-identical to a direct Core client; hundreds of sequential requests with no loss or mismatch; a second `call()` while busy is rejected before core-pro, and core-pro's BUSY path (#123) still holds; caller timeout → cancel → CANCELED, then the next request succeeds; while the server delays a reply the asset thread keeps advancing its time (never holds world time); several shm endpoints in one process share one asset; on Hakoniwa stop / reset in-flight requests come back as errors and the endpoint works again after restart |
| S3 | After S2 passes — docker-only: hakoniwa-pdu-ros with an shm client endpoint calls Robot Runtime's `CarService/AckermannStep/<car>` (lockstep) | A ROS 2 service call returns the same reply as Robot Runtime's direct Core client test |
| S4 | Generic RPC bridge; docker-host route (tcp → shm) | hakoniwa-pdu-ros in Docker → bridge on the host → Robot Runtime: same replies as S3 |
| S5 | `ShmRpcServerEndpoint`; reverse route (shm → tcp) | A core-pro client calls a service served on the PDU-RPC side through the bridge |

Implementation and tests: Codex (Windows / WSL and macOS). Design and review:
Claude Code with Mori.
