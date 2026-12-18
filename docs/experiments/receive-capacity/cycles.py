"""Classify client-only sampled stacks without exporting addresses. Run on R1."""
from pathlib import Path
import collections,re,shlex,subprocess as sp,sys
from audit import audit,save

def classify(root, row):
    assert re.fullmatch(r"rx-perfcycles-cap[12]",root.name)
    name=Path(row['file']).with_suffix('.data')
    assert re.fullmatch(r'double-[12]-0-[a-z]+\.data',name.name)
    cmd=['sudo','-n','/usr/bin/perf','script','-i',str(root.resolve()/name),
        '-F','comm,event,ip,sym,dso']
    if row['dst']==2:
        cmd=['ssh','-n','-o','BatchMode=yes','r770-2',shlex.join(cmd)]
    bins=collections.Counter()
    leaf=collections.Counter()
    lock=collections.Counter()
    def accept():
        if not stack or not comm.startswith('cpnetflux'):return
        frames=' '.join(stack)
        if re.search(r'net_rx_action|napi_poll|handle_softirqs|do_softirq|irq_exit_rcu|common_interrupt',frames):bucket='irq'
        elif re.search(r'madvise|collapse_file|collapse_pte_mapped_thp|collapse_huge_page|collapse_pmd|collapse_shmem',frames):bucket='advice'
        elif re.search(r'shmem_|filemap_fault|do_fault|handle_mm_fault|do_user_addr_fault|exc_page_fault|__get_user_pages|fault_in|do_anonymous_page',frames):bucket='fault'
        elif re.search(r'unmap|zap_|tlb_|do_munmap',frames):bucket='unmap'
        elif re.search(r'copy_user|copy_to_iter|copy_from_iter|copy_mc_|rep_movs',frames):bucket='copy'
        elif re.search(r'tcp_|inet_|skb_|__sys_recv|__sock_|sock_read_iter|__x64_sys_readv',frames):bucket='network'
        else:bucket='other'
        bins[bucket]+=1
        leaf[stack[0]]+=1
        if stack[0]=='native_queued_spin_lock_slowpath':
            parent=next((s for s in stack if not re.search(r'spin|queued|lock_irq|_raw_|^__lock|^__pv',s)),'other')
            lock[parent]+=1
    comm=''
    stack=[]
    with sp.Popen(cmd,stdout=sp.PIPE,text=True,errors='replace') as p:
        for line in p.stdout:
            if ' cycles:pp:' in line and not line.startswith('\t'):
                accept()
                comm=line.split(' cycles:pp:')[0].strip()
                stack=[]
            elif line.startswith('\t'):
                cols=line.split()
                if len(cols)>1:stack.append(cols[1] if re.match('[A-Za-z_]',cols[1]) else 'unknown')
        accept()
        assert p.wait()==0
    n=sum(bins.values())
    assert n>1000 and n==sum(leaf.values())
    return dict(dst=row['dst'],mode=row['mode'],coverage=row['coverage'],samples=n,
        **{k:bins[k] for k in ('irq','advice','fault','unmap','copy','network','other')},
        **{k:leaf[k] for k in ('kernel_init_pages','collapse_file','_copy_to_iter','native_queued_spin_lock_slowpath','unknown')},
        cache_lock=lock['shmem_add_to_page_cache'])
if __name__=='__main__':
    data=[classify(Path(name),row) for name in sys.argv[2:] for row in audit(Path(name))]
    save(Path(sys.argv[1])/'cycles.csv',data)
