import {handleModel} from './model.js';
import {assets} from '../generated/assets.js';
const headers={
  'X-Content-Type-Options':'nosniff',
  'Referrer-Policy':'no-referrer',
  'Permissions-Policy':'camera=(), microphone=(), geolocation=()',
  'Content-Security-Policy':"default-src 'self'; script-src 'self'; style-src 'self' 'unsafe-inline'; img-src 'self' data: blob:; connect-src 'self'; font-src 'self'; object-src 'none'; base-uri 'none'; form-action 'self'; worker-src 'self' blob:"
};
export default {
  async fetch(request) {
    const path=new URL(request.url).pathname;
    let response;
    if(path==='/api/model')response=await handleModel(request);
    else if(path==='/api/health')response=Response.json({ok:true,edition:'online',storage:'browser-local',build:'source-export',platforms:['stm32','arduino']});
    else if(request.method!=='GET'&&request.method!=='HEAD')response=new Response('Method Not Allowed',{status:405});
    else {
      const asset=assets[path==='/'?'/index.html':path];
      response=asset?new Response(request.method==='HEAD'?null:asset.body,{headers:{'Content-Type':asset.type,'Cache-Control':'no-cache'}}):new Response('Not Found',{status:404});
    }
    const result=new Response(response.body,response);
    for(const [key,value]of Object.entries(headers))result.headers.set(key,value);
    return result;
  }
};
