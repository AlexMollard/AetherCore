import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {mkdir, readFile, writeFile} from 'node:fs/promises';
import {createServer} from 'node:http';
import {createRequire} from 'node:module';
import os from 'node:os';
import path from 'node:path';
import {pathToFileURL} from 'node:url';
import {checkBudgets, measureDistribution, qualifyAgentGame} from './distribution-metrics.mjs';
import {isHardwareAdapter} from '../web-runtime/browser-checks.mjs';
import {isExportPath, pakPaths, streamingPaths, validate3dAssets} from './export-paths.mjs';
import {overrideVerificationGateway} from './gateway-override.mjs';
import {launchChromium} from './launch-chromium.mjs';

const options=Object.fromEntries(process.argv.slice(2).map(arg=>{const i=arg.indexOf('=');return [arg.slice(2,i),arg.slice(i+1)];}));
const root=path.resolve(options.root), reportPath=path.resolve(options.report);
const report={schemaVersion:1,status:'failed',target:'web',profile:null,environment:{os:os.platform(),release:os.release()},checks:[],console:[],pageErrors:[]};
const started=performance.now();let browser,server;
try {
 const manifest=JSON.parse(await readFile(path.join(root,'manifest.json'),'utf8'));
 assert.equal(manifest.schemaVersion,1);assert.equal(manifest.target,'web');
 assert.ok(['webgpu-2d-v1','webgpu-3d-v1'].includes(manifest.profile),'Unsupported export profile');
 report.profile=manifest.profile;report.language=manifest.language;
 if(manifest.profile==='webgpu-3d-v1'){
  const requirements=manifest.adapterRequirements;
  assert.ok(requirements && typeof requirements==='object' && !Array.isArray(requirements),'3D adapter requirements missing');
  assert.ok(requirements.limits && typeof requirements.limits==='object' && Array.isArray(requirements.features) && Array.isArray(requirements.textureFormats),'Invalid 3D adapter requirements');
 }
 for(const file of manifest.files){
  assert.ok(isExportPath(file.path),'Manifest file must stay inside the package');
  const bytes=await readFile(path.join(root,file.path));assert.equal(bytes.length,file.sizeBytes);
  assert.equal(createHash('sha256').update(bytes).digest('hex'),file.sha256);
  if(/\.(m?js|html|wasm)$/.test(file.path))for(const marker of ['aetherTestInternal','aether_web_lose_device','aether_browser_test_panic','test-bridge.js'])assert.equal(bytes.includes(Buffer.from(marker)),false,marker+' leaked into export');
 }
 const contentPaths=pakPaths(await readFile(path.join(root,'game.pak')));
 if(manifest.files.some(file=>file.path==='streaming-manifest.json')){
  const streaming=JSON.parse(await readFile(path.join(root,'streaming-manifest.json'),'utf8'));
  for(const name of streamingPaths(manifest,streaming))contentPaths.add(name);
 }
 if(manifest.profile==='webgpu-3d-v1'){
  validate3dAssets(manifest,contentPaths);
  assert.ok(['2d','3d'].includes(manifest.project.startupSceneKind),'Missing startup scene kind');
  report.checks.push({name:'3d-cooked-package-contract',status:'passed'});
 }
 report.checks.push({name:'manifest-integrity-and-production-boundary',status:'passed'});
 let servedProject;
 if(process.env.AETHER_WEB_VERIFY_GATEWAY_URL!==undefined){
  assert.ok(manifest.files.some(file=>file.path==='project.js'),'Gateway override requires manifest-verified project.js');
  const overridden=overrideVerificationGateway(await readFile(path.join(root,'project.js')),process.env.AETHER_WEB_VERIFY_GATEWAY_URL);
  servedProject=overridden.bytes;report.gatewayOverride=overridden.override;
  report.checks.push({name:'verification-gateway-deployment-override',status:'passed',...overridden.override});
 }
 const require=createRequire(import.meta.url), module=process.env.AETHER_PLAYWRIGHT_MODULE || 'playwright';
 const {chromium}=require(module);assert.equal(require(path.join(module,'package.json')).version,manifest.toolchains.playwright);
 server=createServer(async(req,res)=>{
  try {
   const url=new URL(req.url,'http://localhost');
   if(url.pathname==='/favicon.ico'){res.writeHead(204).end();return;}
   if(url.pathname==='/embed.html'){const src=options.measure ? `http://localhost:${server.address().port}/nested/game/` : '/nested/game/';res.writeHead(200,{'Content-Type':'text/html'}).end(`<!doctype html><title>Relocated Web export iframe</title><iframe title="Game" sandbox="allow-scripts allow-same-origin" allow="autoplay; fullscreen; gamepad; webgpu" src="${src}" style="width:640px;height:700px;border:0"></iframe>`);return;}
   if(!url.pathname.startsWith('/nested/game/')){res.writeHead(404).end();return;}
   const name=decodeURIComponent(url.pathname.slice('/nested/game/'.length)) || 'index.html';
   if(!isExportPath(name) || !manifest.files.some(file=>file.path===name)){res.writeHead(403).end();return;}
   const bytes=name==='project.js' && servedProject!==undefined ? servedProject : await readFile(path.join(root,name));
   const mime={'.js':'text/javascript','.mjs':'text/javascript','.html':'text/html','.wasm':'application/wasm','.json':'application/json'}[path.extname(name)] || 'application/octet-stream';
   res.writeHead(200,{'Content-Type':mime,'Cache-Control':options.measure ? 'public, max-age=3600' : 'no-store'}).end(bytes);
  } catch {res.writeHead(404).end();}
 });
 const verificationPort=Number(options.port || process.env.AETHER_WEB_VERIFY_PORT || 0);
 assert.ok(Number.isInteger(verificationPort) && verificationPort>=0 && verificationPort<=65535,'Invalid verification port');
 await new Promise((resolve,reject)=>{server.once('error',reject);server.listen(verificationPort,'127.0.0.1',resolve);});
 const base=`http://127.0.0.1:${server.address().port}`;
 const executable=options.executable || process.env.AETHER_CHROME_EXECUTABLE;
 report.environment.browserExecutable=executable ? path.resolve(executable) : 'chrome';
 browser=await launchChromium(chromium, {...executable ? {executablePath:path.resolve(executable)} : {channel:'chrome'},headless:true,timeout:15000,args:['--enable-gpu']});
 report.environment.browserVersion=browser.version();
 const context=await browser.newContext();
 try {
  const page=await context.newPage();page.setDefaultTimeout(20000);
  page.on('console',message=>report.console.push({type:message.type(),text:message.text()}));page.on('pageerror',error=>report.pageErrors.push(error.stack));
  await page.goto(base+'/nested/game/');
  await page.waitForFunction(()=>(aetherRuntime.rendererReady && aetherRuntime.scene) || aetherRuntime.status==='failed');
  assert.notEqual(await page.evaluate(()=>aetherRuntime.status),'failed',JSON.stringify(await page.evaluate(()=>aetherRuntime.diagnostics)));
  report.environment.viewport=page.viewportSize();report.environment.canvas=await page.locator('#canvas').evaluate(canvas=>({width:canvas.width,height:canvas.height,devicePixelRatio}));
  report.environment.gpu=await page.evaluate(()=>aetherRuntime.adapter);assert.ok(isHardwareAdapter(report.environment.gpu),'Hardware WebGPU adapter required');
  assert.equal(await page.evaluate(()=>typeof globalThis.aetherTest),'undefined');
  assert.equal(await page.locator('#brand-icon').count(),1,'Use the actual editor icon');
  assert.ok(await page.locator('#brand-icon').evaluate(icon=>icon.complete && icon.naturalWidth>0));
  assert.equal(await page.evaluate(()=>aetherRuntime.scene),manifest.project.startupScene);
  await page.locator('#start').click();assert.equal(await page.evaluate(()=>document.activeElement?.id),'canvas','Play must focus the game without an extra click');await page.keyboard.down('Space');
  // Deferred actor/model initialization can fail after the first few successful frames.
  await page.waitForFunction(()=>aetherRuntime.ticks>=60 || aetherRuntime.status==='failed',undefined,{timeout:45000});
  await page.keyboard.up('Space');
  if(options.scenario==='agent-reference-v1'){report.agentGame=await qualifyAgentGame(page,context,base+'/nested/game/');}
  if(options.scenario==='ember-run-v1'){
   await page.keyboard.down('w');
   try{await page.waitForFunction(()=>/^10 EMBERS/.test(aetherRuntime.uiText),undefined,{timeout:4000});}finally{await page.keyboard.up('w');}
   await page.waitForFunction(()=>aetherRuntime.ticks>=120);
   assert.match(await page.evaluate(()=>aetherRuntime.uiText),/^10 EMBERS.*LIVES/,'Game remains playable beyond the old one-second fixture');
   assert.ok(await page.evaluate(()=>aetherRuntime.platform.scheduledSounds>0 && aetherRuntime.platform.peak>0),'Collectible produces real audio');
   await page.keyboard.press('r');
   await page.waitForFunction(()=>/^0 EMBERS.*3 LIVES/.test(aetherRuntime.uiText));
   await page.keyboard.down('w');
   try{await page.waitForFunction(()=>/^10 EMBERS/.test(aetherRuntime.uiText),undefined,{timeout:4000});}finally{await page.keyboard.up('w');}
   await page.waitForFunction(()=>/BEST/.test(aetherRuntime.uiText),undefined,{timeout:40000});
   await page.waitForFunction(()=>aetherRuntime.platform.committedWrites>0);
   assert.equal(await page.evaluate(()=>aetherPlatform.read('ember_best')),'10');
   report.emberRun={score:10,keyboardMovement:true,retry:true,realAudio:true,completedRun:true,savedBest:10};
   await page.reload();await page.waitForFunction(()=>aetherRuntime.rendererReady && aetherRuntime.storageReady);
   assert.equal(await page.evaluate(()=>aetherPlatform.read('ember_best')),'10','Best score survives a fresh reload');
   await page.locator('#start').click();assert.equal(await page.evaluate(()=>document.activeElement?.id),'canvas');
   await page.waitForFunction(()=>aetherRuntime.ticks>=3);
   report.checks.push({name:'ember-movement-score-audio-retry-and-persistent-best',status:'passed'});
  }
  report.directState=await page.evaluate(()=>{const{capture,...state}=aetherRuntime;return state;});
  assert.equal(report.directState.status,'running');assert.equal(report.directState.diagnostics.length,0);
  if(manifest.profile==='webgpu-3d-v1'){
   // This bridge-free observation is not tick-exact parity with native.
   await page.waitForTimeout(Number(options.captureSeconds || 2)*1000);
   const state=await page.evaluate(()=>aetherRuntime);
   assert.equal(state.status,'running');assert.equal(state.scene,manifest.project.startupScene);
   assert.equal(state.diagnostics.length,0);assert.ok(state.frames>0);
   const canvasScreenshot=path.join(path.dirname(reportPath),'web-export-canvas.png');
   await page.locator('#canvas').screenshot({path:canvasScreenshot});
   report.productionCanvas={path:canvasScreenshot,seconds:Number(options.captureSeconds || 2),frames:state.frames,
    scope:'Bridge-free relocated startup readiness and canvas capture; not native tick-exact parity'};
   report.checks.push({name:'production-startup-canvas',status:'passed'});
  }
  report.checks.push({name:'relocated-nested-path-gameplay',status:'passed'});
  const screenshot=path.join(path.dirname(reportPath),'web-export.png');await page.screenshot({path:screenshot});report.screenshot=screenshot;
  await page.evaluate(()=>Module._aether_web_stop());
  await page.goto(base+'/embed.html');
  await page.locator('iframe').waitFor();
  const frame=page.frames().find(frame=>frame.url().includes('/nested/game/'));
  assert.ok(frame);await frame.waitForFunction(()=>aetherRuntime.scene && aetherRuntime.rendererReady);
  await frame.locator('#start').click();assert.equal(await frame.evaluate(()=>document.activeElement?.id),'canvas','Iframe Play must focus the game');
  await frame.waitForFunction(()=>aetherRuntime.ticks>=60 || aetherRuntime.status==='failed',undefined,{timeout:45000});
  assert.equal(await frame.evaluate(()=>aetherRuntime.status),'running');
  report.iframePolicy=await frame.evaluate(()=>{const policy=document.featurePolicy;const supported=policy?.features() || [];return {origin:location.origin,secureContext:isSecureContext,webgpuPolicyRecognized:supported.includes('webgpu'),webgpuAllowed:supported.includes('webgpu') ? policy.allowsFeature('webgpu') : null,autoplayAllowed:policy?.allowsFeature('autoplay') ?? null};});
  assert.equal(report.iframePolicy.secureContext,true);assert.notEqual(report.iframePolicy.webgpuAllowed,false);
  if(options.scenario==='agent-reference-v1'){report.iframeGame=await qualifyAgentGame(frame,context,frame.url(),true);}
  report.checks.push({name:'local-iframe-gesture-and-gameplay',status:'passed'});
  await frame.evaluate(()=>Module._aether_web_stop());
  assert.equal(report.pageErrors.length,0,report.pageErrors.join('\n'));assert.equal(report.console.filter(item=>item.type==='error').length,0,JSON.stringify(report.console));
  const localFile=await context.newPage();try{
   await localFile.goto(pathToFileURL(path.join(root,'index.html')).href);
   assert.equal(await localFile.locator('#local-command').count(),1,'Direct file launches must explain how to start a local server');
   assert.equal(await localFile.locator('#local-command').isVisible(),true);
   assert.match(await localFile.locator('#result').innerText(),/local server/i);
  }finally{await localFile.close();}
  report.checks.push({name:'direct-file-launch-guidance',status:'passed'});
  const unavailable=await context.newPage();try{
   await unavailable.addInitScript(()=>Object.defineProperty(navigator,'gpu',{value:undefined,configurable:true}));
   await unavailable.goto(base+'/nested/game/');await unavailable.waitForFunction(()=>aetherRuntime.status==='failed');
   await unavailable.waitForFunction(()=>/WebGPU|localhost|HTTPS/.test(document.getElementById('result').textContent));
   report.unavailableState=await unavailable.evaluate(()=>aetherRuntime);
   assert.ok(report.unavailableState.diagnostics.some(item=>item.code==='WEBGPU_UNAVAILABLE'));
  }finally{await unavailable.close();}
  report.checks.push({name:'actionable-webgpu-unavailable',status:'passed'});
  if(options.measure || manifest.profile==='webgpu-3d-v1'){report.measurements=await measureDistribution(page,context,base+'/nested/game/');report.measurements.packageBytes=manifest.files.reduce((sum,file)=>sum+file.sizeBytes,0);report.measurements.zipBytes=options.zipBytes ? Number(options.zipBytes) : null;report.checks.push({name:'measured-hardware-gameplay',status:'passed'});if(options.budgets){const budgets=JSON.parse(await readFile(options.budgets,'utf8'));assert.equal(budgets.profile,manifest.profile,'Budget profile must match package');report.budgetChecks=checkBudgets({...report.measurements,zipBytes:Number(options.zipBytes),editToReadyMs:Number(options.editToReadyMs)},budgets);assert.equal(report.budgetChecks.status,'passed',JSON.stringify(report.budgetChecks));}else if(manifest.profile==='webgpu-3d-v1'){report.measurements.budgetStatus='unqualified: no measurement-derived 3D budgets supplied';}}
 }catch(error){report.failureStates=await Promise.all(context.pages().map(page=>page.evaluate(()=>globalThis.aetherRuntime).catch(()=>null)));throw error;}finally{await context.close();}
 report.status='passed';
}catch(error){report.error=error.stack;}
finally{
 await browser?.close();if(server){server.closeAllConnections();await new Promise(resolve=>server.close(resolve));}
 report.durationMs=performance.now()-started;report.cleanup={browserClosed:!browser||!browser.isConnected(),serverClosed:!server||!server.listening};
 await mkdir(path.dirname(reportPath),{recursive:true});await writeFile(reportPath,JSON.stringify(report,null,2));process.exitCode=report.status==='passed'?0:1;
}
