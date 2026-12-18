"""Classify receiver-only cycle samples. Export counts, never addresses."""
from collections import Counter
from pathlib import Path
import hashlib
import re
import shlex
import subprocess
import sys

from audit_cost import MODES, REV, SIZE, read, save


def classify(stack):
    text = ' '.join(stack)
    irq = bool(re.search(r'net_rx_action|napi_poll|handle_softirqs|do_softirq|irq_exit_rcu|common_interrupt',text))
    copy = bool(re.search(r'copy_user|copy_to_iter|copyout|copy_mc_|rep_movs|copy_to_user|copy_page_to_iter',text))
    readv = bool(re.search(r'sys_readv|do_readv|vfs_readv|sock_read_iter',text))
    recv = bool(re.search(r'sys_recvfrom|sys_recvmsg|__sys_recv|tcp_recvmsg|inet_recvmsg',text))
    release = bool(re.search(r'skb_release|kfree_skb|consume_skb|page_pool_put|skb_free|__free_skb',text))
    if irq:
        return 'irq'
    if readv or recv:
        if copy:
            return 'readv_copy' if readv else 'recv_copy'
        if release:
            return 'skb_release'
        if re.search(r'spin_lock|queued_spin|__lock_text',text):
            return 'receive_lock'
        if re.search(r'tcp_cleanup_rbuf|tcp_send_ack|tcp_transmit_skb|tcp_rcv_space_adjust',text):
            return 'ack_window'
        if re.search(r'sk_wait_data|finish_task_switch|schedule_timeout|__schedule',text):
            return 'receive_schedule'
        return 'readv_other' if readv else 'recv_other'
    if re.search(r'madvise|collapse_file|collapse_huge_page|collapse_pmd|collapse_shmem',text):
        return 'advice'
    if re.search(r'shmem_|filemap_fault|do_fault|handle_mm_fault|do_user_addr_fault|__get_user_pages',text):
        return 'fault'
    if re.search(r'unmap|zap_|tlb_|do_munmap',text):
        return 'unmap'
    if copy:
        return 'other_copy'
    return 'other'


def profile(path, host):
    cmd = ['sudo','-n','/usr/bin/perf','script','-i',str(path),'-F','comm,event,ip,sym,dso']
    if host=='2':
        cmd=['ssh','-n','-o','BatchMode=yes','r770-2',shlex.join(cmd)]
    bins, leaves = Counter(), Counter()
    comm, stack = '', []
    def accept():
        if stack and comm.startswith('cpnetflux'):
            bins[classify(stack)] += 1
            leaves[stack[0]] += 1
    with subprocess.Popen(cmd, stdout=subprocess.PIPE, text=True, errors='replace') as proc:
        for line in proc.stdout:
            if ' cycles:pp:' in line and not line.startswith('\t'):
                accept()
                comm=line.split(' cycles:pp:')[0].strip()
                stack=[]
            elif line.startswith('\t'):
                cols=line.split()
                if len(cols)>1:
                    stack.append(cols[1] if re.match('[A-Za-z_]',cols[1]) else 'unknown')
        accept()
        assert proc.wait()==0
    assert sum(bins.values())==sum(leaves.values())>1000
    return bins, leaves


def main(raw, out):
    rows, symbols = [], []
    for dst in ('2','1'):
        src=str(3-int(dst))
        mode=MODES[dst]
        root=raw/('rx-perfcycles-cost'+dst)
        file=root/f'gb25-{src}-0-{mode}.json'
        r=read(file)
        report=r['result']['report']
        stamp=read(root/(REV[:9]+'.json'))
        assert stamp==(raw/(REV[:9]+'.id')).read_text() and stamp.splitlines()[0]==REV
        assert read(root/'start.json')==read(root/'end.json')==read(raw/('rx-diag-cost'+dst)/'start.json')
        assert all(read(root/('clean'+h+'.json'))=={'tmpfs':True} for h in '12')
        assert r['result']['profile'] and r['result']['rc']==0 and report['result']=='pass'
        assert r['alg']==mode and str(r['src'])==src and r['bytes']==SIZE==report['bytes_transferred']
        assert report['actual_transport']=='v3' and report['data_transport']=='tcp'
        assert report['checksum_algorithm']=='crc32c' and report['connections']==8
        assert report['receiver_policy']['manifest_flush_interval_chunks']==16
        assert report['receiver_policy']['range_checkpoint_batch_chunks_effective']==256
        assert not report['data_tls_verified'] and not report['control_tls_verified']
        assert len(report['file_timings'])==32
        assert read(root/f'gb25-source-{src}.json')['hashes']==r['target']['hashes']==read(
            raw/('rx-diag-cost'+dst)/f'gb25-source-{src}.json')['hashes']
        assert all(e['data_local_address']=='192.168.100.'+dst and e['data_peer_address']=='192.168.100.'+src
                   for e in report['lane_endpoints'] if e['data_connections'])
        bins, leaves=profile(file.resolve().with_suffix('.data'),dst)
        rows.append(dict(dst=dst,mode=mode,samples=sum(bins.values()),file=file.name,
                         sha256=hashlib.sha256(file.read_bytes()).hexdigest(),
                         coverage=100*r['folio_stats']['collapsed_bytes']/SIZE,
                         **{k:bins[k] for k in ('irq','readv_copy','recv_copy','skb_release','receive_lock',
                            'ack_window','receive_schedule','readv_other','recv_other','advice','fault',
                            'unmap','other_copy','other')},
                         **{k:leaves[k] for k in ('_copy_to_iter','kernel_init_pages','native_queued_spin_lock_slowpath','unknown')}))
        symbols.extend(dict(dst=dst,leaf=k,samples=v) for k,v in leaves.most_common(25))
    save(out/'cycles.csv',rows)
    save(out/'leaves.csv',symbols)


if __name__=='__main__':
    main(Path(sys.argv[1]),Path(sys.argv[2]))
