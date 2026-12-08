import socket
import time
import unittest
from concurrent.futures import ThreadPoolExecutor
from threading import Event

import r770_drain_load as load


class DrainLoadTest(unittest.TestCase):
    def test_loopback_close_and_delay(self):
        for delay in (0, 20):
            with self.subTest(delay=delay):
                with socket.socket() as probe:
                    probe.bind(("127.0.0.1", 0))
                    port = probe.getsockname()[1]
                case = {"local": "127.0.0.1", "peer": "127.0.0.1", "lanes": [(0, port, 0, 0)],
                        "gbps": .04, "seconds": 1, "delay_ms": delay}
                listening = Event()
                with ThreadPoolExecutor(max_workers=1) as worker:
                    receiver = worker.submit(load.serve, case, listening.set)
                    self.assertTrue(listening.wait(2))
                    sent = load.send(case)
                    received = receiver.result(4)
                tx, = sent["lanes"]
                rx, = received["lanes"]
                self.assertEqual(tx["bytes"], rx["bytes"])
                self.assertEqual(rx["at_drained"]["bytes_received"], tx["bytes"])
                self.assertEqual(tx["at_t0"]["unacked"], 0)
                self.assertEqual(tx["at_t0"]["notsent"], 0)
                self.assertLessEqual(tx["last_write_ns"], tx["drained_received_ns"])
                self.assertLessEqual(tx["drained_received_ns"], sent["t0_ns"])
                self.assertGreaterEqual(sent["close_trigger_ns"] - sent["t0_ns"], delay * 10**6)
                self.assertLess(sent["close_trigger_ns"] - sent["t0_ns"], (delay + 10) * 10**6)
                self.assertLessEqual(tx["tail_sent_ns"], tx["shutdown_ns"])
                self.assertLessEqual(tx["shutdown_ns"], tx["control_eof_ns"])

    def test_receiver_timeout_exits_owned_socket_context(self):
        sender, receiver = socket.socketpair()
        notify, notice = socket.socketpair()
        with sender, receiver, notify, notice:
            def receive_with_deadline():
                with receiver:
                    load.receive(receiver, notice, 1, time.monotonic_ns() + 15_000_000)

            with self.assertRaises(TimeoutError):
                receive_with_deadline()
            sender.settimeout(.25)
            self.assertEqual(sender.recv(1), b"")

    def test_drain_notice_wakes_reader_without_further_data(self):
        notify, notice = socket.socketpair()
        with socket.socket() as listener, notify, notice, ThreadPoolExecutor(max_workers=1) as worker:
            listener.bind(("127.0.0.1", 0))
            listener.listen()
            with socket.create_connection(listener.getsockname()) as sender:
                receiver, _ = listener.accept()
                with receiver:
                    result = worker.submit(load.receive, receiver, notice, 4, time.monotonic_ns() + load.NS)
                    sender.sendall(b"warm")
                    time.sleep(.01)
                    sender.sendall(b"data")
                    time.sleep(.01)
                    notify.sendall((8).to_bytes(8, "big"))
                    self.assertEqual(result.result(.25)["bytes"], 8)

    def test_partial_control_message_cannot_certify_drained(self):
        sender, receiver = socket.socketpair()
        with sender, receiver:
            sender.sendall(b"D")
            sender.shutdown(socket.SHUT_WR)
            with self.assertRaises(EOFError):
                load.read_exact(receiver, 9)
