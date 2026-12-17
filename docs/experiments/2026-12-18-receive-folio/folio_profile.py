"""Summarize only the two CPNetFlux client recordings per direction, without storing IPs."""
import sys, subprocess as sp, re, json, collections, csv
from pathlib import Path
if not __debug__:raise RuntimeError('checks require Python without -O')
root=Path(sys.argv[1]).resolve() if len(sys.argv)>1 else Path(__file__).resolve().parent/'artifacts'/'rx-perfcycles-folio'
def process(src,alg):
    label=f'double-{src}-0-{alg}'
    row=json.loads((root/(label+'.json')).read_text())
    assert row['result']['profile'] and row['target']['hashes']==json.loads((root/f'double-source-{src}.json').read_text())['hashes']
    assert row['result']['report']['result']=='pass'
    cmd=['sudo','-n','/usr/bin/perf','script','-i',str(root/(label+'.data')),'-F','comm,event,ip,sym,dso']
    if src==1:cmd=['ssh','-n','-o','BatchMode=yes','r770-2',*cmd]
    groups=collections.Counter()
    caller=collections.Counter()
    names=collections.Counter()
    leaf=collections.Counter()
    by_adv=collections.Counter()
    def sample(comm,stack):
        if not stack or not comm.startswith('cpnetflux'):return
        s=' '.join(stack)
        leaf[stack[0]]+=1
        names.update(set(stack))
        if re.search('net_rx_action|napi_poll|handle_softirqs|do_softirq|irq_exit_rcu|common_interrupt',s):group='irq'
        elif re.search('madvise|collapse_file|collapse_pte_mapped_thp|collapse_huge_page|collapse_pmd|collapse_shmem',s):group='advice'
        elif re.search('shmem_|filemap_fault|do_fault|handle_mm_fault|do_user_addr_fault|exc_page_fault|__get_user_pages|fault_in|do_anonymous_page',s):group='fault'
        elif re.search('unmap|zap_|tlb_|do_munmap',s):group='unmap'
        elif re.search('copy_user|copy_to_iter|copy_from_iter|copy_mc_|rep_movs',s):group='copy'
        elif re.search('tcp_|inet_|skb_|__sys_recv|__sock_|sock_read_iter|__x64_sys_readv',s):group='network'
        else:group='other'
        groups[group]+=1
        if group=='advice':by_adv[stack[0]]+=1
        if stack[0]=='native_queued_spin_lock_slowpath':
            parent=next((x for x in stack if not re.search("spin|queued|lock_irq|_raw_|^__lock|^__pv",x)),"other")
            caller[parent]+=1
    comm,stack='',[]
    with sp.Popen(cmd,stdout=sp.PIPE,text=True,errors='replace') as proc:
        for line in proc.stdout:
            if ' cycles:pp:' in line and not line.startswith('\t'):
                sample(comm,stack)
                comm,stack=line.strip().split(' cycles:pp:')[0].strip(),[]
            elif line.startswith('\t'):
                z=line.split()
                if len(z)>1:stack.append(z[1][:95] if re.match('[A-Za-z_]',z[1]) else 'unknown')
        sample(comm,stack)
        assert proc.wait()==0
    n=sum(groups.values())
    assert n>1000
    data={'samples':n,'label':label,'exclusive':dict(groups),'lock_caller':dict(caller.most_common(25)),
          'advice_leaf':dict(by_adv.most_common(20)),'leaf':dict(leaf.most_common(25)),'stack':dict(names.most_common(100))}
    (root/(label+'.symbols')).write_text(json.dumps(data,indent=1))
    return dict(src=src,algo=alg,samples=n,**{k:groups[k] for k in ['irq','advice','fault','unmap','copy','network','other']},
        cache_lock=caller['shmem_add_to_page_cache'],quota_lock=caller['dquot_add_space']+caller['__dquot_alloc_space'],
        slowpath=leaf['native_queued_spin_lock_slowpath'],unknown_leaf=leaf['unknown'],coverage=row['folio_stats']['collapsed_bytes']/row['bytes'])
assert (root/'start.json').read_bytes()==(root/'end.json').read_bytes()
assert all(json.loads((root/f'clean{h}.json').read_text())['tmpfs'] for h in (1,2))
rows=[process(s,k) for s in (1,2) for k in ('auto','folio')]
with (root/'profiles.csv').open('w') as f:
    w=csv.DictWriter(f,fieldnames=rows[0].keys(),lineterminator='\n')
    w.writeheader()
    w.writerows(rows)
for row in rows:
    print(row['src'],row['algo'],row['samples'],{k:round(100*v/row['samples'],2) for k,v in list(row.items())[3:-1]},'coverage',round(100*row['coverage'],2))
