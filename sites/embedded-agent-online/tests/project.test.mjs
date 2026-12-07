import test from 'node:test';
import assert from 'node:assert/strict';
import {deflateRawSync} from 'node:zlib';
import {scaffold, packageProject, validateProject, makeZip, readZip, validPath, crc32, LIMITS} from '../web/project.js';
const enc=new TextEncoder();
const plain=files=>Object.fromEntries(Object.entries(files));
function rename(zip,from,to){assert.equal(from.length,to.length);const a=enc.encode(from),b=enc.encode(to);for(let p=0;p<=zip.length-a.length;p++)if(a.every((x,i)=>zip[p+i]===x))zip.set(b,p);return zip;}
function deflatedZip(name,content,expected){
  const raw=enc.encode(content),data=deflateRawSync(raw),file=enc.encode(name),crc=crc32(raw);
  const head=new Uint8Array(30+file.length+data.length),h=new DataView(head.buffer);h.setUint32(0,0x04034b50,true);h.setUint16(4,20,true);h.setUint16(6,0x800,true);h.setUint16(8,8,true);h.setUint32(14,crc,true);h.setUint32(18,data.length,true);h.setUint32(22,expected??raw.length,true);h.setUint16(26,file.length,true);head.set(file,30);head.set(data,30+file.length);
  const central=new Uint8Array(46+file.length),c=new DataView(central.buffer);c.setUint32(0,0x02014b50,true);c.setUint16(4,20,true);c.setUint16(6,20,true);c.setUint16(8,0x800,true);c.setUint16(10,8,true);c.setUint32(16,crc,true);c.setUint32(20,data.length,true);c.setUint32(24,expected??raw.length,true);c.setUint16(28,file.length,true);central.set(file,46);
  const end=new Uint8Array(22),e=new DataView(end.buffer);e.setUint32(0,0x06054b50,true);e.setUint16(8,1,true);e.setUint16(10,1,true);e.setUint32(12,central.length,true);e.setUint32(16,head.length,true);
  const result=new Uint8Array(head.length+central.length+22);result.set(head);result.set(central,head.length);result.set(end,head.length+central.length);return result;
}
test('SPL template has complete Keil structure, truthful build status and unique base routines',()=>{
 const p=scaffold('stm32');assert.deepEqual(validateProject(p,'stm32'),[]);assert.match(p['Keil/MiniEmbedBuddy.uvprojx'],/stm32f10x_flash.c/);assert.match(p['BUILD_STATUS.md'],/未执行/);assert.ok(!Object.keys(p).some(x=>x.startsWith('Libraries/')));assert.equal(p['Core/Src/main.c'].includes('GPIO_Pin_13'),true);
 const q=packageProject({platform:'stm32',files:p,request:'新建基础LED闪烁工程，可编辑后重新导出。'});assert.deepEqual(plain(q),plain(p));
});
test('generated source controls Keil module, includes and vendor dependencies',()=>{
 const p=packageProject({platform:'stm32',files:{'Core/Src/main.c':'#include "board.h"\nint main(void){Board_Init();while(1){}}','Drivers/App/motor.c':'#include "motor.h"\n#include "stm32f10x_i2c.h"\nvoid motor_init(void){ADC_Cmd(ADC1, ENABLE); DMA_Cmd(DMA1_Channel1,ENABLE);}','Drivers/App/motor.h':'void motor_init(void);','README.md':'# 多模块控制'}});
 const project=p['Keil/MiniEmbedBuddy.uvprojx'];assert.match(project,/stm32f10x_adc.c/);assert.match(project,/stm32f10x_i2c.c/);assert.match(project,/stm32f10x_dma.c/);assert.ok(project.includes('..\\Drivers\\App\\motor.c'));assert.ok(project.includes('..\\Drivers\\App;'));assert.match(p['Core/Inc/stm32f10x_conf.h'],/stm32f10x_i2c.h/);assert.deepEqual(validateProject(p,'stm32'),[]);
});
test('packaging never replaces missing business code with a blink main',()=>{
 const p=packageProject({files:{'device.c':'void device(void){}'}});assert.equal(p['Core/Src/main.c'],undefined);assert.match(validateProject(p)[0],/main/);
 const hal=packageProject({files:{'main.c':'int main(void){HAL_Init();while(1){}}'}});assert.ok(validateProject(hal).some(e=>e.includes('HAL')));
 const duplicate=packageProject({files:{'main.c':'void Board_Init(void){}\nint main(void){while(1){}}'}});assert.ok(validateProject(duplicate).some(e=>e.includes('Board_Init')));
});
test('Arduino packages matching sketch folder and flattens unique driver includes',()=>{
 const p=packageProject({platform:'arduino',files:{'src/main.ino':'#include "../include/driver.h"\nvoid setup(){}\nvoid loop(){}','include/driver.h':'void drive(void);','src/driver.cpp':'#include "../include/driver.h"\nvoid drive(void){}'}});
 assert.ok(p['EmbeddedAgent/EmbeddedAgent.ino']);assert.ok(p['EmbeddedAgent/driver.cpp']);assert.match(p['EmbeddedAgent/EmbeddedAgent.ino'],/#include "driver.h"/);assert.deepEqual(validateProject(p,'arduino'),[]);
 assert.throws(()=>packageProject({platform:'arduino',files:{'a/test.h':'','b/test.h':''}}),/重名/);
 assert.deepEqual(validateProject(scaffold('arduino'),'arduino'),[]);
});
test('UTF8 ZIP round trip and standard CRC32 vector',async()=>{
 assert.equal(crc32(enc.encode('123456789')),0xcbf43926);const p={'说明.md':'# 中文\n引号 "x"，路径\\以及括号{}。','Core/Src/main.c':'int main(void){while(1){}}\n'};assert.deepEqual(plain(await readZip(makeZip(p))),p);
});
test('ZIP imports Deflate, checks declared sizes and CRC',async()=>{
 const source='中文源码\n'.repeat(600);assert.equal((await readZip(deflatedZip('README.md',source)))['README.md'],source);
 await assert.rejects(readZip(deflatedZip('main.c','a'.repeat(LIMITS.file+1000),10)),/大小|限制/);
 const corrupt=makeZip({'a.c':'int x=1;'});corrupt[33]^=1;await assert.rejects(readZip(corrupt),/校验/);
});
test('rejects traversal, absolute, repeated segments, Windows names and ambiguous ZIP paths',async()=>{
 for(const p of ['../x.c','a/../x.c','/a.c','C:/a.c','a\\b.c','a//b.c','a/./b.c','CON.txt','a/aux.c','x.c.','x.c '])assert.equal(validPath(p),false,p);
 await assert.rejects(readZip(rename(makeZip({'safe.c':'x'}),'safe.c','../x.c')),/非法/);
 await assert.rejects(readZip(rename(makeZip({'A.c':'x','B.c':'y'}),'B.c','a.c')),/重复/);
 assert.throws(()=>makeZip({'a.c':'a'.repeat(LIMITS.file+1)}),/128KB/);
 assert.throws(()=>makeZip(Object.fromEntries(Array.from({length:101},(_,i)=>[i+'.c','']))),/100/);
});
