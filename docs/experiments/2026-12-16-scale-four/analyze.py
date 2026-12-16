"""CPNetFlux four-tool baseline. Run from project root, Python 3.11+."""
from collections import Counter, defaultdict
from pathlib import Path
import json, statistics as st, hashlib, sys, csv, re

base = Path('/home/Su/experiments/CPNetFlux/2026-12-16-scale-four')
G = 1 << 30
work = {
    'large': ('1 × 8 GiB', 1, 8*G),
    'double': ('1 × 16 GiB', 1, 16*G),
    'multi': ('8 × 1 GiB', 8, 8*G),
    'wide': ('8 × 2 GiB', 8, 16*G),
    'many': ('16 × 1 GiB', 16, 16*G),
    'quarter': ('64 × 256 MiB', 64, 16*G),
    'one': ('1 × 1 GiB', 1, G),
    'mid': ('16 × 64 MiB', 16, G),
    'mini': ('1024 × 1 MiB', 1024, G),
    'mix': ('255 混合', 255, G),
    'small': ('256 × 64 KiB', 256, 16 << 20),
    'tiny': ('1024 × 4 KiB', 1024, 4 << 20),
}
tools = {'cp':'CPNetFlux', 'tx':'tx 自动', 'tx8':'tx 8', 'g1':'GridFTP 1',
         'g4':'GridFTP 4', 'g8':'GridFTP 8', 'rsync':'rsync'}

def get(p):
    return json.loads(p.read_bytes())

