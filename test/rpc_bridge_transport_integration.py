"""Exercise the production TCP-to-SHM bridge against a Core-pro polling server."""

import json
import os
from pathlib import Path
import runpy
import signal
import socket
import subprocess
import sys
import tempfile
import time


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8")


def local_ports(count):
    sockets = []
    try:
        for _ in range(count):
            listener = socket.socket()
            sockets.append(listener)
            listener.bind(("127.0.0.1", 0))
        return [listener.getsockname()[1] for listener in sockets]
    finally:
        for listener in sockets:
            listener.close()


def generate_config(work, mode, core_config):
    shared = mode == "mux"
    ports = local_ports(1 if shared else 4)
    services = []
    endpoints = {}
    for index, (name, service_type, request, response) in enumerate([
        ("Add", "AddTwoInts", 296, 288),
        ("Add2", "AddTwoInts", 296, 288),
        ("Add3", "AddTwoInts", 296, 288),
        ("Opcode", "SystemControl", 272, 400),
    ]):
        server_node = "bridge" if shared else f"bridge_{index}"
        client_node = "ros" if shared else f"ros_{index}"
        address = {"address": "127.0.0.1", "port": ports[0 if shared else index]}
        options = {"read_timeout_ms": 30000, "write_timeout_ms": 2000, "connect_timeout_ms": 2000}
        endpoints[server_node] = {"role": "server", "local": address, "options": options}
        endpoints[client_node] = {"role": "client", "remote": address, "options": options}
        services.append({
            "name": f"Service/{name}",
            "type": f"hako_srv_msgs/{service_type}",
            "maxClients": 1,
            "clientNamePrefix": "BridgeCaller",
            "packetSize": {"requestBaseSize": request, "responseBaseSize": response},
            "clientEndpoint": {"nodeId": client_node},
            "serverEndpoint": {"nodeId": server_node},
        })
    manifest = work / "manifest.json"
    write_json(manifest, {
        "version": 1,
        "services": services,
        "transport": {"protocol": "tcp", "packetVersion": "v2", "endpoints": endpoints},
    })
    generator_path = Path(__file__).resolve().parents[1] / "python/hakoniwa_pdu_rpc/service_config_generator.py"
    runpy.run_path(str(generator_path))["generate"](manifest, work)

    config = json.loads((work / "rpc-server-services.json").read_text())
    if not shared:
        # Put the four generated listeners on the same bridge node.
        endpoints_path = work / "endpoints.json"
        endpoint_config = json.loads(endpoints_path.read_text())
        bridge_endpoints = []
        for entry in endpoint_config:
            if not entry["nodeId"].startswith("bridge_"):
                continue
            bridge_endpoints.extend(entry["endpoints"])
            transport_path = work / "transport" / f"{entry['nodeId']}.json"
            transport = json.loads(transport_path.read_text())
            if mode == "four-port":
                # Original ordinary TCP configuration. Keep expected_clients for the mux variant.
                del transport["expected_clients"]
            transport["role"] = "server"
            write_json(transport_path, transport)
        endpoint_config = [entry for entry in endpoint_config if not entry["nodeId"].startswith("bridge_")]
        endpoint_config.append({"nodeId": "bridge", "endpoints": bridge_endpoints})
        write_json(endpoints_path, endpoint_config)

    for service in config["services"]:
        service["server_endpoints"][0]["nodeId"] = "bridge"
        service["clients"].append({
            "name": "BridgeClient",
            "client_endpoint": {
                "nodeId": "bridge",
                "protocol": "shm",
                "assetName": "RpcBridgeShm",
                "deltaTimeUsec": 1000,
                "coreConfig": str(core_config),
            },
        })
    # The generated external-client configuration remains independent of the SHM client.
    service_path = work / "service.json"
    write_json(service_path, config)
    return service_path


def wait_for(description, predicate, process=None, seconds=15):
    deadline = time.monotonic() + seconds
    while time.monotonic() < deadline:
        if predicate():
            return
        if process is not None and process.poll() is not None:
            break
        time.sleep(0.05)
    raise RuntimeError(f"Timed out waiting for {description}")


