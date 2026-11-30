import assert from 'node:assert/strict';
import {createRequire} from 'node:module';
import {mkdir,writeFile} from 'node:fs/promises';
import path from 'node:path';
import {isHardwareAdapter} from '../../../tools/experiments/rust-webgpu/browser-checks.mjs';

const require=createRequire(import.meta.url);
const {chromium}=require(process.env.AETHER_PLAYWRIGHT_MODULE || 'playwright');
const url=process.env.WILLOWMERE_URL || 'http://127.0.0.1:18991/';
const logs=path.resolve(process.env.WILLOWMERE_REPORT_DIR || 'logs/willowmere');
const report={status:'failed',steps:[],errors:[],consoleErrors:[]};
let browser,activeClient;
const pause=ms=>new Promise(resolve=>setTimeout(resolve,ms));
async function until(check,label,seconds=35){
 const end=Date.now()+seconds*1000;
 while(Date.now()<end){if(await check())return;await pause(100);}
 throw new Error('Timed out: '+label);
}
async function open(context){
 const page=await context.newPage();
 const wire={state:null,welcome:null,commands:[],closed:0,snapshots:0,rejections:[]};
 page.on('pageerror',e=>report.errors.push(e.stack));
 page.on('console',m=>{if(m.type()==='error')report.consoleErrors.push(m.text());});
 page.on('websocket',socket=>{
  socket.on('framereceived',({payload})=>{
   if(typeof payload==='string' || payload.length<=8 || payload[1]!==3)return;
   try{
    const packet=JSON.parse(payload.subarray(8).toString('utf8'));
    if(packet.type==='welcome')wire.welcome={player:packet.player};
    if(packet.type==='state'){wire.state=packet;wire.snapshots++;}
    if(packet.type==='error')wire.rejections.push(packet.message);
   }catch{}
  });
  socket.on('framesent',({payload})=>{
   if(typeof payload==='string' || payload.length<=8)return;
   try{const packet=JSON.parse(payload.subarray(8).toString('utf8'));if(packet.type!=='hello')wire.commands.push(packet.type);}catch{}
  });
  socket.on('close',()=>wire.closed++);
 });
 await page.goto(url);
 await page.waitForFunction(()=>globalThis.aetherRuntime?.rendererReady || globalThis.aetherRuntime?.status==='failed',undefined,{timeout:60000});
 assert.notEqual(await page.evaluate(()=>aetherRuntime.status),'failed',JSON.stringify(await page.evaluate(()=>aetherRuntime.diagnostics)));
 await page.locator('#start').click();
 await until(()=>wire.welcome && wire.state,'join');
 await page.waitForFunction(()=>aetherRuntime.ticks>5);
 return {page,wire};
}
function own(client){return client.wire.state?.players.find(p=>p.id===client.wire.state.you);}
function count(client,item){return own(client)?.inventory?.find(i=>i.item===item)?.count || 0;}
function record(step,client){report.steps.push({step,player:client.wire.state.you,tick:client.wire.state.tick,hp:own(client).hp,xp:own(client).xp,coins:count(client,'coin'),logs:count(client,'log'),ore:count(client,'ore'),visible:client.wire.state.players.length});}
async function pixel(client,x,y){
 const canvas=client.page.locator('#canvas');const rect=await canvas.boundingBox();
 const size=await canvas.evaluate(c=>({w:c.width,h:c.height}));
 client.lastInput={x,y,canvas:size,css:rect};
 await client.page.mouse.click(rect.x+x*rect.width/size.w,rect.y+y*rect.height/size.h,{delay:100});
}
async function click(client,x,y,z){
 const size=await client.page.locator('#canvas').evaluate(c=>({w:c.width,h:c.height}));
 const yaw=35*Math.PI/180,pitch=48*Math.PI/180;
 const d=[x-20.19,y-37.16,z-29.4];
 const right=[Math.cos(yaw),0,-Math.sin(yaw)],up=[-Math.sin(yaw)*Math.sin(pitch),Math.cos(pitch),-Math.cos(yaw)*Math.sin(pitch)];
 const dot=v=>v.reduce((sum,value,i)=>sum+value*d[i],0);
 await pixel(client,size.w/2+dot(right)*size.h/36,size.h/2-dot(up)*size.h/36);
}
await mkdir(logs,{recursive:true});
try{
 browser=await chromium.launch({...(process.env.AETHER_CHROME_EXECUTABLE ? {executablePath:path.resolve(process.env.AETHER_CHROME_EXECUTABLE)} : {channel:'chrome'}),headless:true,args:['--enable-gpu']});
 report.browserVersion=browser.version();
 const context=await browser.newContext({viewport:{width:1440,height:1000}});
 const a=await open(context);
 activeClient=a;
 report.adapter=await a.page.evaluate(()=>aetherRuntime.adapter);
 assert.ok(isHardwareAdapter(report.adapter),'Hardware WebGPU required');
 await until(()=>a.page.evaluate(()=>aetherRuntime.meshDraws>0),'visible village geometry');
 report.meshDraws=await a.page.evaluate(()=>aetherRuntime.meshDraws);
 assert.equal(await a.page.evaluate(()=>typeof globalThis.aetherTest),'undefined');
 report.initialOtherPlayers=a.wire.state.players.filter(p=>p.id!==a.wire.state.you).map(p=>p.id);
 if(process.env.WILLOWMERE_EXPECT_NATIVE==='1')assert.ok(report.initialOtherPlayers.length>0,'Expected the separately launched Vulkan client');
 record('join',a);
 await click(a,0,0,4);
 await until(()=>own(a)?.z>3,'click-to-move');record('click-to-move',a);
 await click(a,-4.5,1.5,3.5);
 await until(()=>count(a,'log')>=5,'five logs');record('five logs',a);
 await click(a,2.5,1,2.5);
 await until(()=>a.wire.state?.questComplete && count(a,'coin')>=5,'quest reward');record('quest reward',a);
 await click(a,9.5,.5,3.5);
 await until(()=>count(a,'ore')>=1,'copper');record('copper',a);
 await click(a,14.5,.5,12.5);
 await until(()=>count(a,'coin')>=7,'combat reward');assert.ok(own(a).hp<100);record('combat reward',a);
 await a.page.screenshot({path:path.join(logs,'webgpu-gameplay.png')});
 const tick=a.wire.state.tick,closed=a.wire.closed;
 for(let i=0;i<9;i++){await click(a,-8.5,0,-6.5);await pause(80);}
 await until(()=>a.wire.state.tick>tick+12,'blocked click feedback');
 assert.equal(a.wire.closed,closed,'Rejected gameplay must preserve the session');record('blocked click stays connected',a);
 const secondContext=await browser.newContext({viewport:{width:1440,height:1000}});
 const b=await open(secondContext);
 await until(()=>a.wire.state.players.some(p=>p.id===b.wire.state.you),'shared presence');
 assert.notEqual(a.wire.state.you,b.wire.state.you);
 assert.ok(a.wire.state.players.filter(p=>p.id!==a.wire.state.you).every(p=>!('inventory' in p)),'Remote progress remains private');
 record('second browser joins',a);
 await b.page.close();await secondContext.close();
 await until(()=>!a.wire.state.players.some(p=>p.id===b.wire.state.you),'leave propagation');record('second browser leaves',a);
 const player=a.wire.state.you;
 await a.page.setViewportSize({width:900,height:800});await pause(300);
 await a.page.screenshot({path:path.join(logs,'webgpu-compact.png')});
 const size=await a.page.locator('#canvas').evaluate(c=>({w:c.width,h:c.height}));
 const margin=size.w<900 || size.h<500 ? 8 : 16;
 const column=(Math.min(520,size.w*.46)-36)/2;
 await pixel(a,margin+12+column/2,size.h-margin-21.5);
 await until(()=>a.wire.closed>closed,'Disconnect button');
 a.wire.state=null;a.wire.welcome=null;
 await pixel(a,margin+24+column*1.5,size.h-margin-53.5);
 await until(()=>a.wire.welcome && a.wire.state,'Reconnect button');
 assert.equal(a.wire.state.you,player);assert.equal(count(a,'coin'),7);record('reconnect preserves profile',a);
 await until(()=>a.page.evaluate(()=>aetherRuntime.platform?.committedWrites>0),'credential storage');
 await a.page.reload();
 await a.page.waitForFunction(()=>aetherRuntime.rendererReady);
 a.wire.state=null;a.wire.welcome=null;
 await a.page.locator('#start').click();
 await until(()=>a.wire.welcome && a.wire.state,'reload resumes saved profile');
 assert.equal(a.wire.state.you,player);assert.equal(count(a,'coin'),7);record('reload preserves profile',a);
 for(const command of ['move','gather','talk','attack'])assert.ok(a.wire.commands.includes(command),'Actual client sent '+command);
 assert.equal(report.errors.length,0,report.errors.join('\n'));
 assert.equal(report.consoleErrors.length,0,report.consoleErrors.join('\n'));
 report.snapshots=a.wire.snapshots;report.commands=a.wire.commands;
 report.status='passed';await context.close();
}catch(error){
 report.error=error.stack;
 if(activeClient){
  report.lastState=activeClient.wire.state;report.commands=activeClient.wire.commands;report.rejections=activeClient.wire.rejections;report.lastInput=activeClient.lastInput;
  await activeClient.page.screenshot({path:path.join(logs,'webgpu-failure.png')}).catch(()=>{});
 }
}
finally{
 await browser?.close();report.browserClosed=!browser || !browser.isConnected();
 await writeFile(path.join(logs,'browser-gameplay.json'),JSON.stringify(report,null,2));
 console.log(JSON.stringify(report,null,2));process.exitCode=report.status==='passed'?0:1;
}
