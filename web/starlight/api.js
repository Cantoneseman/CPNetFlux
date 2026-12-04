export class ApiError extends Error {
  constructor(code,message,status=0,uncertain=false){super(message);this.name="ApiError";Object.assign(this,{code,status,uncertain});}
}
export function validPath(value){
  return typeof value==="string" && !value.startsWith("/") && !value.includes("\\") &&
    !/[\u0000-\u001f\u007f]/.test(value) && !value.split("/").some(p=>p===".."||p===".") && !value.includes("//") && !value.endsWith("/");
}
export function validateDraft(d, options){
  if(!d.source_id||!d.destination_id)return "请选择来源和目标位置";
  if(!validPath(d.source_path)||!validPath(d.destination_path))return "请输入相对目录；不能含 / 开头、..、反斜线或控制字符";
  if(d.source_id===d.destination_id)return "来源与目标必须是不同位置";
  if (options && (d.source_path && !allowsRelative(options.sources,d.source_id) ||
      d.destination_path && !allowsRelative(options.destinations,d.destination_id)))
    return "受管站点位置使用完整授权目录，请将相对目录留空";
  return "";
}
export function allowsRelative(locations,id){
  return locations.find(p=>p.id===id)?.allows_relative_path!==false;
}
const states=new Set(["queued","running","cancelling","succeeded","failed","cancelled"]);
export function snapshot(t){
  if(!t || typeof t.id!=="string" || !states.has(t.state) || typeof t.source_label!=="string" || typeof t.destination_label!=="string")
    throw new ApiError("invalid_response","服务返回的任务格式不完整");
  for(const key of ["bytes_done","bytes_total"]){
    if(t[key]!==null && (typeof t[key]!=="number"||!Number.isFinite(t[key])||t[key]<0))throw new ApiError("invalid_response","服务返回了无效的进度");
  }
  if(t.verification!==null && (typeof t.verification!=="object"||typeof t.verification.status!=="string"))throw new ApiError("invalid_response","服务返回了无效的校验结果");
  if(t.can_cancel!==undefined && typeof t.can_cancel!=="boolean")
    throw new ApiError("invalid_response","服务返回了无效的取消状态");
  return t;
}
export function progress(t){
  if(t.bytes_done===null||t.bytes_total===null)return null;
  if(t.bytes_total===0)return t.state==="succeeded"?100:null;
  return Math.min(100,Math.max(0,t.bytes_done/t.bytes_total*100));
}
export function canCancel(t,cap){return cap.cancel===true && t.can_cancel!==false && ["queued","running"].includes(t.state);}
export class HttpApi {
  constructor(prefix="/api/cpnetflux/v1",fetcher=globalThis.fetch,timeout=15000){
    if(!prefix.startsWith("/")||prefix.startsWith("//")||prefix.includes("?")||prefix.includes("#")||prefix.includes("\\"))
      throw new ApiError("invalid_config","API 前缀必须是同源绝对路径");
    this.prefix=prefix.replace(/\/$/,"");this.fetcher=(...args)=>fetcher(...args);this.timeout=timeout;
  }
  async request(path,init={}){
    const controller=new AbortController();const timer=setTimeout(()=>controller.abort(),this.timeout);
    try{
      const r=await this.fetcher(this.prefix+path,{...init,credentials:"same-origin",cache:"no-store",signal:controller.signal,
        headers:{Accept:"application/json",...(init.body?{"Content-Type":"application/json"}:{}),...init.headers}});
      let data;try{data=await r.json();}catch{throw new ApiError("invalid_response","服务未返回 JSON",r.status,init.method==="POST");}
      if(!r.ok)throw new ApiError(data.error?.code||"http_error",data.error?.message||"请求失败，请稍后刷新",r.status);
      return data;
    }catch(e){
      if(e instanceof ApiError)throw e;
      throw new ApiError(e.name==="AbortError"?"timeout":"service_unavailable",
        e.name==="AbortError"?"请求超时，操作结果尚未确认":"无法连接传输服务，请检查服务后刷新",0,init.method==="POST");
    }finally{clearTimeout(timer);}
  }
  async options(){
    const o=await this.request("/options");
    if(!Array.isArray(o.sources)||!Array.isArray(o.destinations)||typeof o.capabilities?.cancel!=="boolean" ||
      [...o.sources,...o.destinations].some(p=>typeof p.id!=="string"||typeof p.label!=="string" ||
        p.allows_relative_path!==undefined && typeof p.allows_relative_path!=="boolean"))
      throw new ApiError("invalid_response","授权位置格式不完整");
    return o;
  }
  async list(){const r=await this.request("/transfers");if(!Array.isArray(r.items))throw new ApiError("invalid_response","任务列表格式不完整");return r.items.map(snapshot);}
  async get(id){return snapshot(await this.request("/transfers/"+encodeURIComponent(id)));}
  async create(body,key){try{return snapshot(await this.request("/transfers",{method:"POST",headers:{"Idempotency-Key":key},body:JSON.stringify(body)}));}catch(e){if(e.code==="invalid_response")e.uncertain=true;throw e;}}
  async cancel(id){return snapshot(await this.request("/transfers/"+encodeURIComponent(id)+"/cancel",{method:"POST"}));}
}
