import test from "node:test";import assert from "node:assert/strict";
import {HttpApi,ApiError,validPath,validateDraft,snapshot,progress,canCancel} from "../api.js";
const t={id:"task-1",state:"running",source_label:"平台",destination_label:"端点",bytes_done:null,bytes_total:null,verification:null,error:null};
test("relative paths and authorized roots",()=>{for(const p of ["","data/2026","中文 目录"])assert.equal(validPath(p),true,p);for(const p of ["/etc","../escape","a/../b","a\\b","a//b","./a","a\u0000b"])assert.equal(validPath(p),false,p);assert.match(validateDraft({source_id:"a",destination_id:"a",source_path:"",destination_path:""}),/不同/);});
test("unknown fields never become zero or fake completion",()=>{assert.equal(progress(t),null);assert.equal(progress({...t,bytes_total:0,bytes_done:0}),null);assert.equal(progress({...t,state:"succeeded",bytes_total:0,bytes_done:0}),100);assert.equal(progress({...t,bytes_total:10,bytes_done:4}),40);});
test("cancel requires capability and cancellable state",()=>{assert.equal(canCancel(t,{cancel:true}),true);for(const state of ["cancelling","succeeded","failed","cancelled"])assert.equal(canCancel({...t,state},{cancel:true}),false);assert.equal(canCancel(t,{cancel:false}),false);});
test("schema rejects bad and incomplete snapshots",()=>{assert.throws(()=>snapshot({...t,bytes_done:undefined}),ApiError);assert.throws(()=>snapshot({...t,state:"fake-complete"}),ApiError);assert.throws(()=>snapshot({...t,bytes_total:Infinity}),ApiError);});
test("same-origin prefix only",()=>{for(const p of ["https://elsewhere","//elsewhere","/api?token=x","/api#x","/a\\b"])assert.throws(()=>new HttpApi(p),ApiError);});
test("create sends exact contract, credential policy and stable idempotency key",async()=>{
 const seen=[];const api=new HttpApi("/custom/v1",async(url,init)=>{seen.push({url,init});return {ok:true,status:202,json:async()=>t};});
 const body={source_id:"s",source_path:"",destination_id:"d",destination_path:"data"};await api.create(body,"same-key");await api.create(body,"same-key");
 assert.equal(seen[0].url,"/custom/v1/transfers");assert.equal(seen[0].init.headers["Idempotency-Key"],"same-key");assert.equal(seen[1].init.headers["Idempotency-Key"],"same-key");assert.equal(seen[0].init.credentials,"same-origin");assert.deepEqual(JSON.parse(seen[0].init.body),body);
});
test("errors retain stable codes; network POST outcome uncertain",async()=>{
 const a=new HttpApi("/api",async()=>({ok:false,status:403,json:async()=>({error:{code:"permission_denied",message:"没有权限"}})}));
 await assert.rejects(a.list(),e=>e.code==="permission_denied"&&e.status===403&&!e.uncertain);
 const b=new HttpApi("/api",async()=>{throw Error("network");});await assert.rejects(b.create({},"k"),e=>e.uncertain&&e.code==="service_unavailable");await assert.rejects(b.list(),e=>!e.uncertain);
});
test("malformed success response is explicit protocol error",async()=>{const a=new HttpApi("/api",async()=>({ok:true,status:200,json:async()=>({items:"bad"})}));await assert.rejects(a.list(),e=>e.code==="invalid_response");});
test("timeout preserves ambiguous write outcome",async()=>{const a=new HttpApi("/api",(_,init)=>new Promise((_,reject)=>init.signal.addEventListener("abort",()=>reject(Object.assign(Error(),{name:"AbortError"})))),5);await assert.rejects(a.create({},"k"),e=>e.code==="timeout"&&e.uncertain);});

test("malformed creation success keeps original request uncertain",async()=>{const a=new HttpApi("/api",async()=>({ok:true,status:202,json:async()=>({id:"incomplete"})}));await assert.rejects(a.create({},"key"),e=>e.code==="invalid_response"&&e.uncertain);});

test("managed locations require an empty relative path and running tasks may disable cancel",()=>{
  const options={sources:[{id:"s",allows_relative_path:false}],destinations:[{id:"d"}]};
  const d={source_id:"s",source_path:"data",destination_id:"d",destination_path:"new"};
  assert.match(validateDraft(d,options),/完整授权目录/);
  assert.equal(validateDraft({...d,source_path:""},options),"");
  assert.equal(canCancel({...t,can_cancel:false},{cancel:true}),false);
  assert.throws(()=>snapshot({...t,can_cancel:"false"}),ApiError);
});
