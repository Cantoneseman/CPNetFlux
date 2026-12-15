"""Recompute the CSV and measurement tables from the R770 run directories."""
import csv, hashlib, json, statistics as st, sys
from pathlib import Path
from collections import defaultdict, Counter

base=Path('/home/Su/experiments/CPNetFlux/2026-12-15-receive-compare')
G=1<<30
kinds={'large':'1 × 8 GiB','multi':'8 × 1 GiB','one':'1 × 1 GiB','mid':'16 × 64 MiB',
       'mix':'255 个混合文件','small':'256 × 64 KiB','tiny':'1024 × 4 KiB'}
names={'old':'CP 旧版','cp':'CP 新版','g1':'GridFTP 1','g4':'GridFTP 4','g8':'GridFTP 8','gt':'GridFTP 4 + 1 MiB'}
get=lambda path:json.loads(path.read_text())

def profile(folder):
    saved=folder/'profile.json'
    return get(saved) if saved.exists() else folder.name.removeprefix('rx-')
def row(path):
    r=get(path)
    if 'gbps' not in r:raise ValueError(f'not a successful trial: {path.name}')
    q=r['result']
    k=r['k']
    alg=r['alg']
    n=r['bytes']
    a=str(r['src'])
    b=str(3-r['src'])
    files=len(r['target']['hashes'])
    source=get(path.parent/f'{k}-source-{a}.json')
    assert source['hashes']==r['target']['hashes'] and source['sha']==r['target']['sha']
    def delta(h,key):return r['after'][h][0][key]-r['before'][h][key]
    tx=r['after'][a][1]
    rx=r['after'][b][1]
    ctrl=(45582,45583) if alg.startswith('g') else (46500,46501)
    def isdata(x):
        return not ({x['peer_port'],x['local_port']}&set(ctrl))
    # Restrict to the service endpoints. Client ephemeral ports can collide with unrelated listeners.
    def owned(c,sender):
        if not isdata(c):return True
        port=c['peer_port' if sender else 'local_port'] if alg.startswith('g') else c['local_port' if sender else 'peer_port']
        if alg.startswith('g'):
            start=48000 if b=='1' else 49024
            return start<=port<start+1024
        start=59000 if alg=='old' else 59016
        return start<=port<start+16
    other=[c for stream,at_source in ((tx,True),(rx,False)) for c in stream if not owned(c,at_source)]
    # For reverse third-party directories the controller on R1 receives a listing
    # on an ephemeral client port. Bound it to one listing group and keep it in overhead.
    if other and alg.startswith('g') and a=='2' and files>1:
        listing=[c for c in tx if not owned(c,True)]
        if (len(listing)==int(alg[1:]) and len({c['peer_port'] for c in listing})==1
                and sum(c['bytes_acked'] for c in listing)<=files*256+1024):
            other=[]
    data=[c for c in tx if isdata(c)]
    received=[c for c in rx if isdata(c)]
    assert all(c['tcp_info_present'] for c in data+received)
    ack=sum(c['bytes_acked'] for c in data)
    got=sum(c['bytes_received'] for c in received)
    expected=0 if alg.startswith('g') and files>1 else (8 if not alg.startswith('g') else (4 if alg=='gt' else int(alg[1:])))
    reasons=[]
    if other: reasons.append('shared')
    upper=n*1.04+files*512  # Include per-file headers, especially for 4 KiB files.
    if not n<=ack<=upper or not n<=got<=upper: reasons.append('data-bytes')
    if expected and len(data)!=expected: reasons.append('flow-count')
    if Counter((x['local_port'],x['peer_port']) for x in data)!=Counter((x['peer_port'],x['local_port']) for x in received):
        reasons.append('endpoints')
    for h in a,b:
        if delta(h,'swapout'):reasons.append('swap')
        if any(delta(h,key) for key in ['rx_errors','tx_errors','rx_crc_errors','rx_crc_errors_phy','tx_errors_phy','rx_discards_phy','tx_discards_phy'] if key in r['before'][h]):reasons.append('physical')
    assert q['rc']==0
    assert n>0 and files>0 and q['seconds']>0
    extra={}
    if alg.startswith('g'):
        marks=q['markers']
        assert sum('230 User ' in m for m in marks)>=2
        assert r['life']>600 and marks.count('200 DCAU N')>=2 and marks.count('226 Transfer Complete')>=2
    else:
        cp=q['report']
        assert cp['bytes_transferred']==n and cp['completed_files']==files and cp['automatic_tcp_download']
        assert not cp['failed_files'] and cp['result']=='pass' and cp['checksum_algorithm']=='crc32c'
        assert cp['data_transport']=='tcp' and cp['actual_transport']=='v3' and cp['compression_policy']=='off'
        assert cp['resume_skipped_bytes']==0 and cp['recovery_payload_bytes']==0
        assert cp['receiver_policy']['post_write_readback']==False
        assert cp['data_frame_logical_bytes']==262144 and cp['connections']==8
        extra={key:cp[key] for key in ['tree_manifest_snapshots','tree_manifest_serialized_bytes','tree_manifest_write_seconds',
            'tree_manifest_state_lock_wait_seconds','summary_tree_hash_seconds','control_prepare_seconds','wire_bytes',
            'tree_hash','summary_path_effective','summary_tree_hash_source']}
        if k in ('small','tiny'):
            assert cp['summary_tree_hash_source']=='filesystem_read'
            assert cp['summary_path_effective']==('original' if alg in ('old','prior','raw') or profile(path.parent)=='final' else 'cached')
        else:
            assert cp['summary_tree_hash_source']=='verified_chunks'
        extra['last_napi_count']=len({e['tcp_last_incoming_napi_id'] for e in cp['lane_endpoints'] if e['data_connections']})
    def add(key):return sum(x[key] for x in data)
    t=q['seconds']
    client=q['client']
    stime=client['ru_stime']
    return dict(batch=path.parent.name,case=path.stem,work=k,src=int(a),alg=alg,trial=r['i'],exclude=','.join(reasons),
        files=files,bytes=n,seconds=t,gbps=n*8e-9/t,files_s=files/t,flows=len(data),acked=ack,received=got,
        retrans=add('retrans_total'),retrans_bytes=add('bytes_retrans'),rwnd_pct=100*add('rwnd_limited_us')/max(1,add('busy_time_us')),
        sndbuf_pct=100*add('sndbuf_limited_us')/max(1,add('busy_time_us')),
        oob=delta(b,'rx_out_of_buffer'),missed=delta(b,'rx_missed_errors'),rx_dropped=delta(b,'rx_dropped'),
        tx_bytes=delta(a,'tx_bytes'),rx_bytes=delta(b,'rx_bytes'),tx_packets=delta(a,'tx_packets'),rx_packets=delta(b,'rx_packets'),
        tx_cpusec=round(delta(a,'cpu'),4),rx_cpusec=round(delta(b,'cpu'),4),host_cpu_gib=round((delta(a,'cpu')+delta(b,'cpu'))*G/n,4),
        softirq_s=round(delta(a,'softirq')+delta(b,'softirq'),4),client_sys_s=stime,client_user_s=client['ru_utime'],
        minflt=client['ru_minflt'],majflt=client['ru_majflt'],voluntary=client['ru_nvcsw'],involuntary=client['ru_nivcsw'],
        sha_s=r['target']['seconds'],hash_list_sha256=source['sha'],payload_sha256=source['hashes'][0].split(':')[1] if files==1 else '',
        sidecars=r['target']['sidecars'],proxy_s=r['life'],raw_sha256=hashlib.sha256(path.read_bytes()).hexdigest(),
        rx_discards_phy=delta(b,'rx_discards_phy'),tx_discards_phy=delta(a,'tx_discards_phy'),
        rx_crc_errors_phy=delta(b,'rx_crc_errors_phy'),tx_errors_phy=delta(a,'tx_errors_phy'),
        first_close_utc=min(e['observed_at_utc'] for e in data) if data else None,
        close_rtt_us=st.median(e['rtt_us'] for e in data) if data else None,**extra)
