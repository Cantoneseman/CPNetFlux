"""Print Markdown tables from the audited CSVs."""
import csv
import statistics as st
import sys
from pathlib import Path

out = Path(sys.argv[1])
def read(name):
    return list(csv.DictReader((out/(name+'.csv')).open()))

def code(mode):
    return ('D' if mode.startswith('packedsmart') else 'B' if mode.startswith('packed')
            else 'C' if mode.startswith('smart') else 'A')

def table(title, headers, rows):
    print('###', title, end='\n\n')
    print('|'+'|'.join(headers.split())+'|')
    print('|---|'+'---:|'*(len(headers.split())-1))
    for row in rows:
        assert len(row)==len(headers.split()), row
        print('|'+'|'.join(map(str,row))+'|')
    print()

def numbers(row, fields):
    return [format(float(row[k]), fmt) for k,fmt in (s.split('/') for s in fields.split())]

def identity(r):
    return 'R'+r['dst']+' '+code(r['mode'])

def order(r):
    return (-int(r['dst']), code(r['mode']))

trials = read('trials')
groups = sorted([x for x in read('groups') if x['campaign'].startswith('bare-dispatch')],key=order)
timed = sorted([x for x in trials if not x['campaign'].startswith('bare-')],key=order)
bare = sorted([x for x in trials if x['campaign'].startswith('bare-dispatch')],key=lambda x:int(x['rep']))
if bare:
    def samples(r,k,fmt):
        return ' / '.join(format(float(x[k]),fmt) for x in bare if x['mode']==r['mode'])
    table('逐轮整文件吞吐及接收成本', '接收端与方案 四轮（Gbps） 中位数 标准差 CPU秒/GiB 轻缺页 整文件秒 SHA秒 合计秒 含SHA（Gbps）',
          [[identity(r),samples(r,'gbps','.2f')]+numbers(r,'gbps/.2f sd/.2f cpu_gib/.3f faults/.1f seconds/.3f sha_s/.3f with_sha_s/.3f with_sha_gbps/.2f') for r in groups])
    table('窗口、重传和接收缓冲', '接收端与方案 窗口受限% 重传段 重传字节 重传占比% 各轮OOB OOB合计 物理丢弃 各轮NAPI数',
          [[identity(r)]+numbers(r,'rwnd_pct/.2f retrans_sum/.0f rebytes_sum/.0f pct_all/.6f')+
           [samples(r,'oob','.0f'),r['oob_sum'],r['phy_sum'],samples(r,'napi_count','.0f')] for r in groups])
    effects=read('effects')
    data=[]
    for dst in ('2','1'):
        for item,label in [('packed_vs_base','B−A'),('service_vs_base','C−A'),('combined_vs_base','D−A'),
                           ('packed_main','分块主效应'),('service_main','调度主效应'),('interaction','交互项')]:
            def vals(field):
                return [float(x[item]) for x in effects if x['dst']==dst and x['measure']==field]
            v=vals('gbps')
            if v:
                data.append(['R'+dst+' '+label,' / '.join(f'{x:+.2f}' for x in v),
                             f'{st.median(v):+.2f}',sum(x>0 for x in v),
                             f"{st.median(vals('cpu_gib')):+.3f}",f"{st.median(vals('oob')):+.1f}"])
    table('逐轮配对与两因素拆分', '对比 四轮差值（Gbps） 差值中位数 正值次数 CPU秒/GiB差 OOB差',data)
table('诊断组的清单与调度', '接收端与方案 调换次数 保存次数 编码MiB 序列化ms/MiB 格式化ms 序列化ms 保存ms 锁等待ms',
      [[identity(r)]+numbers(r,'switches/.0f attempts/.0f mib/.2f serialize_ms_mib/.2f record_format_ms/.1f serialize_ms/.1f save_ms/.1f wait_ms/.1f') for r in sorted(read('cost'),key=order)])
table('诊断组的持续接收', '接收端与方案 整文件 前500ms 第二段500ms 第三段500ms 最快250ms 连续≥90（ms） 覆盖% 尾差ms 剩余GiB',
      [[identity(r)]+numbers(r,'gbps/.2f ms0/.2f ms500/.2f ms1000/.2f peak250/.2f longest_ms/.0f coverage/.2f tail_ms/.0f remaining_gib/.3f') for r in timed])

follow = [x for x in read('groups') if x['campaign'].startswith('bare-recheck-')]
if follow:
    def vector(rows,key,fmt):
        return ' / '.join(format(float(x[key]),fmt) for x in sorted(rows,key=lambda r:int(r['rep'])))
    data=[]
    for r in sorted(follow,key=order):
        rows=[x for x in trials if x['campaign']==r['campaign'] and x['mode']==r['mode']]
        data.append([identity(r),vector(rows,'gbps','.2f')]+numbers(r,'gbps/.2f sd/.2f cpu_gib/.3f faults/.1f rwnd_pct/.2f pct_all/.6f oob_sum/.0f phy_sum/.0f')+[vector(rows,'napi_count','.0f')])
    table('独立复测', '接收端与方案 四轮（Gbps） 中位数 标准差 CPU秒/GiB 轻缺页 窗口受限% 重传占比% OOB合计 物理丢弃 NAPI数',data)
    table('复测的校验成本与重传', '接收端与方案 整文件秒 SHA秒 合计秒 含SHA（Gbps） 重传段 重传字节 各轮OOB',
          [[identity(r)]+numbers(r,'seconds/.3f sha_s/.3f with_sha_s/.3f with_sha_gbps/.2f retrans_sum/.0f rebytes_sum/.0f')+
           [vector([x for x in trials if x['campaign']==r['campaign'] and x['mode']==r['mode']], 'oob','.0f')]
           for r in sorted(follow,key=order)])
    pairs=[x for x in read('pairs') if x['campaign'].startswith('bare-recheck-')]
    data=[]
    for r in sorted(follow,key=order):
        rows=[x for x in pairs if x['campaign']==r['campaign'] and x['mode']==r['mode']]
        if not rows:
            continue
        assert len(rows)==4 and sum(x['order']=='AB' for x in rows)==2
        data.append([identity(r)+'−A',vector(rows,'gbps_diff','+.2f'),
                     f"{st.median(float(x['gbps_diff']) for x in rows):+.2f}",
                     vector(rows,'cpu_gib_diff','+.3f'),vector(rows,'oob_diff','+.0f')])
    table('复测配对', '对比 四轮差值（Gbps） 差值中位数 四轮CPU秒/GiB差 四轮OOB差',data)
