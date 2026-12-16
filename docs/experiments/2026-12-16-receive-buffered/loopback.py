"""CPNetFlux local-only readv and queued receive controls, identical installed CLI."""
import csv, json
import reproduce as r

def main():
    assert __debug__ and r.H == 1
    r.ip = lambda h: "127.0.0.1"
    r.ident(r.opt)
    r.init("rx-loopback")
    try:
        r.makedirs()
        r.service(r.opt, 46502)
        source = r.dataset("one")
        methods = ["cp","copy","q2","q8","q16","cap","p8"]
        with (r.base/"loopback.csv").open("x") as f:
            for i in range(3):
                order = methods[i*2:] + methods[:i*2]
                for alg in order[::1 if i%2==0 else -1]:
                    label = f"loop-{i}-{alg}"
                    (r.root/label).mkdir()
                    row = r.run("one", label, 1, alg, r.opt, 46502)
                    assert not row["rc"], row.get("failure")
                    cp = row["report"]
                    assert cp["result"]=="pass" and cp["actual_transport"]=="v3" and cp["data_transport"]=="tcp"
                    assert cp["automatic_tcp_download"] and cp["connections"] == 8
                    assert cp["bytes_transferred"]==r.G and cp["buffered_tmpfs_bytes"]==(0 if alg=="cp" else r.G)
                    check = r.audit(r.root/label,"one",True)
                    assert source["hashes"]==check["hashes"]
                    times=cp["file_timings"]
                    backend, = {t["receiver_write_backend"] for t in times}
                    data=dict(rep=i,mode=alg,backend=backend,gbps=r.G*8e-9/row["seconds"],
                              user_s=row["client"]["ru_utime"],sys_s=row["client"]["ru_stime"],
                              producer_s=sum(t["pipeline_producer_wait_seconds"] for t in times),
                              consumer_s=sum(t["pipeline_consumer_wait_seconds"] for t in times),
                              max_highwater=max(t["pipeline_high_watermark_bytes"] for t in times),
                              admission_s=sum(t["stage_execution"]["write_wait_seconds"] for t in times),
                              sha256=check["hashes"][0].split(":")[1])
                    if i==0 and alg==methods[0]:
                        writer=csv.DictWriter(f,fieldnames=list(data),lineterminator="\n")
                        writer.writeheader()
                    writer.writerow(data)
                    print(label,backend,round(data["gbps"],2),flush=True)
                    r.drop(label)
    finally:
        assert r.cleanup()["tmpfs"]

if __name__=="__main__":
    main()