def process(directories,output):
    rows=[]
    for group in directories:
        d=base/('rx-'+group)
        assert (d/'start.json').is_file(),group
        group=profile(d)
        opt={'final':'bfc5d7b5f','confirm':'ad7565575','changes':'ad7565575'}.get(group,'5e03d98c9')
        for v in ['2efa6acb1',opt]:
            same=get(d/(v+'.json'))
            assert same['1']==same['2'] and same['1'].startswith(v)
        for f in sorted(d.glob('*-?-?-*.json')):
            v=row(f)
            rows.append(v)
        if (d/'end.json').exists():
            expected={'final':168,'confirm':264,'changes':156,'accepted':168,'repeat':32}
            assert len([r for r in rows if r['batch']==d.name])==expected[group]
            assert get(d/'start.json')==get(d/'end.json')
            for h in '12': assert all(get(d/('clean'+h+'.json')).values())
    if not rows: raise ValueError('no samples')
    for k in kinds:
        assert len({r['hash_list_sha256'] for r in rows if r['work']==k})<=1
        assert len({r['tree_hash'] for r in rows if r['work']==k and 'tree_hash' in r})<=1
    output.mkdir(exist_ok=True,parents=True)
    with (output/'samples.csv').open('w',newline='') as stream:
        writer=csv.DictWriter(stream,fieldnames=list(dict.fromkeys(k for r in rows for k in r)),lineterminator='\n')
        writer.writeheader()
        writer.writerows(rows)
    print('observed',len(rows),'excluded',[(x['case'],x['exclude']) for x in rows if x['exclude']])
    results=defaultdict(list)
    for x in rows:
        if not x['exclude']:results[x['work'],x['src'],x['alg']].append(x)
    for k in kinds:
        for i in [1,2]:
            print(k,i,' '.join(f"{alg}({len(z)})={st.median(r['gbps'] for r in z):.2f}" for alg in names if (z:=results.get((k,i,alg)))))
    return results,rows

