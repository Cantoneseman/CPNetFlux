// Run against the real same-origin R770 API through the SSH loopback tunnel.
import assert from "node:assert/strict";
import {createRequire} from "node:module";
import {mkdir,writeFile} from "node:fs/promises";

const require=createRequire(import.meta.url);
const {chromium}=require(process.env.PLAYWRIGHT_MODULE||"playwright");
const origin=process.env.PREVIEW_URL||"http://127.0.0.1:18766";
const out=process.env.ARTIFACT_DIR||"./starlight-live-evidence";
const prefix=origin+"/api/cpnetflux/v1";
await mkdir(out,{recursive:true});
const browser=await chromium.launch({
  executablePath:process.env.CHROME_BIN||"C:/Program Files/Google/Chrome/Application/chrome.exe",
  headless:false
});
try {
  const context=await browser.newContext({viewport:{width:1440,height:900}});
  const page=await context.newPage();
  const errors=[];
  page.on("pageerror",error=>errors.push(error.message));
  const root=page.locator("cpnetflux-transfer");
  const shot=name=>page.screenshot({path:out+"/"+name+".png",fullPage:true});
  const detail=()=>root.evaluate(element=>element.detail);
  const pathInput=role=>root.locator("[name="+role+"_path]");
  await page.goto(origin+"/?mode=real");
  await root.getByText("服务已连接",{exact:true}).waitFor();
  const options=await (await context.request.get(prefix+"/options")).json();
  assert.equal(options.sources.find(location=>location.id==="results").allows_relative_path,false);

  async function submit(source, destination, sourcePath, destPath) {
    await root.getByRole("button",{name:"新建传输",exact:true}).first().click();
    await root.locator("[name=source_id]").selectOption(source);
    await root.locator("[name=destination_id]").selectOption(destination);
    for (const [role,value] of [["source",sourcePath],["destination",destPath]]) {
      if (value!==null) {
        await pathInput(role).fill(value);
      } else {
        assert.equal(await pathInput(role).isDisabled(),true);
        assert.equal(await pathInput(role).inputValue(),"");
      }
    }
    await root.getByRole("button",{name:"下一步：核对传输"}).click();
    const response=page.waitForResponse(res=>res.url()===prefix+"/transfers"&&res.request().method()==="POST");
    await root.getByRole("button",{name:"确认并开始",exact:true}).click();
    return response;
  }

  const denied=await submit("local","inbox","does-not-exist",null);
  assert.equal(denied.status(),400);
  await root.getByRole("alert").getByText("invalid_path").waitFor();
  await shot("01-invalid-path");

  const receipts=[];
  for (const [source,dest,sourceDir,destDir,mode] of [
    ["local","inbox","upload",null,"upload"],
    ["results","local",null,"download","download"]
  ]) {
    const response=await submit(source,dest,sourceDir,destDir);
    assert.equal(response.status(),202);
    const created=await response.json();
    assert.equal(created.state,"queued");
    assert.equal(created.bytes_done,null);
    const request=response.request();
    const key=request.headers()["idempotency-key"];
    assert.ok(key);
    const post=request.postDataJSON();
    const replay=await context.request.post(prefix+"/transfers",{
      data:post,headers:{"Idempotency-Key":key}
    });
    assert.equal(replay.status(),202);
    assert.equal((await replay.json()).id,created.id);
    const conflict=await context.request.post(prefix+"/transfers",{
      data:{...post,source_path:"different"},headers:{"Idempotency-Key":key}
    });
    assert.equal(conflict.status(),409);
    await page.waitForFunction(id=>{
      const task=document.querySelector("cpnetflux-transfer").detail;
      return task?.id===id&&["succeeded","failed"].includes(task.state);
    },created.id,{timeout:90000});
    const terminal=await detail();
    assert.equal(terminal.state,"succeeded",JSON.stringify(terminal));
    assert.deepEqual(terminal.verification,{status:"verified",algorithm:"crc32c"});
    assert.equal(terminal.bytes_done,terminal.bytes_total);
    assert.ok(terminal.bytes_total>0);
    assert.equal(await root.getByRole("button",{name:"取消",exact:true}).isDisabled(),true);
    receipts.push({direction:mode,created,terminal,replayed:true});
    await shot(mode==="upload"?"02-upload-complete":"03-download-complete");
  }
  await page.reload();
  await page.waitForFunction(ids=>{
    const tasks=document.querySelector("cpnetflux-transfer")?.tasks||[];
    return ids.every(id=>tasks.some(task=>task.id===id&&task.state==="succeeded"));
  },receipts.map(receipt=>receipt.terminal.id));
  assert.deepEqual(errors,[]);
  await shot("04-list-after-reload");
  await writeFile(out+"/browser-live-results.json",JSON.stringify({
    url:origin+"/?mode=real", viewport:"1440x900", transport:"real HTTP", errors, receipts
  },null,2)+"\n");
} finally {
  await browser.close();
}
