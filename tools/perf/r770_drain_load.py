"""Bounded Linux TCP fixture for R770 control-connection teardown experiments."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import select
import socket
import struct
import time

BLOCK = 256 * 1024
WINDOW = 1024 * 1024
PACING_RATE = 850_000_000
SO_MAX_PACING_RATE = 47
TICK_NS = 175_000
NS = 10**9


def read_exact(sock, size):
    result = bytearray()
    while len(result) < size:
        data = sock.recv(size - len(result))
        if not data:
            raise EOFError("incomplete control message")
        result.extend(data)
    return result


def tcp_info(sock):
    info = sock.getsockopt(socket.IPPROTO_TCP, socket.TCP_INFO, 256)
    return {
        "time_ns": time.monotonic_ns(),
        "state": info[0],
        "unacked": struct.unpack_from("=I", info, 24)[0],
        "retrans": struct.unpack_from("=I", info, 100)[0],
        "bytes_acked": struct.unpack_from("=Q", info, 120)[0],
        "bytes_received": struct.unpack_from("=Q", info, 128)[0],
        "notsent": struct.unpack_from("=I", info, 144)[0],
        "bytes_sent": struct.unpack_from("=Q", info, 200)[0],
        "bytes_retrans": struct.unpack_from("=Q", info, 208)[0],
    }


def tune_window(sock):
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, WINDOW)
    sock.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, WINDOW)


def window_receipt(sock):
    return {"receive": sock.getsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF),
            "send": sock.getsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF)}


def connect(stack, local, peer, source, listener, data=False):
    sock = stack.enter_context(socket.socket())
    if data:
        tune_window(sock)
        sock.setsockopt(socket.SOL_SOCKET, SO_MAX_PACING_RATE, struct.pack("=Q", PACING_RATE))
    sock.settimeout(4)
    sock.bind((local, source))
    sock.connect((peer, listener))
    return sock


def finish_control(sock):
    if sock.recv(1):
        raise ValueError("unexpected bytes after control shutdown")


def sleep_until(deadline):
    remaining = deadline - time.monotonic_ns()
    while remaining > 0:
        time.sleep(remaining / NS)
        remaining = deadline - time.monotonic_ns()


def transmit(sock, start, seconds, rate):
    payload = bytes(BLOCK)
    deadline = start + (seconds + 1) * NS
    byte_count = 0
    last_write = 0
    sleep_until(start)
    while time.monotonic_ns() < deadline:
        # Align rate-derived send times to the existing 175 us polling interval.
        ideal = byte_count * NS // rate
        due = start + ((ideal + TICK_NS - 1) // TICK_NS) * TICK_NS
        if due >= deadline:
            break
        sleep_until(due)
        if time.monotonic_ns() >= deadline:
            break
        sock.sendall(payload)
        last_write = time.monotonic_ns()
        byte_count += BLOCK
    return {"bytes": byte_count, "last_write_ns": last_write, "after_write": tcp_info(sock)}


def receive(sock, notice, warm_bytes, hard_deadline):
    buffer = bytearray(BLOCK)
    count = 0
    target = None
    warm_ns = end_ns = None
    while target is None or count < target:
        remaining = (hard_deadline - time.monotonic_ns()) / NS
        if remaining <= 0:
            raise TimeoutError("DATA count deadline")
        watched = (sock, notice) if target is None else (sock,)
        readable, _, _ = select.select(watched, (), (), remaining)
        if notice in readable:
            target, = struct.unpack("!Q", read_exact(notice, 8))
            if count > target:
                raise ValueError("received more bytes than sender reported")
            if count == target:
                break
        if sock not in readable:
            continue
        n = sock.recv_into(buffer)
        if n == 0:
            raise EOFError("DATA socket closed before DRAINED")
        count += n
        end_ns = time.monotonic_ns()
        if warm_ns is None and count >= warm_bytes:
            warm_ns = end_ns
    if count != target or warm_ns is None or end_ns <= warm_ns:
        raise ValueError("received DATA byte count or measurement window differs")
    return {"bytes": count, "warm_ns": warm_ns, "end_ns": end_ns, "at_drained": tcp_info(sock)}


def require_empty(sockets, sent, deadline_ns):
    while time.monotonic_ns() < deadline_ns:
        info = [tcp_info(sock) for sock in sockets]
        if all(row["notsent"] == row["unacked"] == 0 for row in info):
            if any(row["state"] != 1 or row["bytes_sent"] < expected
                   for row, expected in zip(info, sent)):
                raise ValueError("DATA TCP_INFO did not confirm the transfer")
            return info, time.monotonic_ns()
        time.sleep(.0001)
    raise TimeoutError("DATA sockets did not drain")


def send(case, ready=lambda: None):
    local, peer = case["local"], case["peer"]
    rate = round(case["gbps"] * NS / (8 * len(case["lanes"])))
    with ExitStack() as stack:
        controls = [connect(stack, local, peer, control, listener)
                    for _, listener, _, control in case["lanes"]]
        data = [connect(stack, local, peer, source, listener, data=True)
                for _, listener, source, _ in case["lanes"]]
        for ctrl in controls:
            ctrl.settimeout(case["seconds"] + 8)
            if read_exact(ctrl, 1) != b"R":
                raise ValueError("receiver setup rejected")
        data_windows = [window_receipt(sock) for sock in data]
        pacing = [struct.unpack("=Q", sock.getsockopt(socket.SOL_SOCKET, SO_MAX_PACING_RATE, 8))[0]
                  for sock in data]
        if any(value != PACING_RATE for value in pacing):
            raise ValueError("socket pacing ceiling readback differs")
        ready()
        start = time.monotonic_ns() + 50_000_000
        with ThreadPoolExecutor(max_workers=len(data)) as workers:
            futures = [workers.submit(transmit, sock, start, case["seconds"], rate) for sock in data]
            rows = [task.result() for task in futures]
        counts = [row["bytes"] for row in rows]
        for ctrl, count in zip(controls, counts):
            ctrl.sendall(struct.pack("!Q", count))
        for ctrl, count, row in zip(controls, counts, rows):
            kind, received = struct.unpack("!cQ", read_exact(ctrl, 9))
            if kind != b"D" or received != count:
                raise ValueError("DRAINED byte count differs from sender")
            row["drained_received_ns"] = time.monotonic_ns()
        info, t0 = require_empty(data, counts, time.monotonic_ns() + NS)
        close_due = t0 + case["delay_ms"] * 1_000_000
        sleep_until(close_due)
        close_trigger = time.monotonic_ns()
        for ctrl, row, tcp, window, ceiling in zip(controls, rows, info, data_windows, pacing):
            ctrl.sendall(b"E")
            row["tail_sent_ns"] = time.monotonic_ns()
            ctrl.shutdown(socket.SHUT_WR)
            row.update(shutdown_ns=time.monotonic_ns(), at_t0=tcp, window=window, pacing=ceiling)
        for ctrl, row in zip(controls, rows):
            finish_control(ctrl)
            row["control_eof_ns"] = time.monotonic_ns()
    return {"data_start_ns": start, "t0_ns": t0, "close_due_ns": close_due,
            "close_trigger_ns": close_trigger, "lanes": rows}


def serve(case, ready=lambda: None):
    local, peer = case["peer"], case["local"]
    rate = round(case["gbps"] * NS / (8 * len(case["lanes"])))
    warm_bytes = (rate // BLOCK) * BLOCK
    seconds = case["seconds"]
    with ExitStack() as stack:
        listeners = []
        for _, port, _, _ in case["lanes"]:
            sock = stack.enter_context(socket.socket())
            sock.settimeout(5)
            tune_window(sock)
            sock.bind((local, port))
            sock.listen(2)
            listeners.append(sock)
        ready()

        def accept(listener, source):
            conn, address = listener.accept()
            stack.enter_context(conn)
            if address[0] != peer or source and address[1] != source:
                raise ValueError("unexpected fixture peer")
            conn.settimeout(seconds + 8)
            return conn

        controls = [accept(sock, lane[3]) for sock, lane in zip(listeners, case["lanes"])]
        data = [accept(sock, lane[2]) for sock, lane in zip(listeners, case["lanes"])]
        notifications = [tuple(stack.enter_context(sock) for sock in socket.socketpair()) for _ in data]
        deadline = time.monotonic_ns() + (seconds + 4) * NS
        with ThreadPoolExecutor(max_workers=len(data)) as workers:
            futures = [workers.submit(receive, sock, notice, warm_bytes, deadline)
                       for sock, (_, notice) in zip(data, notifications)]
            for ctrl in controls:
                ctrl.sendall(b"R")
            for ctrl, (notify, _) in zip(controls, notifications):
                notify.sendall(read_exact(ctrl, 8))
            rows = [task.result() for task in futures]
        for ctrl, sock, row in zip(controls, data, rows):
            if row["at_drained"]["bytes_received"] != row["bytes"]:
                raise ValueError("receiver TCP_INFO bytes differ")
            ctrl.sendall(struct.pack("!cQ", b"D", row["bytes"]))
            row.update(drained_sent_ns=time.monotonic_ns(), window=window_receipt(sock))
        for ctrl, row in zip(controls, rows):
            if read_exact(ctrl, 1) != b"E":
                raise ValueError("missing control terminal byte")
            row["tail_received_ns"] = time.monotonic_ns()
            finish_control(ctrl)
            row["control_eof_ns"] = time.monotonic_ns()
            ctrl.shutdown(socket.SHUT_WR)
        for row in rows:
            row["measurement_bytes"] = row["bytes"] - warm_bytes
            row["bits_per_second"] = row["measurement_bytes"] * 8 * NS / (row["end_ns"] - row["warm_ns"])
    return {"lanes": rows}
