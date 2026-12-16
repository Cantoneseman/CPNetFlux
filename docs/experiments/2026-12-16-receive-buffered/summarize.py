"""Summarize process-only perf stacks, without recording addresses in reports."""
import collections, json, re, sys
C=collections.Counter
calls,leaves,locks,groups,stacks,comms=C(),C(),C(),C(),C(),C()
# Report the exact slowpath attributions separately from the spin-symbol heuristic.
contended=C()
def sample(comm,stack):
    if not stack:return
    comms[comm]+=1
    if not comm.startswith("cpnetflux"):return
    s=" ".join(stack)
    calls.update(sorted(set(stack)))
    leaves[stack[0]]+=1
    locked=bool(re.search('spin_lock|spin_slow|lock_contended|queued_spin|native_queued|lockref|pv_queued',stack[0]))
    if locked:
        parent=next((x for x in stack if not re.search("spin|queued|lock_irq|_raw_|^__lock|^__pv",x)),"other")
        locks[parent]+=1
        if stack[0]=="native_queued_spin_lock_slowpath":
            contended[parent]+=1
        stacks['/'.join(stack[:6])]+=1
    if re.search('net_rx_action|napi_poll|handle_softirqs|do_softirq|irq_exit_rcu|common_interrupt',s):group='irq'
    elif re.search('shmem_|filemap_fault|do_fault|handle_mm_fault|do_user_addr_fault|exc_page_fault|__get_user_pages|fault_in|do_anonymous_page',s):group='fault'
    elif re.search('unmap|zap_|tlb_|do_munmap',s):group='unmap'
    elif re.search('copy_user|copy_to_iter|copy_from_iter|copy_mc_|rep_movs|memcpy|memmove',s):group='copy'
    elif re.search('tcp_|inet_|skb_|__sys_recv|__sock_|sock_read_iter|__x64_sys_readv',s):group='network'
    else:group='rest'
    groups[group]+=1
    if locked:groups['spin_in_'+group]+=1
event=sys.argv[1] if len(sys.argv)>1 else 'cpu-clock'
assert event in ('cpu-clock','cycles:pp')
marker=' '+event+':'
comm,stack='',[]
for line in sys.stdin:
    if marker in line and not line.startswith('\t'):
        sample(comm,stack)
        comm,stack=line.strip().split(marker)[0].strip(),[]
    elif line.startswith('\t'):
        fields=line.split()
        if len(fields)>1:stack.append(fields[1][:95])
sample(comm,stack)
n=sum(leaves.values())
assert n>0,comms
def keep(counter, count, *keys):
    return dict(counter.most_common(count)) | {key:counter[key] for key in keys}
parents=("shmem_add_to_page_cache","dquot_add_space","__dquot_alloc_space")
report=dict(samples=n,processes=dict(comms),exclusive=groups,
            leaf=keep(leaves,45,"native_queued_spin_lock_slowpath","_raw_spin_unlock_irq"),
            stack=keep(calls,120,"shmem_fault"),spin=keep(locks,20,*parents),
            contended=keep(contended,20,*parents),spin_paths=dict(stacks.most_common(8)))
print(json.dumps(report,indent=1))
