import copy
import unittest

import run_r770_raw_headroom as raw


def terminal(host, local_port, peer_port, sent=0, received=0):
    return {
        "local_ip": raw.IP[host], "peer_ip": raw.IP[3 - host],
        "local_port": local_port, "peer_port": peer_port, "tcp_state": 7,
        "bytes_sent": sent, "bytes_received": received, "retrans_total": 0,
    }


class RawHeadroomGateTest(unittest.TestCase):
    def setUp(self):
        self.case = {"sender": 1, "gbps": 46, "seconds": 8, "lanes": [(2, 46370, 24267)]}
        counters = (*raw.rx.ERRORS, *raw.rx.MLX, *raw.rx.HCA, "rx_bytes", "tx_bytes")
        before = {
            "available_kib": 32 * 1024**2, "tmpfs_free": 20 * 2**30,
            "psi_full_us": 0, "pswpout": 0, "cgroups": {},
            "rx_queue_packets": {"rx2_packets": 0}, "counters": dict.fromkeys(counters, 0),
        }
        after = copy.deepcopy(before)
        after["rx_queue_packets"]["rx2_packets"] = 31_000_000
        after["counters"].update(rx_bytes=20_000, tx_bytes=46_000_000_000)
        streams = [{
            "start": {"timestamp": {"timemillisecs": 1000},
                      "connected": [{"local_port": 46370, "remote_port": 24267}]},
            "end": {"sum_received": {"seconds": 8, "bytes": 46_000_000_000,
                                     "bits_per_second": 46e9}},
        }]
        self.reports = {
            1: {"terminal": [terminal(1, 24267, 46370, sent=46_000_000_000),
                             terminal(1, 51501, 46370)]},
            2: {"terminal": [terminal(2, 46370, 24267, received=46_000_000_000),
                             terminal(2, 46370, 51501)]},
        }
        for report in self.reports.values():
            report.update(before=copy.deepcopy(before), after=copy.deepcopy(after),
                          listeners=[], foreign=[], returns=[0], streams=streams)

    def test_requires_both_control_endpoints(self):
        self.assertTrue(raw.grade(self.case, self.reports)["pass"])
        self.reports[2]["terminal"].pop()
        result = raw.grade(self.case, self.reports)
        self.assertFalse(result["pass"])
        self.assertIn("R2 control socket terminal count 0 on q2", result["errors"])

    def test_requires_the_same_control_tuple(self):
        self.reports[2]["terminal"][-1]["peer_port"] += 1
        self.assertIn("control socket tuples differ on q2",
                      raw.grade(self.case, self.reports)["errors"])

    def test_a_single_control_retransmission_still_rejects(self):
        self.reports[1]["terminal"][-1]["retrans_total"] = 1
        self.assertFalse(raw.grade(self.case, self.reports)["pass"])

    def test_physical_discards_without_ring_errors_still_reject(self):
        self.reports[2]["after"]["counters"]["rx_discards_phy"] = 1
        self.assertIn("R2 rx_discards_phy +1", raw.grade(self.case, self.reports)["errors"])