def run(conductor, server, bridge, client, core_libdir, mode):
    work = Path(tempfile.mkdtemp(prefix=f"hako-rpc-bridge-{mode}-"))
    print(f"Integration logs: {work}", flush=True)
    mmap = work / "mmap"
    mmap.mkdir()
    core_config = work / "core.json"
    write_json(core_config, {"shm_type": "mmap", "core_mmap_path": str(mmap), "asset_timeout_usec": 600000000})
    env = dict(os.environ, HAKO_CONFIG_PATH=str(core_config), HAKO_CORE_MMAP_PATH=str(mmap))
    for variable in ("LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH"):
        env[variable] = os.pathsep.join(filter(None, [core_libdir, env.get(variable)]))
    hako_cmd = str(Path(core_libdir).parent / "bin/hako-cmd")
    processes = []
    started = False
    completed = False

    def launch(name, arguments):
        log_path = work / f"{name}.log"
        with log_path.open("wb") as log:
            process = subprocess.Popen(arguments, env=env, stdout=log, stderr=subprocess.STDOUT)
        processes.append(process)
        return process, log_path

    def command(*arguments):
        return subprocess.run([hako_cmd, *arguments], env=env, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, timeout=5)

    def wait_log(process, log, marker):
        wait_for(marker, lambda: marker in log.read_text(errors="replace"), process)

    try:
        service_path = str(generate_config(work, mode, core_config))
        conductor_process, conductor_log = launch("conductor", [conductor])
        wait_log(conductor_process, conductor_log, "CONDUCTOR started")
        server_process, server_log = launch("server", [server, service_path, "bridge"])
        wait_log(server_process, server_log, "SERVER registered")
        bridge_process, bridge_log = launch("bridge", [bridge, "--rpc-config", service_path, "--node", "bridge"])
        wait_log(bridge_process, bridge_log, "rpc-bridge ready")
        wait_for("bridge SHM registration", lambda: '"name": "RpcBridgeShm"' in command("jmeta").stdout,
                 bridge_process)
        command("start").check_returncode()
        started = True
        wait_log(server_process, server_log, "SERVER event Start")
        wait_for("running simulation", lambda: "status=running" in command("status").stdout, conductor_process)
        client_process, client_log = launch("client", [client, str(work), mode])
        client_process.wait(timeout=45)
        output = client_log.read_text(errors="replace")
        if client_process.returncode != 0 or f"PASS bridge {mode}" not in output:
            raise RuntimeError("Bridge client did not pass")
        print("\n".join(line for line in output.splitlines() if line.startswith("PASS")))
        command("stop").check_returncode()
        wait_log(server_process, server_log, "SERVER event Stop")
        wait_for("stopped simulation", lambda: "status=stopped" in command("status").stdout, conductor_process)
        started = False
        completed = True
    except BaseException:
        for log_path in sorted(work.glob("*.log")):
            print(f"{log_path.name}:\n" + "\n".join(log_path.read_text(errors="replace").splitlines()[-50:]),
                  file=sys.stderr)
        raise
    finally:
        if started:
            try:
                command("stop")
            except subprocess.SubprocessError:
                pass
        # Signal only processes created by this harness, in reverse startup order.
        for process in reversed(processes):
            if process.poll() is None:
                process.send_signal(signal.SIGTERM)
        for process in reversed(processes):
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        if completed and any(process.returncode != 0 for process in processes):
            raise RuntimeError("An integration process did not exit cleanly; see integration logs")


if __name__ == "__main__":
    if len(sys.argv) != 7 or sys.argv[-1] not in ("mux", "four-port", "four-port-mux"):
        sys.exit("Usage: rpc_bridge_transport_integration.py CONDUCTOR SERVER BRIDGE CLIENT CORE_LIBDIR MODE")
    def interrupt(_signum, _frame):
        raise KeyboardInterrupt

    signal.signal(signal.SIGTERM, interrupt)
    run(*sys.argv[1:])
