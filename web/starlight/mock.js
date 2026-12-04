import {ApiError,validateDraft,snapshot} from "./api.js";
const copy=x=>structuredClone(x);
export class MockApi {
  constructor({scenario="default",storage=globalThis.sessionStorage,clock=()=>Date.now(),delay=150}={}){
    Object.assign(this,{scenario,storage,clock,delay});this.key="cpnetflux-starlight-mock-v1:"+scenario;
    try{this.db=JSON.parse(storage?.getItem(this.key)||"null");}catch{}
    if(!this.db)this.db={tasks:[],keys:{}};
  }
  save(){this.storage?.setItem(this.key,JSON.stringify(this.db));}
  async wait(){if(this.delay)await new Promise(r=>setTimeout(r,this.delay));}
  async options(){
    await this.wait();if(this.scenario==="denied")throw new ApiError("permission_denied","当前身份没有可用的传输权限",403);
    if(this.scenario==="no-locations")return {sources:[],destinations:[],capabilities:{cancel:false}};
    return {sources:[{id:"platform",label:"平台存储 · 个人目录"},{id:"managed-b",label:"受管端点 B · 项目目录"}],
      destinations:[{id:"managed-b",label:"受管端点 B · 项目目录"},{id:"platform",label:"平台存储 · 个人目录"}],capabilities:{cancel:this.scenario!=="no-cancel"}};
  }
  tick(){
    for(const t of this.db.tasks){
      const age=this.clock()-t.created;
      if(t.state==="cancelling"&&this.clock()-t.cancelAt>=900)t.state="cancelled";
      if(["running","queued"].includes(t.state)){
        t.state=age<800?"queued":"running";
        t.bytes_done=this.scenario==="unknown"?null:Math.min(t.bytes_total,Math.floor(age/30000*t.bytes_total));
        if(age>=30000){
          t.state=this.scenario==="failure"?"failed":"succeeded";
          t.verification=t.state==="succeeded"?{status:"pass",algorithm:"crc32c"}:null;
          t.error=t.state==="failed"?{code:"destination_conflict",message:"目标目录已存在，未覆盖已有文件。请使用新的目标目录。"}:null;
          if(this.scenario!=="unknown")t.bytes_done=t.state==="succeeded"?t.bytes_total:t.bytes_done;
        }
      }
    }this.save();
  }
  public(t){const {created,cancelAt,...r}=t;return copy(snapshot(r));}
  async list(){await this.wait();this.tick();return this.db.tasks.map(t=>this.public(t));}
  async get(id){await this.wait();this.tick();const t=this.db.tasks.find(t=>t.id===id);if(!t)throw new ApiError("not_found","找不到此任务",404);return this.public(t);}
  async create(body,key){
    await this.wait();if(this.scenario==="denied")throw new ApiError("permission_denied","当前身份没有创建权限",403);
    const problem=validateDraft(body);if(problem)throw new ApiError("invalid_path",problem,400);
    if(!key)throw new ApiError("idempotency_required","缺少幂等标识",400);
    const old=this.db.keys[key];
    if(old){if(old.body!==JSON.stringify(body))throw new ApiError("idempotency_conflict","相同标识对应不同请求",409);return this.get(old.id);}
    const options=await this.options();const source=options.sources.find(s=>s.id===body.source_id),dest=options.destinations.find(s=>s.id===body.destination_id);
    if(!source||!dest)throw new ApiError("permission_denied","未授权的位置",403);
    const t={id:"preview-"+crypto.randomUUID(),state:"queued",source_label:source.label+(body.source_path?" / "+body.source_path:""),
      destination_label:dest.label+(body.destination_path?" / "+body.destination_path:""),bytes_done:this.scenario==="unknown"?null:0,
      bytes_total:this.scenario==="unknown"?null:268435456,verification:null,error:null,created:this.clock()};
    this.db.tasks.unshift(t);this.db.keys[key]={body:JSON.stringify(body),id:t.id};this.save();return this.public(t);
  }
  async cancel(id){
    await this.wait();if(this.scenario==="no-cancel")throw new ApiError("unsupported","服务不支持取消",409);
    const t=this.db.tasks.find(t=>t.id===id);if(!t)throw new ApiError("not_found","找不到此任务",404);
    if(["queued","running"].includes(t.state)){t.state="cancelling";t.cancelAt=this.clock();this.save();}
    return this.public(t);
  }
}
