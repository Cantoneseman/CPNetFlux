"""Audit this fixed-commit experiment, keeping interrupted batches distinct."""
import json,csv,statistics as st,sys,hashlib
from pathlib import Path
from collections import Counter,defaultdict
base=Path(__file__).resolve().parent
rows=[]
for batch in sys.argv[1:]:
 d=base/('rx-'+batch)
 assert json.loads((d/'start.json').read_text())==json.loads((d/'end.json').read_text())
 assert all(json.loads((d/f'clean{i}.json').read_text())['tmpfs'] for i in (1,2))
 for p in sorted(d.glob('double-[12]-[0-9]*-*.json')):
  r=json.loads(p.read_text());q=r['result'];cp=q['report'];n=r['bytes'];src=str(r['src']);dst=str(3-r['src'])
  assert 'gbps' in r and q['rc']==0 and cp['result']=='pass'
  ref=json.loads((d/f'double-source-{src}.json').read_text())
  assert r['target']['hashes']==ref['hashes'] and r['target']['sha']==ref['sha']
  assert cp['bytes_transferred']==n and cp['completed_files']==1 and n==16*2**30
  assert cp['data_transport']=='tcp' and cp['actual_transport']=='v3'
  assert cp['checksum_algorithm']=='crc32c' and cp['compression_policy']=='off'
  assert cp['data_frame_logical_bytes']==262144 and cp['connections']==8
  assert cp['summary_tree_hash_source']=='verified_chunks'
  assert not cp['resume_skipped_bytes'] and not cp['recovery_payload_bytes']
  copied=r['alg'] in ('hcopy','handoff_copy')
  assert cp['handoff_copy_bytes']==cp['buffered_tmpfs_bytes']==(n if copied else 0)
  assert cp['handoff_readv_bytes']==(0 if copied else n)
  assert cp['receive_handoff_interval_bytes']==4*2**20
  assert not cp['worker_readv_bytes'] and not cp['pool_readv_bytes']
  assert q['argv'][0].endswith('/b7049716a/bin/cpnetflux')
  lanes=[x for x in cp['lane_endpoints'] if x['data_connections']]
  assert [x['channel_index'] for x in lanes]==list(range(8))
  assert all(x['data_local_address']=='192.168.100.'+dst and x['data_peer_address']=='192.168.100.'+src for x in lanes)
  phase='--phase-timing' in q['argv']
  assert phase != batch.startswith('stock')
  expected={'CPNETFLUX_EXPERIMENTAL_TMPFS_WRITE':'handoff_copy' if copied else 'handoff'}
  if phase:expected['CPNETFLUX_TMPFS_WINDOWS']='1'
  assert q['mode_env']==expected
  delta=lambda h,k:r['after'][h][0][k]-r['before'][h][k]
  tx,rx=r['after'][src][1],r['after'][dst][1]
  data=[x for x in tx if 59000<=x['local_port']<59016]
  peers=[x for x in rx if 59000<=x['peer_port']<59016]
  reasons=[]
  if any(x['local_port']!=46500 and x not in data for x in tx) or any(x['peer_port']!=46500 and x not in peers for x in rx):reasons.append('shared')
  if len(data)!=8 or len(tx)!=16 or len(rx)!=16:reasons.append('flows')
  if Counter((x['local_port'],x['peer_port']) for x in data)!=Counter((x['peer_port'],x['local_port']) for x in peers):reasons.append('endpoints')
  add=lambda k:sum(x[k] for x in data)
  if not (n<=add('bytes_acked')<=1.04*n and n<=sum(x['bytes_received'] for x in peers)<=1.04*n):reasons.append('bytes')
  for h in (src,dst):
   if delta(h,'swapout'):reasons.append('swap')
   if any(delta(h,k) for k in ('rx_errors','tx_errors','rx_crc_errors','rx_crc_errors_phy','tx_errors_phy','rx_discards_phy','tx_discards_phy') if k in r['before'][h]):reasons.append('physical')
  forward=(delta(src,'tx_bytes'),delta(dst,'rx_bytes'));reverse=(delta(src,'rx_bytes'),delta(dst,'tx_bytes'))
  if min(forward)<n or max(forward)>1.1*n or max(reverse)>.02*n:reasons.append('interface_bytes')
  c=q['client']
  row=dict(batch=batch,label=r['label'],src=int(src),rep=r['i'],mode='copy' if copied else 'direct',phase=phase,
   exclude=','.join(reasons),gbps=n*8e-9/q['seconds'],seconds=q['seconds'],
   user_s=c['ru_utime'],system_s=c['ru_stime'],minor=c['ru_minflt'],major=c['ru_majflt'],
   oob=delta(dst,'rx_out_of_buffer'),missed=delta(dst,'rx_missed_errors'),retrans=add('retrans_total'),
   rwnd_pct=100*add('rwnd_limited_us')/max(1,add('busy_time_us')),softnet_drops=delta(dst,'softnet'),
   raw_sha256=hashlib.sha256(p.read_bytes()).hexdigest())
  if phase:
   fs=cp['file_timings'];ms=[x['mapped_write'] for x in fs]
   assert all(x['receiver_payload_execution']=='handoff' and x['receive_pool_workers']==24 for x in fs)
   assert all(x['receiver_write_backend']==('tmpfs_handoff_copy' if copied else 'tmpfs_handoff_readv') for x in fs)
   assert all(x['map_calls']==x['unmap_calls'] and x['active_mapped_bytes']==0 for x in ms)
   assert sum(x['direct_received_bytes'] for x in ms)==(0 if copied else n)
   assert sum(x['written_bytes'] for x in ms)==(n if copied else 0)
   assert not any(x['page_preparation']['batches'] for x in ms)
   assert all(x['payload_pipeline_depth']==0 and x['stage_execution']['payload_ownership_bound_bytes']<=64*2**20 for x in fs)
   row['handoffs']=sum(x['receive_handoffs'] for x in fs)
  rows.append(row)
keys=list(dict.fromkeys(k for r in rows for k in r))
with (base/'samples.csv').open('w') as f:
 w=csv.DictWriter(f,keys,lineterminator="\n");w.writeheader();w.writerows(rows)
for batch in sys.argv[1:]:
 for src in (1,2):
  rs=[r for r in rows if r['batch']==batch and r['src']==src]
  if not rs:continue
  valid=[]
  for rep in sorted(set(r['rep'] for r in rs)):
   pair=[r for r in rs if r['rep']==rep]
   if len(pair)==2 and not any(r['exclude'] for r in pair):valid+=pair
  print(batch,'src',src,'rows',len(rs),'paired',len(valid)//2,'excluded',[(r['label'],r['exclude']) for r in rs if r['exclude']])
  for mode in ('direct','copy'):
   cells=[r for r in valid if r['mode']==mode]
   if not cells:continue
   print(mode,{k:round(st.median(r[k] for r in cells),3) for k in ('gbps','user_s','system_s','minor','oob','retrans','rwnd_pct')},'range',[round(min(r['gbps'] for r in cells),3),round(max(r['gbps'] for r in cells),3)],'sum_oob',sum(r['oob'] for r in cells),'sum_retrans',sum(r['retrans'] for r in cells))
  ratios=[]
  for rep in sorted(set(r['rep'] for r in valid)):
   pair={r['mode']:r for r in valid if r['rep']==rep}
   ratios.append(100*(pair['copy']['gbps']/pair['direct']['gbps']-1))
  if ratios:print('paired_gain_pct',ratios,'median',st.median(ratios))
