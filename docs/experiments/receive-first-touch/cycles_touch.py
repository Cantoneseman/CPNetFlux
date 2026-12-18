"""Receiver-only cycles:pp call-chain samples, separate from all paired runs."""
from collections import Counter
import hashlib
import re
import shlex
import subprocess
import sys
from pathlib import Path

from audit_touch import REV, read, save, SIZE, CUT


def classify(stack):
    text = ' '.join(stack)
    irq = bool(re.search(r'net_rx_action|napi_poll|handle_softirqs|do_softirq|irq_exit_rcu|common_interrupt',text))
    readv = bool(re.search(r'sys_readv|do_readv|vfs_readv|sock_read_iter',text))
    madvise = bool(re.search(r'madvise|madv_populate',text))
    fault = bool(re.search(r'do_fault|handle_mm_fault|do_user_addr_fault|__get_user_pages|shmem_fault|faultin_vma_page_range',text))
    add = 'shmem_add_to_page_cache' in text
    spin = bool(re.search(r'spin_lock|queued_spin|__lock_text',text))
    collapse = bool(re.search(r'collapse_file|collapse_huge_page|collapse_pmd|collapse_shmem',text))
    if irq:
        return 'irq', 'irq'
    where = 'readv' if readv else 'advice' if madvise else 'elsewhere'
    if add and spin:
        kind = 'cache_insert_spin'
    elif add:
        kind = 'cache_insert_other'
    elif spin:
        kind = 'other_spin'
    elif 'kernel_init_pages' in text or 'clear_page' in text:
        kind = 'page_init'
    elif collapse:
        kind = 'other_collapse'
    elif fault:
        kind = 'other_fault'
    elif re.search(r'copy_user|copy_to_iter|copyout|copy_mc_|rep_movs|copy_to_user|copy_page_to_iter',text):
        kind = 'other_copy'
    else:
        kind = 'other'
    return where, kind


def profile(path,host):
    # Same sampling format as the preceding TCP cost experiment.
    cmd=['sudo','-n','/usr/bin/perf','script','-i',str(path),'-F','comm,event,ip,sym,dso']
    if host=='2':
        cmd=['ssh','-n','-o','BatchMode=yes','r770-2',shlex.join(cmd)]
    bins,leaves=Counter(),Counter()
    comm,stack='',[]
    def record():
        if stack and comm.startswith('cpnetflux'):
            bins[classify(stack)]+=1
            leaves[stack[0]]+=1
    with subprocess.Popen(cmd,stdout=subprocess.PIPE,text=True,errors='replace') as proc:
        for line in proc.stdout:
            if ' cycles:pp:' in line and not line.startswith('\t'):
                record()
                comm=line.split(' cycles:pp:')[0].strip()
                stack=[]
            elif line.startswith('\t'):
                fields=line.split()
                if len(fields)>1:
                    stack.append(fields[1] if re.match('[A-Za-z_]',fields[1]) else 'unknown')
        record()
        assert proc.wait()==0
    assert sum(bins.values())==sum(leaves.values())>1000
    return bins,leaves


def main(raw,out):
    assert __debug__
    detail,overview,leaders=[],[],[]
    for dst in ('2','1'):
        src=str(3-int(dst))
        root=raw/('rx-perfcycles-touch'+dst)
        stamp=read(root/(REV[:9]+'.json'))
        assert stamp==(raw/(REV[:9]+'.id')).read_text() and stamp.splitlines()[0]==REV
        baseline=raw/('rx-diag-touch'+dst)
        assert read(root/'start.json')==read(root/'end.json')==read(baseline/'start.json')
        assert all(read(root/('clean'+h+'.json'))=={'tmpfs':True} for h in '12')
        assert len(list(root.glob('gb25-?-?-*.json')))==2
        for name in ('sync','demand'):
            mode=name+('packedsmarttaper' if dst=='1' else 'packedoverlap6stripetaper')
            path=root/f'gb25-{src}-0-{mode}.json'
            r=read(path)
            result=r['result']
            report=result['report']
            assert result['profile'] and result['rc']==0 and report['result']=='pass'
            assert result['mode_env']['CPNETFLUX_EXPERIMENTAL_RX_TAIL']==name
            assert r['alg']==mode and str(r['src'])==src and r['bytes']==SIZE==report['bytes_transferred']
            assert report['actual_transport']=='v3' and report['data_transport']=='tcp'
            assert report['checksum_algorithm']=='crc32c' and report['connections']==8
            assert report['receiver_policy']['manifest_flush_interval_chunks']==16
            assert report['receiver_policy']['range_checkpoint_batch_chunks_effective']==256
            assert not report['data_tls_verified'] and not report['control_tls_verified']
            assert len(report['file_timings'])==32
            pages=[t['mapped_write']['page_preparation']for t in report['file_timings']]
            assert all(p['planned_base_offset']==CUT for p in pages)
            assert sum(p['collapsed_bytes']+p['demand_bytes']+p['frame_bytes']for p in pages)==SIZE
            assert (sum(p['demand_bytes']for p in pages)>0)==(name=='demand')
            assert read(root/f'gb25-source-{src}.json')['hashes']==r['target']['hashes']==read(
                baseline/f'gb25-source-{src}.json')['hashes']
            assert all(e['data_local_address']=='192.168.100.'+dst and e['data_peer_address']=='192.168.100.'+src
                       for e in report['lane_endpoints'] if e['data_connections'])
            bins,leaves=profile(path.resolve().with_suffix('.data'),dst)
            total=sum(bins.values())
            row=dict(dst=dst,mode=name)
            for (site,kind),count in sorted(bins.items()):
                detail.append(dict(**row,site=site,kind=kind,samples=count,pct=count*100/total))
            for symbol,n in sorted(leaves.items(),key=lambda pair:(-pair[1],pair[0]))[:25]:
                leaders.append(dict(**row,symbol=symbol,samples=n))
            overview.append(dict(**row,file=path.name,sha256=hashlib.sha256(path.read_bytes()).hexdigest(),
                                 samples=total,unknown=leaves['unknown'],gbps=r['gbps'],
                                 coverage=100*r['folio_stats']['collapsed_bytes']/SIZE,
                                 failures=r['folio_stats']['failures'],
                                 **{kind:sum(n for (_,k),n in bins.items() if k==kind)
                                    for kind in ('irq','cache_insert_spin','cache_insert_other','other_spin',
                                                 'page_init','other_collapse','other_fault','other_copy','other')}))
    save(out/'cycles.csv',overview)
    save(out/'stacks.csv',detail)
    save(out/'leaves.csv',leaders)


if __name__=='__main__':
    main(Path(sys.argv[1]),Path(sys.argv[2]))
