"""Lightweight, unprivileged supervisor for the private-tmpfs benchmark."""

import json
import os
from pathlib import Path
import resource
import subprocess
import sys
import time


def run_observed_client(args, env, label, output):
    # The timeout parent is also the process identity used by the socket sampler.
    before = resource.getrusage(resource.RUSAGE_CHILDREN)
    start = time.monotonic_ns()
    with subprocess.Popen(["/usr/bin/timeout", "--kill-after=4", "55s", *args], env=env,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as process:
        identity = Path(f"/proc/{process.pid}/stat").read_text().rsplit(")", 1)[1].split()
        (output / (label + ".client-pid.json")).write_text(json.dumps(
            {"pid": process.pid, "start": int(identity[19])}))
        stdout, stderr = process.communicate()
        code = process.returncode
    end = time.monotonic_ns()
    after = resource.getrusage(resource.RUSAGE_CHILDREN)
    (output / (label + ".client.log")).write_text(stdout + "\n" + stderr)
    return stdout, {"seconds": (end - start) / 1e9, "returncode": code, "command": args,
                    "client_started_ns": start, "client_exited_ns": end,
                    "controller_cpu": {"user_s": after.ru_utime - before.ru_utime,
                                       "system_s": after.ru_stime - before.ru_stime,
                                       "peak_rss_kib": after.ru_maxrss,
                                       "minor_faults": after.ru_minflt - before.ru_minflt,
                                       "major_faults": after.ru_majflt - before.ru_majflt}}


def collect_summary(result, label, output, started):
    summary = output / (label + ".summary.json")
    result["summary"] = json.loads(summary.read_text()) if summary.is_file() else {}
    result["client_seconds"] = result["seconds"]
    result["task_end_ns"] = time.monotonic_ns()
    result["seconds"] = (result["task_end_ns"] - started) / 1e9
    return result


def main(plan_path):
    entered = time.monotonic_ns()
    os.umask(0o077)
    plan = json.loads(plan_path.read_text())
    label = plan_path.name.removesuffix(".launch.json")
    output = plan_path.parent
    plan_path.unlink()
    env = dict(os.environ, **plan["env"])
    _, result = run_observed_client(plan["args"], env, label, output)
    collect_summary(result, label, output, plan["started_ns"])
    result["supervisor_entered_ns"] = entered
    with (output / (label + ".timed.json")).open("x") as stream:
        json.dump(result, stream)


if __name__ == "__main__":
    main(Path(sys.argv[1]))