def report(results,rows,output):
    lines=[]
    kind=profile(base/rows[0]['batch'])
    intermediate=kind=='final'
    add=lines.append
    def med(z,k):return st.median(r[k] for r in z)
    add('# CPNetFlux 和 Globus GridFTP 双向实测明细\n')
    add('每行独立统计。1→2 表示 R770-1 向 R770-2 发送。速率单位为 Gbps，所有计时均从客户端启动到退出。每个数据集每方向选择实测中位数最高的 GridFTP 配置作表一参照。表二保留全部配置。仅在相同负载和方向内比较。CP 旧版为 2efa6acb1，新版为 ad7565575。GridFTP 1、4、8 表示请求并行流数，4 + 1 MiB 是请求 1 MiB TCP 缓冲的四流组。目录另请求 4 路文件并发。条件和限制见[主报告](../../tasks/2026-12-15-receive-compare.md)。\n')
    add('## 下载吞吐对照\n')
    add('|工作集|方向|旧 CP|新 CP|新旧中位数变化|GridFTP 组|GridFTP|新 CP / GridFTP|')
    add('|---|---|---:|---:|---:|---|---:|---:|')
    for k in kinds:
        for i in [1,2]:
            if not results.get((k,i,'cp')):continue
            c=med(results[k,i,'cp'],'gbps')
            old=med(results[k,i,'old'],'gbps')
            g,who=max((med(z,'gbps'),alg) for (a,b,alg),z in results.items() if a==k and b==i and alg.startswith('g'))
            add(f'|{kinds[k]}|{i}→{3-i}|{old:.3f}|{c:.3f}|{100*(c/old-1):+.1f}%|{names[who]}|{g:.3f}|{c/g:.2f}×|')
    data=[(k,i,alg,z) for k in kinds for i in (1,2) for alg in names if (z:=results.get((k,i,alg)))]
    add('\n## 吞吐与耗时\n')
    add('速率和文件数按源有效数据计算。CV 为总体标准差除以平均值。目标验算为客户端退出后独立打开、校验长度和 SHA-256 的秒数。小样本不推断尾延迟或显著性。逐次计数见[原始指标表](samples.csv)。\n')
    add('|工作集|方向|程序|n|逐次 Gbps|中位|CV|中位秒|文件/秒|目标验算秒|')
    add('|---|---|---|---:|---|---:|---:|---:|---:|---:|')
    for k,i,alg,z in data:
        vals=[r['gbps'] for r in z]
        prefix=f'|{kinds[k]}|{i}→{3-i}|{names[alg]}|{len(z)}|'
        add(prefix+' / '.join(f'{v:.3f}' for v in vals)+f"|{st.median(vals):.3f}|{100*st.pstdev(vals)/st.mean(vals):.1f}%|{med(z,'seconds'):.4f}|{med(z,'files_s'):.2f}|{med(z,'sha_s'):.4f}|")
    add('\n## 数据连接和网卡\n')
    add('连接为任务内观测到的不同数据套接字数范围，包含先后开闭的连接。重传段和重传字节为发送侧 TCP 销毁事件总计。窗口受限为每次数据连接接收窗口受限微秒数之和除以忙时之和后取中位。OOB 为接收口 rx_out_of_buffer 的累计增量，可能与 TCP 重传指向同一事件。接口增量含协议流量，计数窗口比客户端略长。\n')
    add('|工作集|方向|程序|数据套接字|重传段|重传 MiB|窗口受限|OOB|接收口字节/有效字节|')
    add('|---|---|---|---:|---:|---:|---:|---:|---:|')
    for k,i,alg,z in data:
        ns=[r['flows'] for r in z]
        add(f"|{kinds[k]}|{i}→{3-i}|{names[alg]}|{min(ns)}–{max(ns)}|{sum(r['retrans'] for r in z)}|{sum(r['retrans_bytes'] for r in z)/2**20:.3f}|{med(z,'rwnd_pct'):.1f}%|{sum(r['oob'] for r in z)}|{med(z,'rx_bytes')/z[0]['bytes']:.3f}|")
    add('\n## 资源\n')
    add('中位数。主机 CPU 秒取两端 /proc/stat 包含软中断的活动增量，窗口包含启动、采集及约 85 ms 回收等待，受主机背景负载影响。CP 客户端承担接收工作，GridFTP 客户端只做第三方控制，故进程 CPU、轻微缺页和主动切换只能在同一角色内对照。小文件按 GiB 归一化会放大固定开销。\n')
    add('|工作集|方向|程序|发端主机 CPU 秒|收端主机 CPU 秒|双端 CPU 秒/GiB|双端软中断秒|客户端用户秒|客户端系统秒|客户端轻微缺页|主动切换|')
    add('|---|---|---|---:|---:|---:|---:|---:|---:|---:|---:|')
    for k,i,alg,z in data:
        add(f'|{kinds[k]}|{i}→{3-i}|{names[alg]}|'+''.join(f'{med(z,key):.3f}|' for key in ['tx_cpusec','rx_cpusec','host_cpu_gib','softirq_s','client_user_s','client_sys_s'])+f"{med(z,'minflt'):.0f}|{med(z,'voluntary'):.0f}|")
    add('\n## 端到端时间与接收窗口\n')
    add('含复核速率使用每次客户端墙钟加该次独立目标 SHA-256 审计时间计算。两端已提前生成、验算同一源。T 指完成一次客户端传输所需时间。RTT 为套接字关闭时各连接的中位数，再对各次取中位。传输期间 RTT 可能与该值不同。未按流数平均速率。\n')
    add('|工作集|方向|程序|T 最快秒|T 最慢秒|含目标复核 Gbps|发送缓冲受限|末次 RTT μs|未命中计数合计|物理丢弃合计|')
    add('|---|---|---|---:|---:|---:|---:|---:|---:|---:|')
    for k,i,alg,z in data:
        full=st.median(r['bytes']*8e-9/(r['seconds']+r['sha_s']) for r in z)
        times=[r['seconds'] for r in z]
        add(f"|{kinds[k]}|{i}→{3-i}|{names[alg]}|{min(times):.4f}|{max(times):.4f}|{full:.3f}|{med(z,'sndbuf_pct'):.1f}%|{med(z,'close_rtt_us'):.1f}|{sum(r['missed'] for r in z)}|{sum(r['rx_discards_phy'] for r in z)}|")
    add('\n## CP 接收端开销\n')
    add('客户端报告各指标的中位数。目录清单与文件分块检查点分开记，以下仅含目录清单。树摘要时间已含在整进程计时里。末次 NAPI ID 数是各接收套接字最后观测到的不同 NAPI ID 的数量，只能作为分布线索。\n')
    add('|工作集|方向|程序|清单快照数|清单总字节|清单写入 ms|清单锁等待 ms|树摘要 ms|末次 NAPI ID 数|')
    add('|---|---|---|---:|---:|---:|---:|---:|---:|')
    for k,i,alg,z in data:
        if alg.startswith('g'):continue
        add(f'|{kinds[k]}|{i}→{3-i}|{names[alg]}|'+''.join(f'{med(z,key)*scale:.3f}|' for key,scale in [
            ('tree_manifest_snapshots',1),('tree_manifest_serialized_bytes',1),('tree_manifest_write_seconds',1000),
            ('tree_manifest_state_lock_wait_seconds',1000),('summary_tree_hash_seconds',1000),('last_napi_count',1)]))
    add('\n## 纳入审计\n')
    bad=[x for x in rows if x['exclude']]
    add(f'完成且校验一致 {len(rows)} 次，排除 {len(bad)} 次。主表保留 {len(rows)-len(bad)} 次。重传和 OOB 没有作为筛选速度的条件。')
    add('\n\n接收未命中计数为 rx_missed_errors，物理丢弃为 rx_discards_phy。上表仅含纳入样本，排除项保留在 CSV。')
    if intermediate:
        lines[0]='# CPNetFlux 和 Globus GridFTP 中间版本，保留回退结果\n'
        lines[1]=lines[1].replace('ad7565575','bfc5d7b5f').replace('../../tasks/','../../../tasks/')
    elif kind=='confirm':
        lines[0]='# CPNetFlux 和 Globus GridFTP 全流数对照，含单帧同步候选\n'
        lines[1]=lines[1].replace('../../tasks/','../../../tasks/')
    else:
        lines[1]=lines[1].replace('ad7565575','5e03d98c9')
        lines[1]=lines[1].replace('4 + 1 MiB 是请求 1 MiB TCP 缓冲的四流组。','按前轮最快配置集合复测未受改动影响的大文件组，完整选择依据见[全流数对照](sweep/README.md)。')
    for x in bad:add(f"\n- {x['batch']}/{x['case']}，{x['exclude']}，接收物理丢弃 {x['rx_discards_phy']}，重传段 {x['retrans']}，OOB {x['oob']}，{x['gbps']:.3f} Gbps")
    (output/'README.md').write_text('\n'.join(lines)+'\n')
