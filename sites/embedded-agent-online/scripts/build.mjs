import fs from 'node:fs';
import path from 'node:path';
const root=path.resolve(import.meta.dirname,'..');
const files=['index.html','styles.css','app.js','project.js'];
const assets={};
for(const name of files) {
  const body=fs.readFileSync(path.join(root,'web',name),'utf8');
  assets['/'+name]={body,type:name.endsWith('.html')?'text/html; charset=utf-8':name.endsWith('.css')?'text/css; charset=utf-8':'text/javascript; charset=utf-8'};
}
const manifest=JSON.parse(fs.readFileSync(path.join(root,'.openai/hosting.json'),'utf8'));
if(!manifest.project_id)throw new Error('Missing Site project_id');
delete manifest.static;
fs.writeFileSync(path.join(root,'.openai/hosting.json'),JSON.stringify(manifest,null,2)+'\n');
const model=fs.readFileSync(path.join(root,'worker/model.js'),'utf8').replace(/export (?=(?:async )?function)/g,'');
const worker=fs.readFileSync(path.join(root,'worker/index.js'),'utf8').replace(/^import .*;\r?\n/gm,'');
const target=path.join(root,'dist/server');fs.mkdirSync(target,{recursive:true});
fs.mkdirSync(path.join(root,'dist/.openai'),{recursive:true});
fs.writeFileSync(path.join(target,'index.js'),model+'\nconst assets='+JSON.stringify(assets)+';\n'+worker);
fs.writeFileSync(path.join(root,'dist/.openai/hosting.json'),JSON.stringify(manifest,null,2)+'\n');
console.log('Built Worker with '+files.length+' embedded assets. No credentials or desktop data included.');
