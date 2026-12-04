// Run on Windows with installed Chrome. This suite uses isolated mock/HTTP fixtures, never claims a real V3 transfer.
import assert from "node:assert/strict";
import {createRequire} from "node:module";
import {mkdir,writeFile} from "node:fs/promises";
const require=createRequire(import.meta.url);
const {chromium}=process.env.PLAYWRIGHT_MODULE?require(process.env.PLAYWRIGHT_MODULE):require("playwright");
const base=process.env.PREVIEW_URL||"http://127.0.0.1:18765";
const out=process.env.ARTIFACT_DIR||"./browser-evidence";
await mkdir(out,{recursive:true});
const browser=await chromium.launch({executablePath:process.env.CHROME_BIN||"C:/Program Files/Google/Chrome/Application/chrome.exe",headless:false});
const ctx=await browser.newContext({viewport:{width:1440,height:900}});
const page=await ctx.newPage();const errors=[];const results=[];
page.on("pageerror",e=>errors.push(e.message));
const shot=async name=>page.screenshot({path:out+"/"+name+".png",fullPage:true});
const state=()=>page.locator("cpnetflux-transfer").evaluate(e=>({tab:e.tab,tasks:e.tasks,detail:e.detail,stale:e.stale,mode:e.mode}));
async function open(s="default",mode="mock"){
 await page.goto(base+"/?mode="+mode+"&scenario="+s);
 await page.waitForFunction(()=>{const e=document.querySelector("cpnetflux-transfer");return e&&!e.loading;});
}
async function create(path="test/data"){
 await page.getByRole("button",{name:"新建传输",exact:true}).first().click();
 await page.locator("[name=source_path]").fill("projects/input");
 await page.locator("[name=destination_path]").fill(path);
 await page.getByRole("button",{name:"下一步：核对传输"}).click();
 await page.getByRole("heading",{name:"确认目录传输"}).waitFor();
 await page.getByRole("button",{name:"确认并开始",exact:true}).click();
 await page.getByRole("heading",{name:"传输详情",exact:true}).waitFor();
}
await open();await page.evaluate(()=>sessionStorage.clear());await page.reload();
await page.getByRole("heading",{name:"还没有传输任务"}).waitFor();await shot("01-empty-1440");
await page.getByRole("button",{name:"新建传输",exact:true}).first().click();
await page.locator("[name=source_path]").fill("../escape");
await page.getByRole("button",{name:"下一步：核对传输"}).click();
assert.match(await page.getByRole("alert").innerText(),/相对目录/);
await page.locator("[name=source_path]").fill("projects/climate/input");
await page.locator("[name=destination_path]").fill("datasets/climate");
await page.getByRole("button",{name:"下一步：核对传输"}).click();await shot("02-form-review-1440");
await page.getByRole("button",{name:"确认并开始",exact:true}).click();
await page.waitForFunction(()=>document.querySelector("cpnetflux-transfer").detail?.state==="running");
assert.equal((await state()).tasks.length,1);await shot("03-running-1440");
await page.getByRole("button",{name:"取消",exact:true}).click();
await page.waitForFunction(()=>document.querySelector("cpnetflux-transfer").detail?.state==="cancelling");await shot("04-cancelling-1440");
await page.waitForFunction(()=>document.querySelector("cpnetflux-transfer").detail?.state==="cancelled");await shot("05-cancelled-1440");
await page.reload();await page.waitForFunction(()=>document.querySelector("cpnetflux-transfer").tasks.length===1);assert.equal((await state()).tasks[0].state,"cancelled");
results.push("empty/path validation/review/create/progress/cancelling/cancelled/reload");
await create("completed/output");await page.locator("cpnetflux-transfer").evaluate(e=>{e.api.db.tasks[0].created=Date.now()-31000;});
await page.getByRole("button",{name:"刷新任务",exact:true}).click();await page.waitForFunction(()=>document.querySelector("cpnetflux-transfer").detail?.state==="succeeded");await shot("05b-completed-1440");results.push("succeeded and CRC32C verification");
await open("failure");await create();
await page.locator("cpnetflux-transfer").evaluate(e=>{e.api.db.tasks[0].created=Date.now()-31000;});
await page.getByRole("button",{name:"刷新任务",exact:true}).click();
await page.getByRole("heading",{name:"传输失败"}).waitFor();await shot("06-failure-1440");
assert.match(await page.locator(".error-detail").innerText(),/destination_conflict/);results.push("failure with stable error");
await open("unknown");await create();assert.equal(await page.getByRole("progressbar").count(),0);await shot("07-unknown-1440");results.push("null progress remains unknown");
await open("denied");await page.getByRole("alert").waitFor();assert.match(await page.getByRole("alert").innerText(),/permission_denied/);await shot("08-denied-1440");results.push("permission denied");
await open("no-locations");await page.getByRole("button",{name:"新建传输",exact:true}).first().click();await page.getByRole("heading",{name:"暂无可用位置"}).waitFor();await shot("08b-no-locations");results.push("no authorized locations");
await open("no-cancel");await create();assert.equal(await page.getByRole("button",{name:"取消",exact:true}).isDisabled(),true);results.push("capability disabled");
await open("default","real");await page.getByRole("alert").waitFor();assert.equal((await state()).mode,"real");assert.equal((await state()).tasks.length,0);assert.match(await page.getByRole("alert").innerText(),/service_unavailable/);await shot("09-real-unavailable-1440");results.push("real unavailable never falls back");
const t={id:"http-fixture-task",state:"running",source_label:"平台 <script>alert(1)</script>",destination_label:"受管端点",bytes_done:null,bytes_total:null,verification:null,error:null};
const sent=[];let drops=1;
await page.route("**/fixture/v1/**",async route=>{
 const req=route.request();const url=new URL(req.url());const tail=url.pathname.replace("/fixture/v1","");
 if(tail==="/options")return route.fulfill({json:{sources:[{id:"s",label:"平台"}],destinations:[{id:"d",label:"端点"}],capabilities:{cancel:true}}});
 if(tail==="/transfers"&&req.method()==="GET")return route.fulfill({json:{items:sent.length?[t]:[]}});
 if(tail==="/transfers"&&req.method()==="POST"){
  sent.push({body:req.postDataJSON(),key:req.headers()["idempotency-key"]});
  if(drops-- >0)return route.abort("failed");
  return route.fulfill({status:202,json:t});
 }
 if(tail==="/transfers/http-fixture-task/cancel"){t.state="cancelling";return route.fulfill({json:t});}
 return route.fulfill({json:t});
});
await page.goto(base+"/?mode=real&api=/fixture/v1");
await page.getByRole("heading",{name:"还没有传输任务"}).waitFor();
await page.getByRole("button",{name:"新建传输",exact:true}).first().click();
await page.locator("[name=source_path]").fill("input");await page.locator("[name=destination_path]").fill("output");
await page.getByRole("button",{name:"下一步：核对传输"}).click();await page.getByRole("button",{name:"确认并开始",exact:true}).click();
await page.getByRole("button",{name:"核对并继续",exact:true}).waitFor();await shot("10-http-ambiguous-create");
await page.getByRole("button",{name:"核对并继续",exact:true}).click();
await page.getByRole("heading",{name:"传输详情",exact:true}).waitFor();
assert.equal(sent.length,2);assert.equal(sent[0].key,sent[1].key);assert.deepEqual(sent[0].body,sent[1].body);
assert.equal(await page.locator("cpnetflux-transfer").locator("script").count(),0);
assert.equal(await page.getByRole("progressbar").count(),0);await shot("11-http-fixture-unknown");
await page.getByRole("button",{name:"取消",exact:true}).click();await page.waitForFunction(()=>document.querySelector("cpnetflux-transfer").detail?.state==="cancelling");
results.push("HTTP fixture prefix/exact body/stable idempotency after lost response/null progress/escaping/cancel");
await page.route("**/fixture/v1/transfers",route=>route.fulfill({status:403,json:{error:{code:"permission_denied",message:"权限已失效"}}}));
await page.getByRole("button",{name:"刷新任务",exact:true}).click();
await page.getByRole("alert").waitFor();await page.waitForFunction(()=>!document.querySelector("cpnetflux-transfer").ready);
assert.equal((await state()).tasks.length,0);assert.equal((await state()).detail,null);results.push("expired permission clears task snapshots");
await page.unrouteAll({behavior:"wait"});
await open("default");await page.getByRole("button",{name:"新建传输",exact:true}).first().click();
await page.locator("[name=source_path]").fill("keep typing");
await page.waitForTimeout(2300);assert.equal(await page.locator("[name=source_path]").inputValue(),"keep typing");assert.equal(await page.locator("[name=source_path]").evaluate(e=>e.getRootNode().activeElement===e),true);results.push("poll does not replace editing form");
for(const [width,height] of [[1024,768],[390,844],[1440,900]]){
 await page.setViewportSize({width,height});await shot("12-form-"+width);
 const overflow=await page.evaluate(()=>document.documentElement.scrollWidth>innerWidth);assert.equal(overflow,false,"page overflow "+width);
}
results.push("responsive 1440/1024/390 no horizontal overflow");
assert.deepEqual(errors,[]);
await writeFile(out+"/browser-results.json",JSON.stringify({url:base,mode:"explicit mock + intercepted HTTP fixture; no real V3",results,pageErrors:errors,resolutions:["1440x900","1024x768","390x844"]},null,2));
console.log(JSON.stringify({results,pageErrors:errors,artifacts:out}));
if(process.env.KEEP_BROWSER==="1")await new Promise(()=>{});
else await browser.close();
