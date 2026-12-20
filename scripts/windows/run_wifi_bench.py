#!/usr/bin/env python3
"""Reusable TCP RX/TX throughput benchmark helper for HackiOS Wi-Fi."""
import argparse
import pathlib
import re
import socket
import subprocess
import threading
import time

PAYLOAD = b"\x5A" * 65536


def hot(hot_py, serial_port, *args, timeout=45):
    return subprocess.run(
        ["python3", str(hot_py), "--port", serial_port, *args],
        capture_output=True, text=True, errors="replace", timeout=timeout,
    )


def server_worker(port, mode, total, ready, errbox):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.settimeout(35.0)
    try:
        srv.bind(("0.0.0.0", port))
        srv.listen(1)
        ready.set()
        conn, _ = srv.accept()
        conn.settimeout(35.0)
        with conn:
            if mode == "rx":
                sent = 0
                while sent < total:
                    n = min(len(PAYLOAD), total - sent)
                    conn.sendall(PAYLOAD[:n])
                    sent += n
            else:
                got = 0
                while got < total:
                    data = conn.recv(65536)
                    if not data:
                        break
                    got += len(data)
    except Exception as exc:
        errbox.append(repr(exc))
    finally:
        ready.set()
        srv.close()


def run_mode(hot_py, serial_port, host_ip, port, nbytes, mode, trials):
    speeds, out_lines = [], []
    for i in range(1, trials + 1):
        ready = threading.Event()
        errbox = []
        th = threading.Thread(target=server_worker, args=(port, mode, nbytes, ready, errbox), daemon=True)
        th.start()
        ready.wait(5.0)
        time.sleep(0.2)
        p = hot(hot_py, serial_port, "run", "/tmp/net_bench", mode, host_ip, str(port), str(nbytes), timeout=45)
        th.join(timeout=10.0)
        line = f"[{mode.upper()} {i}/{trials}] rc={p.returncode} err={errbox} out={' '.join(p.stdout.strip().splitlines())}"
        print(line, flush=True)
        out_lines.append(line)
        m = re.search(r"speed=([0-9.]+)\s+Mbps", p.stdout)
        if m:
            speeds.append(float(m.group(1)))
        time.sleep(0.6)
    avg = sum(speeds) / len(speeds) if speeds else 0.0
    summary = f"=== {mode.upper()} AVG: {avg:.2f} Mbps ({len(speeds)}/{trials} valid) ==="
    print(summary, flush=True)
    out_lines.append(summary)
    return out_lines, avg


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host-ip", required=True, help="Host PC LAN IP reachable by the phone")
    ap.add_argument("--port", type=int, default=19876)
    ap.add_argument("--serial-port", default="COM5")
    ap.add_argument("--trials", type=int, default=3)
    ap.add_argument("--bytes", type=int, default=16 * 1024 * 1024)
    ap.add_argument("--hot-py", default=str(pathlib.Path(__file__).with_name("hot.py")))
    ap.add_argument("--net-bench", required=True, help="Path to arm64 net_bench binary")
    ap.add_argument("--out", default="wifi_bench.txt")
    args = ap.parse_args()

    lines = []
    pp = hot(args.hot_py, args.serial_port, "push", args.net_bench, "/tmp/net_bench", "--mode", "0755", timeout=25)
    print(pp.stdout.strip(), flush=True)
    lines.append(pp.stdout.strip())
    time.sleep(0.6)
    rx_lines, rx_avg = run_mode(args.hot_py, args.serial_port, args.host_ip, args.port, args.bytes, "rx", args.trials)
    tx_lines, tx_avg = run_mode(args.hot_py, args.serial_port, args.host_ip, args.port, args.bytes, "tx", args.trials)
    lines.extend(rx_lines + tx_lines)
    pw = hot(args.hot_py, args.serial_port, "run", "/tmp/read_wlog", timeout=25)
    wlog = pw.stdout
    has_rddm = "rddm ready" in wlog
    lines.append(f"=== POST-BENCH rddm_ready={has_rddm} len={len(wlog)} ===")
    lines.extend(wlog.splitlines()[-20:])
    pathlib.Path(args.out).write_text("\n".join(lines) + "\n", encoding="utf-8", errors="replace")
    print(f"=== POST-BENCH rddm_ready={has_rddm} RX={rx_avg:.2f} Mbps TX={tx_avg:.2f} Mbps saved={args.out} ===", flush=True)


if __name__ == "__main__":
    main()