def report_changes(results,rows,output):
    lines=['# 接收端开关拆分与独立复验','',
           '各列为中位数，逐次吞吐列保留全部纳入值。耗时和摘要用毫秒。双端 SHA-256 校验一致，数据在 [samples.csv](samples.csv)。',
           '小文件四组均用 ad7565575。每文件线程等价于显式 queued，单帧同步使用自动策略。原排序显式选择 original，缓存使用默认 cached。两者都重新读取小文件内容。其余负载旧版 2efa6acb1 和新版 ad7565575 均不指定调优选项。','',
           '|负载|方向|策略|次数|逐次 Gbps|中位 Gbps|整进程 ms|树摘要 ms|客户端 CPU 秒|主动切换|文件/秒|',
           '|---|---|---|---:|---|---:|---:|---:|---:|---:|---:|']
    opts={'prior':'每文件线程，原排序','raw':'单帧同步，原排序','queued':'每文件线程，缓存','cp':'单帧同步，缓存'}
    def med(z,k):return st.median(r[k] for r in z)
    for k in ('tiny','small','mix','one','large'):
        for h in (1,2):
            for alg,title in (opts if k in ('tiny','small') else {'old':'旧版','cp':'新版'}).items():
                z=results[k,h,alg]
                if not z:continue
                cpu=st.median(r['client_sys_s']+r['client_user_s'] for r in z)
                trials=' / '.join(f"{r['gbps']:.3f}" for r in z)
                lines.append(f"|{kinds[k]}|{h}→{3-h}|{title}|{len(z)}|{trials}|{med(z,'gbps'):.3f}|{med(z,'seconds')*1000:.2f}|{med(z,'summary_tree_hash_seconds')*1000:.2f}|{cpu:.4f}|{med(z,'voluntary'):.0f}|{med(z,'files_s'):.2f}|")
    lines.extend(['','## 同轮对照','',
        '每项为每轮两组有效吞吐的比值减一，再取中位。括号内为正收益轮数和有效配对轮数。小样本用于判断方向。','',
        '|负载|方向|保持每文件线程，加路径缓存|保持单帧同步，加路径缓存|保持原排序，取消线程|保持缓存，取消线程|',
        '|---|---|---:|---:|---:|---:|'])
    for k in ('tiny','small'):
        for h in (1,2):
            def effect(first,second):
                old={r['trial']:r['gbps'] for r in results[k,h,first]}
                diff=[r['gbps']/old[r['trial']]-1 for r in results[k,h,second] if r['trial'] in old]
                return f'{100*st.median(diff):+.1f}% ({sum(v>0 for v in diff)}/{len(diff)})'
            lines.append(f"|{kinds[k]}|{h}→{3-h}|"+'|'.join(effect(a,b) for a,b in [('prior','queued'),('raw','cp'),('prior','raw'),('queued','cp')])+'|')
    bad=[x for x in rows if x['exclude']]
    lines.extend(['',f"共校验 {len(rows)} 次，排除 {len(bad)} 次。仅纳入同一组内完整、通过审计的样本。"])
    for x in bad:lines.append(f"\n- {x['case']}，{x['exclude']}，{x['gbps']:.3f} Gbps")
    (output/'README.md').write_text('\n'.join(lines)+'\n')