def sha(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()

def trial(p):
    r = get(p)
    q, k, alg, n, src = (r[x] for x in ['result','k','alg','bytes','src'])
    a, b = str(src), str(3-src)
    ref = get(p.parent / f'{k}-source-{src}.json')
    target = r['target']
    count = len(ref['hashes'])
    assert q['rc'] == 0 and target['hashes'] == ref['hashes']
    assert hashlib.sha256(('\n'.join(ref['hashes'])+'\n').encode()).hexdigest() == target['sha'] == ref['sha']
    if k in work:
        assert (count,n) == work[k][1:]
    grid = alg.startswith('g')
    diag = {}
    tx, rx = [r['after'][h][1] for h in (a,b)]
    t = q['seconds']
    assert t > 0 and r['gbps'] == n*8e-9/t
    def delta(h,key):
        return r['after'][h][0][key] - r['before'][h][key]
    def endpoints(seq,reverse):
        for x in seq:
            u,v = (b,a) if reverse else (a,b)
            assert x['local_ip'] == '192.168.100.'+u and x['peer_ip'] == '192.168.100.'+v
            assert x['tcp_info_present']
            yield (x['peer_port'],x['local_port']) if reverse else (x['local_port'],x['peer_port'])
    reasons = []
    if any(r['after'][h][0].get('observer_errors') for h in (a,b)):
        reasons.append('observer')
    if Counter(endpoints(tx,False)) != Counter(endpoints(rx,True)):
        reasons.append('endpoints')
    def own(x):
        u,v = x['local_port'],x['peer_port']
        if grid:
            lo = 48000 if b=='1' else 49024
            return lo <= v < lo+1024 or (u == 45583 if a=='2' else v == 45583)
        if alg == 'cp':
            return u == 46500 or 59000 <= u < 59016
        return u == (46611 if alg == 'rsync' else 46612)
    other = [s for s in tx if not own(s)]
    # A reverse GridFTP directory listing terminates on R1's ephemeral client port.
    if grid and a=='2' and count>1 and other:
        if (len(other)==int(alg[1:]) and len({x['peer_port'] for x in other})==1
                and sum(x['bytes_acked'] for x in other) <= count*256+1024):
            other = []
    if other:
        reasons.append('shared')
    ack = sum(x['bytes_acked'] for x in tx)
    got = sum(x['bytes_received'] for x in rx)
    if grid:
        marks = q['markers']
        assert r['life'] > 600 and marks.count('200 DCAU N') >= 2
        assert sum('230 User ' in x for x in marks) >= 2 and marks.count('226 Transfer Complete') >= 2
        assert q['argv'][q['argv'].index('-p')+1] == alg[1:]
    elif alg == 'cp':
        cp = q['report']
        assert cp['bytes_transferred']==n and cp['completed_files']==count and cp['automatic_tcp_download']
        assert not cp['failed_files'] and cp['result']=='pass' and cp['checksum_algorithm']=='crc32c'
        assert cp['data_transport']=='tcp' and cp['actual_transport']=='v3' and cp['compression_policy']=='off'
        assert not cp['resume_skipped_bytes'] and not cp['recovery_payload_bytes']
        assert not cp['receiver_policy']['post_write_readback']
        assert cp['data_frame_logical_bytes']==262144 and cp['connections']==8
        assert not cp['data_tls_verified'] and not cp['control_tls_verified']
        assert all(x['data_local_address']=='192.168.100.'+b and x['data_peer_address']=='192.168.100.'+a
                   for x in cp['lane_endpoints'] if x['data_connections'])
        diag.update(cp_hash_source=cp['summary_tree_hash_source'],cp_tree_s=cp['summary_tree_hash_seconds'])
    elif alg.startswith('tx'):
        x = q['report']
        assert x['status']=='ok' and x['files']==count and x['logical_bytes']==n
        assert ('--concurrency' in q['argv']) == (alg=='tx8')
        diag.update(tx_dials=x['dials'],tx_wire=x['wire_bytes'],tx_windows=str(x['windows']),
                    tx_probe_s=x['phases_ns'].get('probe',0)/1e9,tx_data_s=x['phases_ns']['data']/1e9)
        if len(tx)!=x['dials']:
            reasons.append('dials')
    else:
        assert alg=='rsync' and '--address=192.168.100.'+b in q['argv']
        if len(tx)!=1:
            reasons.append('flows')
    # Include control, metadata, tx probes and acknowledgements. One file may have many windows.
    payload = diag.get('tx_wire',n)
    ceiling = payload*1.05 + count*1024 + (160<<20 if alg.startswith('tx') else 1<<20)
    if not payload<=ack<=ceiling or not payload<=got<=ceiling:
        reasons.append('bytes')
    if delta(a,'tx_bytes')<payload or delta(b,'rx_bytes')<payload:
        reasons.append('interface')
    for h in (a,b):
        if delta(h,'swapout'):
            reasons.append('swap'+h)
        if any(delta(h,key) for key in ('rx_errors','tx_errors','rx_crc_errors','rx_crc_errors_phy',
                'tx_errors_phy') if key in r['before'][h]):
            reasons.append('physical'+h)
    cli=q['client']
    return dict(batch=p.parent.name, case=p.stem, work=k, src=src, alg=alg, trial=r['i'],
        exclude=','.join(reasons), files=count, bytes=n, seconds=t, gbps=r['gbps'], files_s=count/t,
        sha_s=target['seconds'], with_sha_gbps=n*8e-9/(t+target['seconds']),
        source_identity=ref['sha'], receipts_sha256=sha(p), sidecars=target['sidecars'],
        proxy_s=r['life'], tx_bytes=delta(a,'tx_bytes'), rx_bytes=delta(b,'rx_bytes'),
        sockets=len(tx), sockets_rx=len(rx), acked=ack, received=got,
        retrans=sum(s['retrans_total'] for s in tx), retrans_bytes=sum(s['bytes_retrans'] for s in tx),
        rx_oob=delta(b,'rx_out_of_buffer'), rx_missed=delta(b,'rx_missed_errors'),
        rx_discards_phy=delta(b,'rx_discards_phy'),tx_discards_phy=delta(a,'tx_discards_phy'),
        other_discards_phy=delta(a,'rx_discards_phy')+delta(b,'tx_discards_phy'),
        swapout_src=delta(a,'swapout'), swapout_dst=delta(b,'swapout'),
        cpu_src_s=round(delta(a,'cpu'),4),cpu_dst_s=round(delta(b,'cpu'),4),
        core_s_gib=round((delta(a,'cpu')+delta(b,'cpu'))*G/n,5),
        softirq_s=round(delta(a,'softirq')+delta(b,'softirq'),4),
        client_sys_s=cli['ru_stime'],client_user_s=cli['ru_utime'],client_minor=cli['ru_minflt'],
        client_major=cli['ru_majflt'],first_close_utc=min((x['observed_at_utc'] for x in tx),default=''),**diag)

def read(groups, partial=False):
    rows=[]
    meta={}
    for batch in groups:
        d=base/('scale-'+batch)
        cfg=get(d/'profile.json')
        initial=get(d/'start.json')
        ids=get(d/'1ea5392ff.json')
        assert ids['1']==ids['2'] and ids['1'].startswith('1ea5392ffbd6d48e90822fc3d1d466fb89ec6ee1')
        for h in ('1','2'):
            route=initial[h][f'ip route get 192.168.100.{3-int(h)} from 192.168.100.{h}']
            assert 'dev eno17095np0' in route
        if not partial:
            assert get(d/'end.json')==initial
            for h in ('1','2'):
                assert get(d/('clean'+h+'.json'))==dict(tmpfs=True,credentials=True)
            meta[batch]=dict(spec=cfg,identity=ids['1'],space=get(d/'space.json'),
                snapshots_equal=True,snapshot_sha256=sha(d/'start.json'),cleanup=True,
                routes=[v for x in initial.values() for key,v in x.items() if key.startswith('ip route get')],
                packages=[v for x in initial.values() for key,v in x.items() if key.startswith('dpkg-query')])
        for group in cfg:
            w,rep,toolspec=group.split(':')
            k,_,direction=w.partition('@')
            for h in direction or '12':
                for i in range(int(rep)):
                    for tool in toolspec.split(','):
                        p=d/f'{k}-{h}-{i}-{tool}.json'
                        if partial and not p.exists():
                            continue
                        if 'target' not in get(p):
                            if partial:
                                continue
                            if get(p)['result']['rc']!=0:
                                meta[batch].setdefault('failures',{})[p.stem]={'exit':get(p)['result']['rc'],'receipt':sha(p)}
                                continue
                            raise ValueError(p)
                        try:
                            row=trial(p)
                        except Exception:
                            print(p)
                            raise
                        rows.append(row)
    return rows,meta

def export(rows, meta, out):
    out.mkdir(parents=True,exist_ok=True)
    def dump(file,table):
        columns=list(dict.fromkeys(k for x in table for k in x))
        with (out/file).open('w',newline='') as f:
            w=csv.DictWriter(f,fieldnames=columns,lineterminator='\n')
            w.writeheader()
            w.writerows(table)
    dump('samples.csv',rows)
    valid=[x for x in rows if not x['exclude']]
    bins=defaultdict(list)
    for x in valid:
        bins[x['work'],x['src'],x['alg']].append(x)
    for k in work:
        assert len({x['source_identity'] for x in rows if x['work']==k}) == 1,k
    assert len({v['identity'] for v in meta.values()})==1
    metrics=['gbps','seconds','sha_s','with_sha_gbps','files_s','cpu_src_s','cpu_dst_s','core_s_gib',
             'softirq_s','retrans','retrans_bytes','rx_oob','rx_missed','rx_discards_phy','sockets','tx_bytes','rx_bytes',
             'client_minor','client_major','client_user_s','client_sys_s','tx_dials','tx_probe_s','tx_data_s']
    agg=[]
    for k in work:
        for h in (1,2):
            for tool in tools:
                attempts=[x for x in rows if (x['work'],x['src'],x['alg'])==(k,h,tool)]
                if not attempts:
                    continue
                cell=bins[k,h,tool]
                assert len(cell)>=3,(k,h,tool,len(cell))
                speeds=[r['gbps'] for r in cell]
                med={m:st.median(r[m] for r in cell) for m in metrics if m in cell[0]}
                clean=[x['gbps'] for x in cell if not (x['rx_discards_phy'] or x['tx_discards_phy'] or x['other_discards_phy'])]
                agg.append(dict(clean_n=len(clean),clean_median=st.median(clean) if clean else None,work=k,src=h,alg=tool,valid=len(cell),total=len(attempts),
                        low=min(speeds),high=max(speeds),cv=st.stdev(speeds)/st.mean(speeds),
                        all_median=st.median(x['gbps'] for x in attempts),**med))
    dump('summary.csv',agg)
    totals={'batches':meta,'trials':len(rows),'eligible':len(valid),'files':sum(x['files'] for x in rows),
           'bytes':sum(x['bytes'] for x in rows),'eligible_bytes':sum(x['bytes'] for x in valid),
           'eligible_files':sum(x['files'] for x in valid),'groups':len(agg),
           'excluded':{x['batch']+'/'+x['case']:x['exclude'] for x in rows if x['exclude']},
           'min_proxy_s':min(x['proxy_s'] for x in rows if x['proxy_s'])}
    (out/'evidence.json').write_text(json.dumps(totals,ensure_ascii=False,indent=2)+'\n')
    index={(x['work'],x['src'],x['alg']):x for x in agg}
    lines=['# CPNetFlux 四工具 TCP 文件传输基线','',
           '单位为有效载荷 Gbps。1→2 为 R770-1 发送、R770-2 接收。每格先在同一配置内取中位数。GridFTP 展示该行已测配置中位数最高者，括号为请求的每文件并行流数。tx 自动与手工 8 路分开。完整范围和开销见下表。','',
           '|工作集|方向|CPNetFlux|tx 自动|GridFTP|rsync|CP / 最快对照¹|',
           '|---|---|---:|---:|---:|---:|---:|']
    for k in work:
        for h in (1,2):
            c={t:index[k,h,t]['gbps'] for t in tools if (k,h,t) in index}
            g=max((t for t in c if t.startswith('g')),key=c.get)
            best=max(c['tx'],c[g],c['rsync'])
            lines.append(f"|{work[k][0]}|{h}→{3-h}|{c['cp']:.3f}|{c['tx']:.3f}|{c[g]:.3f} ({g[1:]})|{c['rsync']:.3f}|{c['cp']/best:.2f}×|")
    lines+=['','¹ 主表含 tx 自动、所测 GridFTP 中位数最好配置和 rsync。tx 8 为限定并发且关闭压缩的敏感性测试，单列在下表。','',
        '## 传输量翻倍','','|形态|方向|工具|8 GiB|16 GiB|吞吐变化|用时倍数|','|---|---|---|---:|---:|---:|---:|']
    for s,d,form in [('large','double','单文件'),('multi','wide','保持 8 文件'),('multi','many','保持 1 GiB/文件')]:
        for h in (1,2):
            for t,name in tools.items():
                if (s,h,t) not in index or (d,h,t) not in index:
                    continue
                a,b=index[s,h,t],index[d,h,t]
                lines.append(f"|{form}|{h}→{3-h}|{name}|{a['gbps']:.3f}|{b['gbps']:.3f}|{b['gbps']/a['gbps']-1:+.1%}|{b['seconds']/a['seconds']:.2f}×|")
    lines+=['','## 每项配置的样本范围和校验开销','',
        '有效数 / 总数包含补测，范围为最小至最大值，CV 为样本标准差除以均值。含 SHA 的吞吐按每次客户端时间加本次接收端独立逐文件 SHA-256 墙钟重算，再取中位数。源文件生成和源摘要在计时外。','',
        '|工作集|方向|配置|有效/总数|中位 Gbps|范围|CV|客户端秒|文件/秒|复核秒|含 SHA Gbps|',
        '|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|']
    def title(x):
        return f"|{work[x['work']][0]}|{x['src']}→{3-x['src']}|{tools[x['alg']]}|"
    for x in agg:
        lines.append(title(x)+("{valid}/{total}|{gbps:.3f}|{low:.3f}–{high:.3f}|{cv:.1%}|{seconds:.4f}|{files_s:.2f}|{sha_s:.4f}|{with_sha_gbps:.3f}|").format(**x))
    lines+=['','## 资源和网络','',
        '均为各指标中位数。CPU 是两台整机在测试窗口内累计的忙核秒，包含其他进程与采集开销，短任务尤其敏感。连接数来自发送端直连口 TCP 关闭事件，含控制与探测。重传来自发送端对应 socket。OOB 为接收端网卡 rx_out_of_buffer 增量。RX 丢弃取 rx_discards_phy。无物理丢弃数按两端 rx_discards_phy 与 tx_discards_phy 均无增量统计，敏感性中位数见 summary.csv 的 clean_median。','',
        '|工作集|方向|配置|源 CPU 秒|目标 CPU 秒|两端核秒/GiB|软中断秒|连接数|重传段|OOB|RX 丢弃|无物理丢弃数|',
        '|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|']
    for x in agg:
        lines.append(title(x)+("{cpu_src_s:.2f}|{cpu_dst_s:.2f}|{core_s_gib:.2f}|{softirq_s:.2f}|{sockets:g}|{retrans:g}|{rx_oob:g}|{rx_discards_phy:g}|{clean_n}|").format(**x))
    lines+=['','[方法与边界](../../tasks/2026-12-16-scale-four.md) · [逐次数据](samples.csv) · [配置中位数](summary.csv) · [证据索引](evidence.json)']
    (out/'README.md').write_text('\n'.join(lines)+'\n')
    print({k:v for k,v in totals.items() if k!='batches'})

if __name__=='__main__':
    assert __debug__ and len(sys.argv)>2
    export(*read(sys.argv[2:]),Path(sys.argv[1]))
