import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import {handleModel} from '../worker/model.js';
const root=path.resolve(import.meta.dirname,'../web');
const server=http.createServer(async(req,res)=>{
  try {
    const url='http://'+req.headers.host+req.url;
    const route=new URL(url).pathname;
    if(route==='/api/model') {
      const request=new Request(url,{method:req.method,headers:req.headers,...(['GET','HEAD'].includes(req.method)?{}:{body:req,duplex:'half'})});
      const response=await handleModel(request);res.writeHead(response.status,Object.fromEntries(response.headers));res.end(Buffer.from(await response.arrayBuffer()));return;
    }
    if(route==='/api/health'){res.setHeader('Content-Type','application/json');res.end(JSON.stringify({ok:true,edition:'online',storage:'browser-local',build:'source-export'}));return;}
    const name=route==='/'?'index.html':route.slice(1);
    if(!['index.html','styles.css','app.js','project.js'].includes(name)){res.writeHead(404);res.end();return;}
    res.setHeader('Content-Type',name.endsWith('.html')?'text/html; charset=utf-8':name.endsWith('.css')?'text/css; charset=utf-8':'text/javascript; charset=utf-8');
    res.end(fs.readFileSync(path.join(root,name)));
  }catch {res.writeHead(500);res.end('Preview failed');}
});
server.listen(Number(process.env.PORT)||18118,'127.0.0.1',()=>console.log('Local: http://127.0.0.1:'+server.address().port));
