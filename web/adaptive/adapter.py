"""Generate three small adapter changes against a known deployment, never modify its credentials or ACL."""
from pathlib import Path
import hashlib,sys
src,out=map(Path,sys.argv[1:])
assert out.is_dir() and out.resolve()!=src.resolve()
def pinned(name,digest):
 b=(src/name).read_bytes()
 if hashlib.sha256(b).hexdigest()!=digest:raise RuntimeError('unsupported adapter: '+name)
 return b.decode()
def subst(s,a,b):
 if s.count(a)!=1:raise ValueError(a[:45])
 return s.replace(a,b)
def emit(name,s):
 (out/name).write_text(s,encoding='utf-8')
bridge=pinned('console-bridge.mjs','f0c9b8db1032fc503c78b347f8293d1eda595116c81cbce19bf85d61b4fe30be')
bridge="""import {adaptiveBridge} from './adaptive/adaptive-bridge.mjs';
import {existsSync} from 'node:fs';
"""+bridge
bridge=subst(bridge,"      const pipe=createWebSocketStream(ws);\n","")
bridge=subst(bridge,"      vnc.on('error',()=>pipe.destroy());","""      const onDemand=req.url===consolePath+'?display=adaptive-v2';
      if ((onDemand || req.url===consolePath+'?display=adaptive-v1') &&
          pacedPeer(req.socket.remoteAddress) && wss.clients.size===1) {
        // Aggregate diagnostics only. Never record screen content, pointer positions or key values.
        const sample=existsSync(new URL('./adaptive-sample',import.meta.url)) ?
          row=>console.log('adaptive-sample',JSON.stringify(row)) : undefined;
        const earlyStart=onDemand && process.env.EVQ_EARLY_START==='1';
        adaptiveBridge(ws,vnc,{direct:true,onDemand,earlyStart,sample,report:r=>console.log('adaptive-session',JSON.stringify(r))});
        return;
      }
      const pipe=createWebSocketStream(ws);
      vnc.on('error',()=>pipe.destroy());""")
emit('console-bridge.mjs',bridge)
route=pinned('display-route.mjs','dbf55bb54f84ca4d80dd996e986051675cb128f907ce235735e99309fd254959')
route=subst(route,"url.searchParams.set('display','paced-v1')","url.searchParams.set('display', useAdaptive ? requestedMode : 'paced-v1')")
route=subst(route,"  app=app.replace(pivot,flag+pivot);",r"""  const choice = "\nconst preference = new URLSearchParams(location.search).get('display');\n" +
    "const requestedMode = preference || __EVQ_DEFAULT_MODE__;\n" +
    "let useAdaptive = usePaced && ['adaptive-v1','adaptive-v2'].includes(requestedMode);\n";
  const after="  rfb = client;";
  if(app.split(after).length!==2)return null;
  app=app.replace(pivot,flag+choice+pivot)
    .replace(after,after+"\n"+String.raw`  if (useAdaptive) {
    // A failed media session cannot splice the original encoder's P frames.
    // Reopen once on the existing, version-checked paced path.
    client.addEventListener('connect', () => {
      const channel=client._sock?._websocket;
      channel?.addEventListener('close', ev => {
        if(ev.code!==1011 || ev.reason!=='adaptive-unavailable' || !useAdaptive) return;
        useAdaptive=false;
        setTimeout(()=>{ if(!rfb && vms.get(selected)?.console)attachConsole(); },350);
      }, {once:true});
    }, {once:true});
  }`);
""")
route=subst(route,"return read('./display-mode').trim()==='paced-v1'","return ['paced-v1','adaptive-v1','adaptive-v2'].includes(read('./display-mode').trim())")
route=subst(route,"  const body=path==='/app.mjs'?files.app:files.worker;",'''  let mode='paced-v1';
  try{
    const configured=read('./display-mode').trim();
    if(['adaptive-v1','adaptive-v2'].includes(configured))mode=configured;
  }catch{}
  const body=path==='/app.mjs'?files.app.replace('__EVQ_DEFAULT_MODE__',JSON.stringify(mode)):files.worker;''')
emit('display-route.mjs',route)
ctrl=pinned('display-control','f6b22b8d7978991ed20f3d3401cba39af8d75f41edb0471bb18f7bb9b96d7fa5')
emit('display-control',ctrl.replace('original|paced-v1','original|paced-v1|adaptive-v1|adaptive-v2'))
