import {HttpApi,ApiError,allowsRelative,validateDraft,progress,canCancel} from "./api.js";
import {MockApi} from "./mock.js";
import {styles} from "./styles.js";
const labels={queued:"排队中",running:"传输中",cancelling:"正在取消",succeeded:"已完成",failed:"失败",cancelled:"已取消"};
const esc=v=>String(v??"").replace(/[&<>"']/g,c=>({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"}[c]));
const size=v=>v===null||v===undefined?"未知 / 未提供":v<1024?v+" B":(v/1024**(v<1024**2?1:v<1024**3?2:3)).toFixed(1)+" "+(v<1024**2?"KiB":v<1024**3?"MiB":"GiB");
const icon='<svg width="40" height="40" viewBox="0 0 40 40" fill="none" aria-hidden="true"><path d="M5 12h12l4 4h14v17H5V12Z" stroke="currentColor" stroke-width="1.5"/><path d="M14 24h12m-4-4 4 4-4 4" stroke="currentColor" stroke-width="1.5"/></svg>';
export class CPNetFluxTransfer extends HTMLElement {
  constructor(){super();this.attachShadow({mode:"open"});this.tasks=[];this.optionsData=null;this.tab="tasks";this.filter="all";this.error=null;this.busy=false;this.pending=null;this.confirm=false;this.detail=null;this.ready=false;this.stale=false;this.draft={source_id:"",source_path:"",destination_id:"",destination_path:""};}
  connectedCallback(){
    this.mode=this.getAttribute("mode")==="mock"?"mock":"real";
    try{this.api=this.mode==="mock"?new MockApi({scenario:this.getAttribute("scenario")||"default"}):new HttpApi(this.getAttribute("api-base")||"/api/cpnetflux/v1");}catch(e){this.error=e;this.render();return;}
    this.shadowRoot.addEventListener("click",e=>{const b=e.target.closest("[data-action]");if(b&&!b.disabled)this.action(b.dataset.action,b.dataset.id);});
    this.shadowRoot.addEventListener("input",e=>{if(e.target.name){this.draft[e.target.name]=e.target.value;this.confirm=false;this.error=null;}});
    this.shadowRoot.addEventListener("change",e=>{
      if(e.target.name){this.draft[e.target.name]=e.target.value;this.confirm=false;this.error=null;}
      const role={source_id:"source",destination_id:"destination"}[e.target.name];
      if(role){
        const locations=role==="source"?this.optionsData.sources:this.optionsData.destinations;
        if(!allowsRelative(locations,e.target.value))this.draft[role+"_path"]="";
        this.render();
      }
      if(e.target.id==="filter"){this.filter=e.target.value;this.render();}
    });
    this.load();
    this.timer=setInterval(()=>{if(!document.hidden&&!this.busy&&this.ready)this.refresh(false);},2000);
  }
  disconnectedCallback(){clearInterval(this.timer);}
  async load(){this.error=null;this.loading=true;this.render();
    try{this.optionsData=await this.api.options();this.ready=true;
      if(!this.draft.source_id)this.draft.source_id=this.optionsData.sources[0]?.id||"";
      if(!this.draft.destination_id)this.draft.destination_id=this.optionsData.destinations.find(p=>p.id!==this.draft.source_id)?.id||"";
      await this.refresh(false);
    }catch(e){this.error=e;this.ready=false;}
    finally{this.loading=false;this.render();}
  }
  async refresh(manual=true){
    if(this.refreshing)return;this.refreshing=true;
    try{
      const tasks=await this.api.list();
      if(this.detail){this.detail=await this.api.get(this.detail.id);}
      this.tasks=tasks;this.stale=false;this.synced=new Date();if(!this.pending)this.error=null;
      if(manual)this.notice="已刷新任务状态";
    }catch(e){this.error=e;this.stale=true;if(e.status===401||e.status===403){this.tasks=[];this.detail=null;this.optionsData=null;this.ready=false;this.tab="tasks";}}
    finally{this.refreshing=false;if(manual||this.tab!=="new"||this.error)this.render();}
  }
  async action(a,id){
    this.notice="";
    if(a==="new"){if(this.pending){this.tab="new";}else{this.tab="new";this.confirm=false;this.error=null;}this.detail=null;this.render();return;}
    if(a==="tasks"){this.tab="tasks";this.detail=null;this.error=null;this.render();return;}
    if(a==="refresh"){if(!this.ready)return this.load();return this.refresh();}
    if(a==="details"){this.detail=this.tasks.find(t=>t.id===id);this.tab="detail";this.render();try{this.detail=await this.api.get(id);}catch(e){this.error=e;}this.render();this.shadowRoot.querySelector("h2")?.focus();return;}
    if(a==="review"){
      const message=validateDraft(this.draft,this.optionsData);
      if(message){this.error=new ApiError("invalid_path",message);this.render();return;}
      this.confirm=true;this.error=null;this.render();this.shadowRoot.querySelector("#confirm-heading")?.focus();return;
    }
    if(a==="edit"){this.confirm=false;this.render();return;}
    if(a==="submit"&&!this.busy){
      if(!this.pending){if(!this.confirm)return;this.pending={body:structuredClone(this.draft),key:crypto.randomUUID()};}
      this.busy=true;this.error=null;this.render();
      try{
        const t=await this.api.create(this.pending.body,this.pending.key);
        this.tasks=[t,...this.tasks.filter(x=>x.id!==t.id)];this.pending=null;this.confirm=false;
        this.detail=t;this.tab="detail";this.notice="任务已提交；结果以服务返回的状态与核验为准";
      }catch(e){this.error=e;if(!e.uncertain)this.pending=null;}
      finally{this.busy=false;this.render();}
      return;
    }
    if(a==="cancel"&&!this.busy){
      const t=this.tasks.find(x=>x.id===id)||this.detail;
      if(!t||!canCancel(t,this.optionsData?.capabilities||{}))return;
      this.busy=true;this.error=null;this.notice="取消请求中，正在等待服务确认";this.render();
      try{const r=await this.api.cancel(id);this.tasks=this.tasks.map(t=>t.id===id?r:t);if(this.detail?.id===id)this.detail=r;this.notice=r.state==="cancelled"?"服务已确认取消":r.state==="cancelling"?"取消已受理，正在等待传输停止":"服务已返回取消请求结果，请核对状态";}
      catch(e){this.error=e;this.notice="";}finally{this.busy=false;this.render();}
    }
  }
  badge(t){return '<span class="badge '+(t.state==="succeeded"?"green":t.state==="failed"?"red":t.state==="cancelled"?"gray":t.state==="cancelling"?"amber":"")+'">'+labels[t.state]+"</span>";}
  meter(t){const p=progress(t);return '<div class="progress '+(p===null?"unknown":"")+'" '+(p===null?'aria-label="进度未知"':'role="progressbar" aria-label="已传输字节" aria-valuemin="0" aria-valuemax="100" aria-valuenow="'+p.toFixed(1)+'"')+'>'+(p===null?"":'<span style="width:'+p+'%"></span>')+'</div><div class="progress-label">'+size(t.bytes_done)+" / "+size(t.bytes_total)+(p===null?"":" · "+p.toFixed(1)+"%")+"</div>";}
  cancel(t){const ok=canCancel(t,this.optionsData?.capabilities||{});return '<button class="link danger" data-action="cancel" data-id="'+esc(t.id)+'" '+(!ok||this.busy?"disabled":"")+' title="'+(!this.optionsData?.capabilities.cancel?"服务未提供取消能力":!ok?"当前状态不可取消":"请求停止此传输")+'">取消</button>';}
  table(){
    const shown=this.tasks.filter(t=>this.filter==="all"||this.filter==="active"&&["queued","running","cancelling"].includes(t.state)||this.filter==="done"&&t.state==="succeeded"||this.filter==="attention"&&["failed","cancelled"].includes(t.state));
    return '<div class="toolbar"><span class="summary">共 '+this.tasks.length+' 项任务'+(this.stale?" · 快照已过期":"")+'</span><select id="filter" aria-label="筛选任务">'+[["all","全部状态"],["active","进行中"],["done","已完成"],["attention","需要处理"]].map(([v,n])=>'<option value="'+v+'" '+(v===this.filter?"selected":"")+'>'+n+"</option>").join("")+'</select></div>'+
      (!shown.length?'<div class="empty">'+icon+'<h2>'+(this.loading?"正在读取任务":this.tasks.length?"没有符合条件的任务":this.ready?"还没有传输任务":"传输服务暂不可用")+'</h2><p>'+(this.ready?"选择已授权的来源和目标，将目录交给 CPNetFlux 传输。":"请检查服务连接和当前账号权限，然后刷新。")+'</p><button class="primary" data-action="'+(this.ready?"new":"refresh")+'" '+(this.loading?"disabled":"")+'>'+(this.ready?"新建传输":"重新连接")+"</button></div>":
      '<table class="table"><thead><tr><th>传输目录</th><th>状态</th><th>进度</th><th>操作</th></tr></thead><tbody>'+shown.map(t=>'<tr><td><div class="route">'+esc(t.source_label)+'<div class="arrow">↓ 传输至</div>'+esc(t.destination_label)+'</div><div class="task-id">'+esc(t.id)+'</div></td><td>'+this.badge(t)+'</td><td>'+this.meter(t)+'</td><td><div class="actions"><button class="link" data-action="details" data-id="'+esc(t.id)+'">详情</button>'+this.cancel(t)+"</div></td></tr>").join("")+"</tbody></table>");
  }
  form(){
    const opts=(items,v)=>items.map(p=>'<option value="'+esc(p.id)+'" '+(v===p.id?"selected":"")+'>'+esc(p.label)+"</option>").join("");
    if(!this.ready)return '<div class="empty">'+icon+'<h2>暂时无法创建传输</h2><p>服务连接与授权位置就绪后，才可提交任务。</p><button data-action="refresh">重新连接</button></div>';
    if(!this.optionsData.sources.length||!this.optionsData.destinations.length)return '<div class="empty">'+icon+'<h2>暂无可用位置</h2><p>当前账号尚未获得来源或目标的传输权限，请联系管理员。</p></div>';
    const locked=this.busy||!!this.pending;
    const pathField=(role,locations,label,example)=>{
      const allowed=allowsRelative(locations,this.draft[role+"_id"]);
      const name=role+"_path";
      return '<label>'+label+'<input name="'+name+'" value="'+esc(allowed?this.draft[name]:"")+
        '" placeholder="'+(allowed?example:"授权根目录")+'" '+(locked||!allowed?"disabled":"")+
        '><span class="field-hint">'+(allowed?"相对于授权位置，留空表示根目录":"受管站点使用完整授权目录")+'</span></label>';
    };
    return '<div class="form-layout"><div><div class="form-card">'+
      '<div class="form-block"><div class="section-title"><span class="number">1</span><h2>从哪里传输</h2></div><div class="fields"><label>来源位置<select name="source_id" '+(locked?"disabled":"")+'>'+opts(this.optionsData.sources,this.draft.source_id)+'</select></label>'+pathField('source',this.optionsData.sources,'来源目录','例如 projects/climate/input')+'</div></div>'+
      '<div class="route-line"><span>↓</span><span>由受管端点直接传输，数据不经过浏览器</span></div>'+
      '<div class="form-block"><div class="section-title"><span class="number">2</span><h2>传输到哪里</h2></div><div class="fields"><label>目标位置<select name="destination_id" '+(locked?"disabled":"")+'>'+opts(this.optionsData.destinations,this.draft.destination_id)+'</select></label>'+pathField('destination',this.optionsData.destinations,'目标目录','例如 datasets/climate')+'</div></div></div>'+
      (!this.confirm&&!this.pending?'<div class="form-actions"><span class="muted">本轮仅支持目录传输</span><button class="primary" data-action="review">下一步：核对传输</button></div>':this.confirmPanel())+
      '</div><aside class="help"><div><h3>只选择已授权位置</h3><p>列表由当前身份的权限决定。站点配对和密钥由管理员在服务端管理。</p></div><div><h3>可随时回来查看</h3><p>提交后由后端执行。关闭页面不会取消任务，重新打开可继续查询。</p></div><div><h3>完成，还要看核验</h3><p>任务状态与校验结果分别展示。缺少后端数据时显示<strong>未知 / 未提供</strong>。</p></div></aside></div>';
  }
  confirmPanel(){
    const d=this.pending?.body||this.draft;
    const label=(items,id)=>items.find(p=>p.id===id)?.label||id;
    return '<section class="confirm"><h3 id="confirm-heading" tabindex="-1">'+(this.pending?"核对尚未确认的提交":"确认目录传输")+'</h3><div class="kv"><dt>来源</dt><dd>'+esc(label(this.optionsData.sources,d.source_id))+" / "+esc(d.source_path||"授权根目录")+'</dd><dt>目标</dt><dd>'+esc(label(this.optionsData.destinations,d.destination_id))+" / "+esc(d.destination_path||"授权根目录")+'</dd></div><p class="muted">'+(this.pending?"保留原 Idempotency-Key 和请求；继续会核对同一次提交，不新建另一任务。":"提交后，以服务返回的路径权限、状态与校验结果为准。")+'</p><div class="row"><button class="primary" data-action="submit" '+(this.busy?"disabled":"")+'>'+(this.busy?"正在提交…":this.pending?"核对并继续":"确认并开始")+'</button>'+(!this.pending?'<button data-action="edit" '+(this.busy?"disabled":"")+'>返回修改</button>':"")+"</div></section>";
  }
  details(){
    const t=this.detail;if(!t)return this.table();
    const verification=t.verification?esc(t.verification.status)+" · "+esc(t.verification.algorithm||"算法未提供"):"未知 / 未提供";
    return '<div class="row between" style="margin-bottom:18px"><button class="link" data-action="tasks">← 返回任务列表</button><span class="live">状态由服务定期查询</span></div><section class="detail"><div class="detail-head row between"><div><h2 tabindex="-1">传输详情</h2><div class="task-id">'+esc(t.id)+'</div></div>'+this.badge(t)+'</div><div class="detail-grid"><div><h3>传输路径</h3><dl class="kv"><dt>来源</dt><dd>'+esc(t.source_label)+'</dd><dt>目标</dt><dd>'+esc(t.destination_label)+'</dd></dl></div><div><h3>传输进度</h3>'+this.meter(t)+'<dl class="kv"><dt>校验结果</dt><dd>'+verification+'</dd><dt>实时速度</dt><dd>未知 / 未提供</dd></dl></div></div>'+
      (t.error?'<div class="error-detail"><h3>传输失败</h3><p>'+esc(t.error.message)+'</p><code>'+esc(t.error.code)+'</code><p>请核对权限、目录与目标冲突，再新建传输。此版本未提供恢复或自动重试。</p></div>':"")+
      '<div class="row between" style="border-top:1px solid var(--line);margin-top:20px;padding-top:14px"><small>'+(t.state==="cancelling"?"取消已受理，等待后端确认停止":t.state==="cancelled"?"后端已确认任务取消":"任务状态与校验结果来自服务")+'</small>'+this.cancel(t)+"</div></section>";
  }
  render(){
    const focused=this.shadowRoot.activeElement;
    const focusKey=focused?{name:focused.name,id:focused.id,action:focused.dataset?.action,task:focused.dataset?.id,start:focused.selectionStart,end:focused.selectionEnd}:null;
    const active=this.tasks.filter(t=>["queued","running","cancelling"].includes(t.state)).length;
    this.shadowRoot.innerHTML='<style>'+styles+'</style><main class="wrap"><header class="row between top header"><div><div class="eyebrow">CPNETFLUX · 数据管理</div><h1>目录传输</h1><p class="intro">在平台存储与受管端点之间，发起并跟踪目录传输。</p></div><div class="row top-action"><span class="badge '+(this.mode==="mock"?"amber":this.ready&&!this.stale?"green":"gray")+'">'+(this.mode==="mock"?"模拟预览":this.ready&&!this.stale?"服务已连接":"服务未连接")+'</span><button data-action="refresh" aria-label="刷新任务" '+(this.loading?"disabled":"")+'>刷新</button><button class="primary" data-action="new">新建传输</button></div></header>'+
      (this.mode==="mock"?'<div class="notice"><strong>开发预览 · 模拟数据</strong>　交互和任务均在浏览器内模拟，不会传输真实文件。</div>':"")+
      (this.error?'<div class="notice error" role="alert"><strong>'+esc(this.error.message)+'</strong><br><small>'+esc(this.error.code||"unknown_error")+'</small>'+(this.stale?" · 现有任务快照可能已过期":"")+"</div>":"")+
      (this.notice?'<div class="notice info" role="status">'+esc(this.notice)+"</div>":"")+
      '<nav class="tabs" aria-label="传输视图"><button class="tab '+(this.tab!=="new"?"active":"")+'" data-action="tasks">传输任务'+(active?" · "+active:"")+'</button><button class="tab '+(this.tab==="new"?"active":"")+'" data-action="new">新建传输</button></nav><div class="body">'+(this.tab==="new"?this.form():this.tab==="detail"?this.details():this.table())+'</div><footer class="footer"><span>CPNetFlux V3 · 服务器到服务器目录传输</span><span>'+(this.mode==="mock"?"模拟场景："+esc(this.getAttribute("scenario")||"default"):this.synced?"最近同步 "+this.synced.toLocaleTimeString():"等待服务")+" · 每 2 秒查询</span></footer></main>";
    if(focusKey){
      const candidates=[...this.shadowRoot.querySelectorAll("button,input,select")];
      const next=candidates.find(e=>focusKey.name?e.name===focusKey.name:focusKey.id?e.id===focusKey.id:focusKey.action?e.dataset.action===focusKey.action&&e.dataset.id===focusKey.task:false);
      if(next){next.focus({preventScroll:true});if(typeof focusKey.start==="number"&&next.setSelectionRange)next.setSelectionRange(focusKey.start,focusKey.end);}
    }
  }
}
customElements.define("cpnetflux-transfer",CPNetFluxTransfer);