if __name__=='__main__':
    if not __debug__:raise SystemExit('assertions required')
    if len(sys.argv)!=2 or not sys.argv[1].replace('-','').isalnum():
        raise SystemExit('Specify a single batch name')
    batch=profile(base/('rx-'+sys.argv[1]))
    assert batch in ('final','confirm','changes','accepted','repeat')
    for group in sys.argv[1:]:
        assert (base/('rx-'+group)/'end.json').exists(),group
    folder=base/('audit' if sys.argv[1]==batch else 'audit-'+sys.argv[1])
    if batch=='confirm':folder=folder/'sweep'
    if batch=='final':folder=folder/'intermediate'
    if batch=='repeat':
        folder=folder/'repeat'
        results,rows=process(sys.argv[1:],folder)
        lines=['# 1 GiB 单文件独立复验','',
               '最终版 5e03d98c9 与基线 2efa6acb1。按同轮配对计算变化中位数，不向主矩阵补数。单位 Gbps。[逐次证据](samples.csv)','',
               '|方向|完整配对|旧版逐次|新版逐次|旧版中位数|新版中位数|同轮相对变化中位|新版较快|',
               '|---|---:|---|---|---:|---:|---:|---:|']
        for h in (1,2):
            def values(alg):
                return {x['trial']:x['gbps'] for x in results['one',h,alg]}
            old=values('old')
            cp=values('cp')
            both=sorted(set(old)&set(cp))
            ratios=[cp[i]/old[i]-1 for i in both]
            def series(z):return ' / '.join(f'{z[i]:.3f}' for i in both)
            def med(z):return st.median(z[i] for i in both)
            lines.append(f'|{h}→{3-h}|{len(both)}|{series(old)}|{series(cp)}|{med(old):.3f}|{med(cp):.3f}|{100*st.median(ratios):+.1f}%|{sum(d>0 for d in ratios)}/{len(both)}|')
        bad=[r for r in rows if r['exclude']]
        lines.append(f"\n校验一致 {len(rows)} 次，排除 {len(bad)} 次。")
        for x in bad:lines.append(f"- {x['case']}，{x['exclude']}")
        (folder/'README.md').write_text('\n'.join(lines)+'\n')
    elif batch=='changes':
        folder=folder/'changes'
        report_changes(*process(sys.argv[1:],folder),folder)
    else:
        report(*process(sys.argv[1:],folder),folder)
