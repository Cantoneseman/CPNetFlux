import "./cpnetflux-transfer.js";
const q=new URLSearchParams(location.search);
const mode=q.get("mode")==="mock"?"mock":"real";
const scenario=q.get("scenario")||"default";
document.querySelector("#mode").value=mode;
document.querySelector("#scenario").value=scenario;
document.querySelector("#scenario-label").hidden=mode!=="mock";
const component=document.createElement("cpnetflux-transfer");
component.setAttribute("mode",mode);component.setAttribute("scenario",scenario);
component.setAttribute("api-base",q.get("api")||"/api/cpnetflux/v1");
document.querySelector("#mount").append(component);
for(const id of ["mode","scenario"])document.querySelector("#"+id).addEventListener("change",()=>{
  const next=new URL(location);next.searchParams.set("mode",document.querySelector("#mode").value);
  next.searchParams.set("scenario",document.querySelector("#scenario").value);location.href=next;
});
