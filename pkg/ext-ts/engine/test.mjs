import test from 'node:test';
import assert from 'node:assert/strict';
import {readFile,mkdtemp,writeFile,symlink,rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {createHash} from 'node:crypto';
import {fileURLToPath} from 'node:url';
import {execFileSync} from 'node:child_process';
import {loadEngine,status} from './index.mjs';
// Archive install and the download helper; scripts/pledge-cengine.sh runs this file only.
import './archive.test.mjs';
import './download.test.mjs';
const engine=loadEngine(process.env.EXT_ENGINE_ADDON);
const descriptor=JSON.parse(await readFile(new URL('../../../lib/pledge/testdata/v1/descriptor.json',import.meta.url)));
function envelope(operation='echo',payload={value:7}){return {apiVersion:'ext.io.pc/v1',id:'1',plugin:descriptor.identity,contract:{name:'ext.conformance',version:'v1'},operation,payload,deadline:new Date(Date.now()+5000).toISOString()};}
test('C services and async guest dispatch',async()=>{
 assert.deepEqual(engine.service('descriptor.validate',descriptor),descriptor);
 const g=new engine.Guest({descriptor,handle:async r=>{await new Promise(resolve=>setTimeout(resolve,1));return {payload:r.payload};}});
 assert.deepEqual(await g.descriptor(),descriptor);
 assert.deepEqual((await g.invoke(envelope())).payload,{value:7});g.close();
});
test('public errors and private failure sanitization',async()=>{
 const g=new engine.Guest({descriptor,handle:async r=>{if(r.operation==='public-error')return {error:{code:'busy',message:'try again',retryAfterMilliseconds:10}};throw new Error('private secret');}});
 const publicReply=await g.invoke(envelope('public-error'));assert.equal(publicReply.error.code,'busy');assert.equal(publicReply.error.retryAfterMilliseconds,10);
 const privateReply=await g.invoke(envelope());assert.equal(privateReply.error.code,'operation_failed');assert.ok(!JSON.stringify(privateReply).includes('secret'));g.close();
});
test('abort with a late promise is safe',async()=>{
 const g=new engine.Guest({descriptor,handle:async()=>{await new Promise(r=>setTimeout(r,60));return {payload:'late'};}});
 const abort=new AbortController();setTimeout(()=>abort.abort(),5);
 await assert.rejects(g.invoke(envelope(),{signal:abort.signal}),e=>e.status===12);g.close();await new Promise(r=>setTimeout(r,80));
});
test('guest requests are answered from the JS thread, concurrently and within their time',async()=>{
 const g=new engine.Guest({descriptor,maxCallDuration:200,handle:async(r,context)=>{
  if(r.operation==='wait'){assert.ok(context.timeout<=200);await new Promise(resolve=>context.signal.addEventListener('abort',resolve));return {payload:'late'};}
  await new Promise(resolve=>setTimeout(resolve,r.payload.value));return {payload:r.payload};
 }});
 try{
  const replies=await Promise.all([30,10,20].map(value=>g.invoke(envelope('echo',{value}))));
  assert.deepEqual(replies.map(r=>r.payload),[{value:30},{value:10},{value:20}]);
  const hung=await g.invoke(envelope('wait'));
  assert.equal(hung.error?.code,'operation_failed');assert.equal(hung.payload,undefined);
 }finally{g.close();}
 await assert.rejects(g.invoke(envelope()),/guest closed/);
});
test('C host with async policy, generated calls and drain',{skip:!process.env.EXT_CENGINE_GUEST},async()=>{
 let verified=0,authorized=0;
 const host=await engine.Host.open({executable:process.env.EXT_CENGINE_GUEST,descriptor,verify:async()=>{verified++;return true;},authorize:async()=>{authorized++;return true;}});
 assert.equal(verified,1);const reply=await host.call({name:'ext.conformance',version:'v1'},'echo',{value:9});assert.deepEqual(reply.payload,{value:9});assert.equal(authorized,1);await host.drain();host.close();
});
test('C host denies before launch',{skip:!process.env.EXT_CENGINE_GUEST},async()=>{
 await assert.rejects(engine.Host.open({executable:process.env.EXT_CENGINE_GUEST,descriptor,verify:()=>false,authorize:()=>true}),e=>e.status===2);
});
test('C host calls cancel, close and hold the loop from Node\'s own loop',{skip:!process.env.EXT_CENGINE_GUEST},async()=>{
 const conformance={name:'ext.conformance',version:'v1'};
 const host=await engine.Host.open({executable:process.env.EXT_CENGINE_GUEST,descriptor,verify:()=>true,authorize:()=>true});
 try{
  const abort=new AbortController();
  const waiting=host.call(conformance,'wait',null,{signal:abort.signal,timeout:10_000});
  setTimeout(()=>abort.abort(),20);
  await assert.rejects(waiting,e=>e.status===12&&e.code==='canceled');
  const before=new AbortController();before.abort();
  await assert.rejects(host.call(conformance,'echo',{value:4},{signal:before.signal}),e=>e.status===12);
 }finally{host.close();}
 // A call abandoned in flight ends the session, so closing is checked on a host of its own.
 const other=await engine.Host.open({executable:process.env.EXT_CENGINE_GUEST,descriptor,verify:()=>true,authorize:()=>true});
 const pending=other.call(conformance,'wait',null,{timeout:10_000});
 await new Promise(resolve=>setTimeout(resolve,20));
 other.close();
 await assert.rejects(pending,e=>e.status===5&&e.code==='closed');
 await assert.rejects(other.call(conformance,'echo',{}),e=>e.status===5);
 // Nothing but a waiting call keeps a process alive, and it ends once the call settles.
 const script=`import {loadEngine} from ${JSON.stringify(new URL('./index.mjs',import.meta.url).href)};
  const engine=loadEngine(process.env.EXT_ENGINE_ADDON);
  const host=await engine.Host.open({executable:process.env.EXT_CENGINE_GUEST,descriptor:${JSON.stringify(descriptor)},verify:async()=>{await new Promise(r=>setTimeout(r,30));return true;},authorize:()=>true});
  host.call({name:'ext.conformance',version:'v1'},'echo',{value:5}).then(r=>{console.log(JSON.stringify(r.payload));host.close();});`;
 const out=execFileSync(process.execPath,['--input-type=module','-e',script],{env:process.env,timeout:20_000}).toString();
 assert.equal(out.trim(),'{"value":5}');
});
test('C integrity work and symlink rejection',async()=>{
 const root=await mkdtemp(join(tmpdir(),'ext-node-integrity-'));
 try{
   await writeFile(join(root,'data.txt'),'abc');
   const fileHash=createHash('sha256').update('abc').digest('hex');
   const expected=createHash('sha256').update(`./data.txt ${fileHash}\n`).digest('hex');
   assert.equal(await engine.directoryDigest(root),expected);
   await symlink(join(root,'data.txt'),join(root,'link'));
   await assert.rejects(engine.directoryDigest(root));
   await assert.rejects(engine.verifyArtifacts({},root));
 }finally{await rm(root,{recursive:true,force:true});}
});
test('C metadata observer does not expose payloads',{skip:!process.env.EXT_CENGINE_GUEST},async()=>{
 const events=[];
 const host=await engine.Host.open({executable:process.env.EXT_CENGINE_GUEST,descriptor,verify:()=>true,authorize:()=>true,observe:event=>events.push(event)});
 try{
  await host.call({name:'ext.conformance',version:'v1'},'echo',{secret:'private payload'});
  await new Promise(resolve=>setImmediate(resolve));
  assert.ok(events.some(e=>e.stage==='verify'));
  assert.ok(events.some(e=>e.stage==='invoke'));
  assert.ok(!JSON.stringify(events).includes('private payload'));
 }finally{host.close();}
});
test('C instance manager keeps leased values across replacement',async()=>{
 const created=[],disposed=[];
 const instances=new engine.Instances({capacity:4,validate:config=>{if(config.bad)throw new Error('rejected');},create:async({key,config})=>{const value={key,config};created.push(value);return value;},dispose:async value=>{disposed.push(value);}});
 await assert.rejects(instances.configure('db','r0',{bad:true}),e=>e.status===1);
 await instances.configure('db','r1',{n:1});
 const first=await instances.acquire('db');
 assert.deepEqual(first.value,{key:'db',config:{n:1}});assert.equal(first.revision,'r1');
 await instances.configure('db','r2',{n:2});
 const second=await instances.acquire('db');
 assert.equal(second.revision,'r2');assert.deepEqual(second.value,{key:'db',config:{n:2}});
 assert.deepEqual(disposed,[],'a leased value is never disposed');
 await first.release();await first.release();
 await second.release();
 await instances.remove('db');
 await assert.rejects(instances.acquire('db'),e=>e.status===10);
 await instances.close();
 assert.equal(created.length,2);assert.equal(disposed.length,2);
 await assert.rejects(instances.acquire('db'),e=>e.status===5);
});
test('C instance close waits for outstanding leases',async()=>{
 const disposed=[];
 const instances=new engine.Instances({create:({key})=>({key}),dispose:value=>{disposed.push(value.key);}});
 await instances.configure('a','r1',{});
 const lease=await instances.acquire('a');
 await assert.rejects(instances.close({timeout:50}),e=>e.status===6);
 await assert.rejects(instances.acquire('a'),e=>e.status===5);
 assert.deepEqual(disposed,[],'close never destroys a leased value');
 await lease.release();
 await instances.close();
 assert.deepEqual(disposed,['a']);
});
test('C stream manager scopes, sequences and cleans up',async()=>{
 const events=[];
 const streams=new engine.Streams({capacity:2,maxAge:60_000,open:async parameters=>{let at=0;const total=parameters.total;return {
   read:async limit=>{const items=[];while(items.length<limit&&at<total)items.push(at++);return {items,done:at>=total};},
   close:async()=>{events.push('close');}};}});
 const id=await streams.open('alice',{total:5});
 assert.match(id,/^[0-9a-f]{48}$/);
 assert.deepEqual(await streams.read('alice',id,1,3),{items:[0,1,2],done:false});
 assert.deepEqual(await streams.read('alice',id,2,2),{items:[3,4],done:true});
 await assert.rejects(streams.read('bob',id,1,1),e=>e.status===2);
 const other=await streams.open('alice',{total:9});
 assert.deepEqual(await streams.read('alice',other,1,1),{items:[0],done:false});
 await assert.rejects(streams.read('alice',other,9,1),e=>e.status===15);
 await streams.remove('alice',other);
 await assert.rejects(streams.read('alice',other,2,1),e=>e.status===2);
 await streams.close();
 assert.ok(events.includes('close'));
});
test('malformed requests are public invalid_request responses',async()=>{
 const g=new engine.Guest({descriptor,handle:async r=>({payload:r.payload})});
 try{
  const mutations={
   'empty id':r=>{r.id='';},'oversized id':r=>{r.id='i'.repeat(4096);},'wrong api':r=>{r.apiVersion='ext.plugin/v2';},
   'unknown operation':r=>{r.operation='nope';},'unknown contract':r=>{r.contract={name:'unknown',version:'v1'};},
   'other plugin':r=>{r.plugin={...r.plugin,id:'other'};},'no deadline':r=>{delete r.deadline;},
  };
  for(const [name,mutate] of Object.entries(mutations)){
   const r=envelope();mutate(r);const reply=await g.invoke(r);
   assert.equal(reply.error?.code,'invalid_request',name);assert.equal(reply.payload,undefined,name);
  }
  const expired=envelope();expired.deadline='2000-01-01T00:00:00Z';
  assert.equal((await g.invoke(expired)).error?.code,'operation_failed','an expired deadline is a failed operation, as in Go');
  const missing=envelope();delete missing.payload;
  assert.equal((await g.invoke(missing)).payload,null,'a missing payload is null, as in Go');
 }finally{g.close();}
});

// Progress events, reverse calls and data endpoints. The plugin is the C engine's
// scripted test guest (lib/pledge/tests/reverse.c), started as `<guest> --guest
// <mode>`; set EXT_REVERSE_TEST_GUEST to the built ext_reverse_test.
const reverseGuest=process.env.EXT_REVERSE_TEST_GUEST;
const reverseSkip=!reverseGuest;
const reverseDescriptor=()=>JSON.parse(execFileSync(reverseGuest,['--descriptor']).toString());
const run={name:'reverse.test',version:'v1'};
function services(seen){
 return {
  authorize:async(request,context)=>{seen.authorized.push(request);assert.ok(context.timeout>0);return request.operation!=='secret';},
  handle:async request=>{
   seen.handled.push(request);
   switch(request.operation){
    case 'sign':return {payload:'signed'};
    case 'empty':return {};
    case 'errok':return {error:{code:'policy',message:'refused for you',retryAfterMilliseconds:5}};
    case 'fail':throw new Error('private');
   }
   throw new Error('unexpected');
  },
  timeout:150,maxPayloadBytes:64,
 };
}
async function reverseHost(mode,reverse){
 const seen={authorized:[],handled:[]};
 const host=await engine.Host.open({executable:reverseGuest,arguments:['--guest',mode],descriptor:reverseDescriptor(),verify:()=>true,authorize:()=>true,...(reverse===false?{}:{reverse:services(seen)})});
 return {host,seen};
}
test('reverse calls are served by the host\'s policy and handler',{skip:reverseSkip},async()=>{
 let {host,seen}=await reverseHost('call:sign');
 let reply=await host.call(run,'run',{});
 assert.equal(reply.payload.reply.id,'g1');assert.equal(reply.payload.reply.payload,'signed');
 assert.equal(seen.authorized.length,1);assert.equal(seen.handled.length,1);
 const request=seen.handled[0];
 assert.equal(request.operation,'sign');assert.equal(request.surface,'signing');assert.equal(request.parent,'1');
 assert.deepEqual(request.plugin,{id:'reverse/guest',revision:'r1'});assert.deepEqual(request.payload,{n:1});
 host.close();
 // Every way a handler can answer, and what the plugin sees.
 for(const [mode,check] of [
  ['call:empty',r=>assert.equal(r.payload,null)],
  ['call:errok',r=>assert.deepEqual(r.error,{code:'policy',message:'refused for you',retryAfterMilliseconds:5})],
  ['call:fail',r=>assert.equal(r.error.code,'operation_failed')],
  ['call:secret',r=>assert.equal(r.error.code,'denied')],
  ['call:nothere',r=>assert.equal(r.error.code,'reverse_undeclared')],
 ]){
  ({host,seen}=await reverseHost(mode));
  reply=await host.call(run,'run',{});check(reply.payload.reply);
  if(mode==='call:secret')assert.equal(seen.handled.length,0);
  if(mode==='call:nothere')assert.equal(seen.authorized.length,0);
  host.close();
 }
 // A host that offers no services answers every request as unavailable.
 ({host}=await reverseHost('call:sign',false));
 reply=await host.call(run,'run',{});assert.equal(reply.payload.reply.error.code,'reverse_unavailable');host.close();
});
test('a plugin that breaks the framing ends the session',{skip:reverseSkip},async()=>{
 for(const mode of ['wrongparent','bad-id','bad-extra']){
  const {host}=await reverseHost(mode);
  await assert.rejects(host.call(run,'run',{}),e=>e.status===status.PROTOCOL,mode);
  await assert.rejects(host.call(run,'run',{}),mode);
  host.close();
 }
});
test('progress events arrive in order before the call settles',{skip:reverseSkip},async()=>{
 const {host}=await reverseHost('interleave');
 const events=[];let settled=false;
 const pending=host.call(run,'run',{},{onProgress:event=>{assert.equal(settled,false);events.push(event);}});
 const reply=await pending;settled=true;
 assert.deepEqual(events,[{kind:'log',text:'one'},{kind:'log',text:'two'}]);
 assert.equal(reply.payload.reply.payload,'signed');
 // A callback that throws does not fail the call, and a call without one works.
 const again=await host.call(run,'run',{},{onProgress:()=>{throw new Error('callback failed');}});
 assert.equal(again.payload.reply.payload,'signed');
 assert.equal((await host.call(run,'run',{})).payload.reply.payload,'signed');
 await assert.rejects(host.call(run,'run',{},{onProgress:'no'}),TypeError);
 await assert.rejects(host.call(run,'run',{},{onProgress(){},progress:{eventsPerSecond:-1}}),TypeError);
 host.close();
});
test('reverse options are checked before anything starts',()=>{
 const base={executable:'/nonexistent',descriptor,verify(){},authorize(){}};
 assert.throws(()=>new engine.Host({...base,reverse:{authorize(){}}}),TypeError);
 assert.throws(()=>new engine.Host({...base,reverse:{handle(){}}}),TypeError);
 assert.throws(()=>new engine.Host({...base,reverse:{authorize(){},handle(){},maxInFlight:-1}}),TypeError);
 assert.throws(()=>new engine.Host({...base,reverse:{authorize(){},handle(){},timeout:0}}),TypeError);
});
test('data endpoints reproduce every outcome of the shared fixture',async()=>{
 const fixture=JSON.parse(await readFile(new URL('../../../lib/pledge/testdata/v1/endpoint-cases.json',import.meta.url)));
 const outcome=fn=>{try{fn();return 'ok';}catch(error){return {[status.INVALID]:'invalid',[status.DENIED]:'denied',[status.EXPIRED]:'expired'}[error.status]??'error '+error.message;}};
 assert.equal(fixture.cases.length,213);
 const seen=new Set();
 for(const c of fixture.cases){
  assert.equal(outcome(()=>engine.endpoint.check(c.endpoint)),c.check,'check: '+c.name);
  assert.equal(outcome(()=>engine.endpoint.validate(c.endpoint,c.policy)),c.validate,'validate: '+c.name);
  seen.add(c.validate);
 }
 assert.deepEqual([...seen].sort(),['denied','expired','invalid','ok']);
 // An outcome is a status: nothing of the endpoint reaches the error.
 const secret={scheme:'ws',address:'localhost:80',token:'s3cr3t-t0ken',expiresAt:'2000-01-01T00:00:00Z'};
 try{engine.endpoint.validate(secret,{schemes:['ws'],now:'2030-01-01T00:00:00Z'});assert.fail('admitted');}
 catch(error){assert.equal(error.status,status.EXPIRED);assert.ok(!JSON.stringify(error).includes('s3cr3t')&&!error.message.includes('s3cr3t'));}
});
// The package store of the C engine through the addon. The Go store is the baseline: pkg/ext-go/cgoengine holds the C
// store to it, and this checks that the binding reaches the same behavior.
const {mkdir,readdir,stat,rename,chmod}=await import('node:fs/promises');
async function storePackage(dir,{id,revision,contract='example.read',body,tree=false,executableMain=false}){
 await rm(dir,{recursive:true,force:true});
 await mkdir(join(dir,'src'),{recursive:true});
 await writeFile(join(dir,'src','main.py'),body,{mode:executableMain?0o700:0o600});
 await chmod(join(dir,'src','main.py'),executableMain?0o700:0o600);
 const artifacts=[{name:'main',path:'src/main.py',sha256:createHash('sha256').update(body).digest('hex')}];
 if(tree){
  await mkdir(join(dir,'data','sub'),{recursive:true});
  await writeFile(join(dir,'data','x.txt'),'ex');await writeFile(join(dir,'data','sub','y.txt'),'why');
  await writeFile(join(dir,'data','run.sh'),'#!/bin/sh\n',{mode:0o700});await chmod(join(dir,'data','run.sh'),0o700);
  artifacts.push({name:'data',path:'data',sha256:(await engine.directoryDigest(join(dir,'data'))),kind:'tree'});
 }
 const manifest=JSON.stringify({apiVersion:'ext.io/v1',kind:'package',identity:{id,revision},contracts:[{name:contract,version:'v1',operations:[{name:'read'}]}],artifacts},null,'\t');
 await writeFile(join(dir,'plugin.json'),manifest+'\r\n\r\n');
 return dir;
}
const mode=async path=>(await stat(path)).mode&0o777;
const rejectsWith=(promise,code)=>assert.rejects(promise,e=>e.status===code);
test('C package store installs, upgrades, replaces and removes',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-node-store-'));
 const root=join(base,'store');
 const store=new engine.PackageStore(root);
 try{
  assert.deepEqual(await store.ids(),[]);
  await rejectsWith(store.load('example/a'),status.NOT_FOUND);
  await rejectsWith(store.remove('example/a'),status.NOT_FOUND);
  await rejectsWith(store.load('../bad'),status.INVALID);
  const first=await storePackage(join(base,'s1'),{id:'example/a',revision:'r1',body:'one',tree:true});
  await rejectsWith(store.upgrade(first),status.NOT_FOUND);
  const source=await readFile(join(first,'plugin.json'),'utf8');
  assert.equal(await store.install(first),source,'the manifest is copied as it was');
  assert.equal(await readFile(join(root,'example%2fa','plugin.json'),'utf8'),source);
  await rejectsWith(store.install(first),status.EXISTS);
  assert.deepEqual(await store.ids(),['example/a']);
  assert.equal(await store.load('example/a'),source);
  assert.equal(await mode(join(root,'example%2fa')),0o700);
  assert.equal(await mode(join(root,'example%2fa','src','main.py')),0o600);
  assert.equal(await mode(join(root,'example%2fa','data','run.sh')),0o700);
  const second=await storePackage(join(base,'s2'),{id:'example/a',revision:'r2',body:'two',tree:true});
  await store.upgrade(second);
  assert.equal(await readFile(join(root,'example%2fa','src','main.py'),'utf8'),'two');
  assert.deepEqual(await readdir(root),['example%2fa'],'no staging or backup left behind');
  await rejectsWith(store.upgrade(second),status.INVALID);
  const other=await storePackage(join(base,'s3'),{id:'example/a',revision:'r3',contract:'example.write',body:'three'});
  await rejectsWith(store.upgrade(other),status.MISMATCH);
  await store.replace(other);
  assert.equal(await readFile(join(root,'example%2fa','src','main.py'),'utf8'),'three');
  await store.remove('example/a');
  assert.deepEqual(await store.ids(),[]);
 }finally{store.close();await rm(base,{recursive:true,force:true});}
});
test('C package store refuses what is not what its manifest says, and bounds sizes',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-node-store-'));
 const root=join(base,'store');
 const store=new engine.PackageStore(root);
 try{
  const dir=await storePackage(join(base,'s'),{id:'example/c',revision:'r1',body:'cee',tree:true});
  await writeFile(join(dir,'extra.txt'),'unlisted');
  await rejectsWith(store.install(dir),status.INVALID);
  await rm(join(dir,'extra.txt'));
  await writeFile(join(dir,'src','main.py'),'changed');
  await rejectsWith(store.install(dir),status.MISMATCH);
  await writeFile(join(dir,'src','main.py'),'cee');
  await assert.rejects(store.install(join(base,'nowhere')));
  assert.deepEqual(await store.ids(),[]);
  assert.ok(!(await readdir(root).then(x=>x,()=>[])).length,'nothing left below the root');
  // directories that are not what their name says
  await store.install(dir);
  await rename(join(root,'example%2fc'),join(root,'example%2fz'));
  await rejectsWith(store.load('example/z'),status.MISMATCH);
  await rejectsWith(store.remove('example/z'),status.MISMATCH);
  await rename(join(root,'example%2fz'),join(root,'example%2fc'));
  await writeFile(join(root,'example%2fc','src','main.py'),'tampered');
  await rejectsWith(store.load('example/c'),status.MISMATCH);
  await writeFile(join(root,'stray'),'x');
  await rejectsWith(store.ids(),status.INVALID);
 }finally{store.close();await rm(base,{recursive:true,force:true});}
 // limits
 const base2=await mkdtemp(join(tmpdir(),'ext-node-store-'));
 try{
  const big=await storePackage(join(base2,'big'),{id:'example/f',revision:'r1',body:'three bytes'});
  const small=new engine.PackageStore(join(base2,'a'),{maxArtifactBytes:2});
  await rejectsWith(small.install(big),status.INVALID);small.close();
  const tree=await storePackage(join(base2,'tree'),{id:'example/g',revision:'r1',body:'ok',tree:true});
  const few=new engine.PackageStore(join(base2,'b'),{maxTreeFiles:2});
  await rejectsWith(few.install(tree),status.INVALID);few.close();
  const light=new engine.PackageStore(join(base2,'c'),{maxTreeBytes:4});
  await rejectsWith(light.install(tree),status.INVALID);light.close();
  assert.throws(()=>new engine.PackageStore(''),TypeError);
  assert.throws(()=>new engine.PackageStore(join(base2,'d'),{maxArtifactBytes:-1}),TypeError);
 }finally{await rm(base2,{recursive:true,force:true});}
});
test('C package store keeps the execute bit of a file artifact only when asked',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-node-store-'));
 const root=join(base,'store');
 const store=new engine.PackageStore(root);
 try{
  const dir=await storePackage(join(base,'s'),{id:'example/e',revision:'r1',body:'run me',executableMain:true});
  await store.install(dir);
  assert.equal(await mode(join(root,'example%2fe','src','main.py')),0o600);
  await store.replace(dir,{preserveExecutable:true});
  assert.equal(await mode(join(root,'example%2fe','src','main.py')),0o700);
 }finally{store.close();await rm(base,{recursive:true,force:true});}
});
test('C package store serializes concurrent calls and refuses calls once closed',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-node-store-'));
 const store=new engine.PackageStore(join(base,'store'));
 try{
  const sources=await Promise.all([0,1,2,3].map(i=>storePackage(join(base,'s'+i),{id:'example/t'+i,revision:'r1',body:'t'+i})));
  await Promise.all(sources.map(source=>store.install(source)));
  assert.deepEqual(await store.ids(),['example/t0','example/t1','example/t2','example/t3']);
  // closing with a call outstanding lets the call finish
  const pending=store.ids();store.close();
  assert.deepEqual(await pending,['example/t0','example/t1','example/t2','example/t3']);
  await rejectsWith(store.ids(),5); // closed
 }finally{store.close();await rm(base,{recursive:true,force:true});}
});
// A package serving example/v1 with one file artifact per {name,os,arch} and the entrypoints [name,runtime,artifact,protocol].
async function runnablePackage(dir,{id,artifacts,entrypoints}){
 const {mkdir}=await import('node:fs/promises');
 await rm(dir,{recursive:true,force:true});
 await mkdir(join(dir,'bin'),{recursive:true});
 const listed=[];
 for(const {name,os,arch} of artifacts){
  await writeFile(join(dir,'bin',name),name);
  listed.push({name,path:'bin/'+name,sha256:createHash('sha256').update(name).digest('hex'),...(os&&{os}),...(arch&&{arch})});
 }
 const manifest=JSON.stringify({apiVersion:'ext.io/v1',kind:'package',identity:{id,revision:'r1'},contracts:[{name:'example',version:'v1',operations:[{name:'read'}]}],artifacts:listed,
  entrypoints:entrypoints.map(([name,runtime,artifact,protocol])=>({name,runtime,artifact,protocols:[protocol]}))});
 await writeFile(join(dir,'plugin.json'),manifest);
 return dir;
}
test('C package store resolves the entrypoint of a reviewed package for a platform',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-node-store-'));
 const root=join(base,'store');
 const store=new engine.PackageStore(root);
 const protocol='example/v1';
 try{
  const source=await runnablePackage(join(base,'source'),{id:'example/run',
   artifacts:[{name:'generic'},{name:'linux',os:'linux'},{name:'linux-arm',os:'linux',arch:'arm64'},{name:'mac',os:'darwin'}],
   entrypoints:[['main','argv','generic',protocol],['main.linux','argv','linux',protocol],['fast','argv','linux-arm',protocol],
    ['main.darwin','argv','mac',protocol],['wasm','wasm','generic',protocol],['other','argv','generic','other/v1']]});
  await store.install(source);
  const dir=join(root,'example%2frun');
  const reviewed=await engine.directoryDigest(dir);
  const ask=(extra={})=>store.resolveEntrypoint({id:'example/run',contract:'example',version:'v1',protocol,reviewedDigest:reviewed,...extra});
  const chosen=(name,artifact)=>({name,artifact,path:join(dir,'bin',artifact),digest:reviewed});
  // the platform decides: a name or an artifact for another one is never chosen, and an entrypoint named
  // for this operating system with an artifact for it outscores the rest
  assert.deepEqual(await ask({os:'linux',arch:'arm64'}),chosen('main.linux','linux'));
  assert.deepEqual(await ask({os:'linux',arch:'amd64'}),chosen('main.linux','linux'));
  assert.deepEqual(await ask({os:'darwin',arch:'arm64'}),chosen('main.darwin','mac'));
  assert.deepEqual(await ask({os:'windows',arch:'amd64'}),chosen('main','generic'));
  // a platform left out is the one the engine was built for
  assert.equal((await ask()).digest,reviewed);
  // nothing is chosen without the digest the caller reviewed
  await rejectsWith(ask({reviewedDigest:''}),status.DENIED);
  await rejectsWith(ask({reviewedDigest:'wrong'}),status.DENIED);
  await rejectsWith(ask({reviewedDigest:reviewed.toUpperCase()}),status.DENIED);
  // what the package does not serve is unsupported
  await rejectsWith(ask({contract:'different'}),status.UNSUPPORTED);
  await rejectsWith(ask({version:'v2'}),status.UNSUPPORTED);
  await rejectsWith(ask({protocol:'none/v1'}),status.UNSUPPORTED);
  // an id that is not installed or not valid, and arguments that are not strings
  await rejectsWith(ask({id:'example/absent'}),status.NOT_FOUND);
  await rejectsWith(ask({id:'../bad'}),status.INVALID);
  await assert.rejects(ask({id:'a\0b'}));
  await assert.rejects(ask({id:5}),TypeError);
  await assert.rejects(ask({os:5}),TypeError);
  await assert.rejects(store.resolveEntrypoint(),TypeError);
  // a package changed behind the store's back is read first, so it is never chosen
  await writeFile(join(dir,'bin','linux'),'tampered');
  await rejectsWith(ask({os:'linux',arch:'arm64'}),status.MISMATCH);
  store.close();
  await rejectsWith(ask(),5); // closed
 }finally{store.close();await rm(base,{recursive:true,force:true});}
});
// The reports and the layered view: the Go store is the baseline, and this checks the addon reaches the same behavior.
test('C package store reports cover every entry',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-node-store-'));
 const root=join(base,'store');
 const store=new engine.PackageStore(root);
 try{
  // a missing root is empty, and asking does not make it
  assert.deepEqual(await store.list(),[]);
  assert.deepEqual(await store.verify(),[]);
  assert.deepEqual(await store.listUnverified(),{packages:[],problems:[]});
  await assert.rejects(stat(root),{code:'ENOENT'});
  const a=await storePackage(join(base,'s1'),{id:'example/a',revision:'r1',body:'one'});
  const b=await storePackage(join(base,'s2'),{id:'example/b',revision:'r1',body:'two',tree:true});
  await store.install(a);await store.install(b);
  const aDir=join(root,'example%2fa'),bDir=join(root,'example%2fb'); // the engine's cleaned path is what join gives
  const manifest=async dir=>JSON.parse(await readFile(join(dir,'plugin.json'),'utf8'));
  assert.deepEqual(await store.list(),[
   {id:'example/a',directory:aDir,layer:0,manifest:await manifest(a)},
   {id:'example/b',directory:bDir,layer:0,manifest:await manifest(b)}]);
  assert.deepEqual(await store.verify(),[
   {id:'example/a',directory:aDir,layer:0,status:0},
   {id:'example/b',directory:bDir,layer:0,status:0}]);
  // verify reports a bad entry and goes on; list fails closed; the unverified listing reads no artifact
  await writeFile(join(bDir,'src','main.py'),'tampered');
  assert.deepEqual(await store.verify(),[
   {id:'example/a',directory:aDir,layer:0,status:0},
   {id:'example/b',directory:bDir,layer:0,status:status.MISMATCH}]);
  await rejectsWith(store.list(),status.MISMATCH);
  const unverified=await store.listUnverified();
  assert.deepEqual(unverified.packages.map(p=>p.id),['example/a','example/b']);
  assert.deepEqual(unverified.problems,[]);
  // an entry that is not a package is a problem, an error in list and a status in verify; staging is skipped
  await writeFile(join(root,'stray'),'x');await mkdir(join(root,'.install-left'));
  await rejectsWith(store.list(),status.INVALID);
  const strays=await store.listUnverified();
  assert.deepEqual(strays.packages.map(p=>p.id),['example/a','example/b']);
  assert.deepEqual(strays.problems,[{id:'stray',directory:join(root,'stray'),layer:0,status:status.INVALID}]);
  assert.ok((await store.verify()).some(c=>c.id==='stray'&&c.status===status.INVALID));
 }finally{store.close();await rm(base,{recursive:true,force:true});}
});
test('C layered view serves the highest root and never writes',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-node-store-'));
 const high=join(base,'user'),low=join(base,'system'),absent=join(base,'absent');
 const top=new engine.PackageStore(high),bottom=new engine.PackageStore(low);
 let view;
 try{
  const winner=await top.install(await storePackage(join(base,'s1'),{id:'example/a',revision:'r1',body:'high'}));
  await bottom.install(await storePackage(join(base,'s2'),{id:'example/a',revision:'r1',body:'low'}));
  const lone=await bottom.install(await storePackage(join(base,'s3'),{id:'example/c',revision:'r1',body:'cee'}));
  view=new engine.LayeredPackageStore([high,low,absent]);
  assert.deepEqual(await view.load('example/a'),{manifest:winner,layer:0});
  assert.deepEqual(await view.load('example/c'),{manifest:lone,layer:1});
  await rejectsWith(view.load('example/none'),status.NOT_FOUND);
  await rejectsWith(view.load('../bad'),status.INVALID);
  const listed=await view.list();
  assert.deepEqual(listed.map(p=>[p.id,p.layer,p.directory]),[
   ['example/a',0,join(high,'example%2fa')],['example/c',1,join(low,'example%2fc')]],'one line per id, from the root that serves it');
  await assert.rejects(stat(absent),{code:'ENOENT'});
  // a shadowed copy is never read
  await writeFile(join(low,'example%2fa','src','main.py'),'tampered');
  await view.load('example/a');await view.list();
  // a damaged winner fails closed instead of falling back to the copy below
  await writeFile(join(high,'example%2fa','src','main.py'),'tampered');
  await rejectsWith(view.load('example/a'),status.MISMATCH);
  await rejectsWith(view.list(),status.MISMATCH);
  assert.ok((await view.verify()).some(c=>c.id==='example/a'&&c.layer===0&&c.status===status.MISMATCH));
  assert.deepEqual((await view.listUnverified()).packages.map(p=>[p.id,p.layer]),[['example/a',0],['example/c',1]]);
  // a closed view refuses, but lets a call in flight finish
  const pending=view.list().catch(error=>error.status);view.close();
  assert.equal(await pending,status.MISMATCH);
  await rejectsWith(view.list(),5);
 }finally{view?.close();top.close();bottom.close();await rm(base,{recursive:true,force:true});}
});
test('C layered view refuses what is not a set of roots',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-node-store-'));
 try{
  const one=join(base,'one');
  assert.throws(()=>new engine.LayeredPackageStore([]),TypeError);
  assert.throws(()=>new engine.LayeredPackageStore(['']),TypeError);
  assert.throws(()=>new engine.LayeredPackageStore('not an array'),TypeError);
  assert.throws(()=>new engine.LayeredPackageStore([one],{maxTreeFiles:-1}),TypeError);
  assert.throws(()=>new engine.LayeredPackageStore([one,one]),e=>e.status===status.INVALID);
  assert.throws(()=>new engine.LayeredPackageStore([one,one+'/./']),e=>e.status===status.INVALID,'the same root spelled differently');
  new engine.LayeredPackageStore([one,join(base,'two')]).close();
 }finally{await rm(base,{recursive:true,force:true});}
});

// The guest registry: the shared cases (lib/pledge/testdata/v1/registry-cases.json)
// against the C engine's relay guest (lib/pledge/tests/registry.c); set
// EXT_REGISTRY_TEST_GUEST to the built ext_registry_test.
const registryGuest=process.env.EXT_REGISTRY_TEST_GUEST;
const registrySkip=!registryGuest;
const registryCasesPath=process.env.EXT_REGISTRY_CASES??new URL('../../../lib/pledge/testdata/v1/registry-cases.json',import.meta.url).pathname;
async function relayHost(registry,name,{denyForward=false,denyReverse=false}={}){
 const descriptor=JSON.parse(execFileSync(registryGuest,['--descriptor',registryCasesPath,name]).toString());
 return engine.Host.open({executable:registryGuest,arguments:['--guest',registryCasesPath,name],descriptor,verify:()=>true,authorize:()=>!denyForward,registry,reverse:{authorize:()=>!denyReverse}});
}
test('guest registry: the shared cases',{skip:registrySkip},async()=>{
 const cases=JSON.parse(await readFile(registryCasesPath,'utf8'));
 for(const c of cases.cases){
  const registry=new engine.Registry();const hosts={};
  try{
   for(const [name,contract] of Object.entries(cases.guests)){
    hosts[name]=await relayHost(registry,name,{denyForward:(c.forwardDeny??[]).includes(name),denyReverse:(c.reverseDeny??[]).includes(name)});
    registry.register({name:contract,version:'v1'},hosts[name]);
   }
   for(const e of cases.edges)registry.route(e.from,e.to);
   for(const [i,step] of c.steps.entries()){
    if(step.unregister){registry.unregister({name:cases.guests[step.unregister],version:'v1'});continue;}
    const reply=await hosts[step.call].call({name:cases.guests[step.call],version:'v1'},step.operation,step.payload??null,{timeout:step.timeoutMs??5000});
    if(step.result!==undefined)assert.deepEqual(reply.payload,step.result,`${c.name} step ${i}`);
    else assert.ok(step.resultError.includes(reply.payload?.error?.code),`${c.name} step ${i}: ${JSON.stringify(reply.payload)}`);
   }
  }finally{for(const h of Object.values(hosts))h.close();}
 }
});
test('guest registry: configuration',{skip:registrySkip},async()=>{
 const registry=new engine.Registry();
 const b=await relayHost(registry,'b');
 assert.throws(()=>registry.register({name:'Not A Name',version:'v1'},b),e=>e.status===status.INVALID);
 assert.throws(()=>registry.register({name:'registry.other',version:'v1'},b),e=>e.status===status.UNSUPPORTED);
 registry.register({name:'registry.b',version:'v1'},b);
 assert.throws(()=>registry.register({name:'registry.b',version:'v1'},b),e=>e.status===status.EXISTS);
 const from={name:'registry.ask',version:'v1',operation:'echo-b'},to={name:'registry.b',version:'v1',operation:'echo'};
 registry.route(from,to);
 assert.throws(()=>registry.route(from,to),e=>e.status===status.EXISTS);
 assert.throws(()=>registry.route({...from,operation:'other'},{...to,operation:'Bad Name'}),e=>e.status===status.INVALID);
 assert.throws(()=>registry.unregister({name:'registry.x',version:'v1'}),e=>e.status===status.NOT_FOUND);
 registry.unregister({name:'registry.b',version:'v1'});
 // A host closed while registered leaves the registry first.
 registry.register({name:'registry.b',version:'v1'},b);b.close();
 assert.throws(()=>registry.unregister({name:'registry.b',version:'v1'}),e=>e.status===status.NOT_FOUND);
 assert.throws(()=>new engine.Host({executable:registryGuest,descriptor:{},verify:()=>true,authorize:()=>true,registry,reverse:{authorize:()=>true,handle:()=>({})}}),TypeError);
});

test('package writer holds ownership across async store mutations',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-node-writer-'));
 const home=join(base,'home'),lock=join(home,'.package-write.lock');
 const store=new engine.PackageStore(join(home,'plugins'));
 try{
  const source=await storePackage(join(base,'source'),{id:'example/writer',revision:'r1',body:'ok'});
  const result=await store.withWriter(home,async locked=>{
   await locked.install(source);
   await new Promise(resolve=>setTimeout(resolve,5));
   assert.throws(()=>new engine.PackageWriter(home),e=>e.status===status.EXISTS);
   const code=`import {loadEngine} from ${JSON.stringify(new URL('./index.mjs',import.meta.url).href)};
    const engine=loadEngine(process.env.EXT_ENGINE_ADDON);
    try{new engine.PackageWriter(${JSON.stringify(home)});process.exit(1);}catch(e){if(e.status!==18)throw e;}`;
   execFileSync(process.execPath,['--input-type=module','-e',code]);
   assert.equal(JSON.parse(await locked.load('example/writer')).identity.id,'example/writer');
   return 7;
  });
  assert.equal(result,7);
  const marker=new Error('callback failure');
  await assert.rejects(store.withWriter(home,async()=>{await Promise.resolve();throw marker;}),e=>e===marker);
  await engine.withPackageWriter(home,()=>store.remove('example/writer'));
  const writer=new engine.PackageWriter(home);
  await rename(lock,lock+'.old');
  const replacement=new engine.PackageWriter(home);
  assert.throws(()=>writer.close(),e=>e.status===status.MISMATCH);
  writer.close();
  assert.throws(()=>new engine.PackageWriter(home),e=>e.status===status.EXISTS);
  replacement.close();replacement.close();
  assert.throws(()=>new engine.PackageWriter(home+'\0elsewhere'),TypeError);
  await assert.rejects(store.withWriter(home,null),TypeError);
  await store.withWriter(home,async()=>{});
 }finally{store.close();await rm(base,{recursive:true,force:true});}
});

test('stores and layered views retain the host-selected manifest filename',async()=>{
 const base=await mkdtemp(join(tmpdir(),'ext-manifest-layout-'));
 const root=join(base,'store'),source=join(base,'source');
 let store,layered;
 try {
  await storePackage(source,{id:'example/custom',revision:'r1',body:'data'});
  await rename(join(source,'plugin.json'),join(source,'chosen.json'));
  store=new engine.PackageStore(root,{manifestPath:'chosen.json'});
  await store.install(source);
  layered=new engine.LayeredPackageStore([root],{manifestPath:'chosen.json'});
  assert.equal(JSON.parse((await layered.load('example/custom')).manifest).identity.id,'example/custom');
 } finally { if(layered)await layered.close();if(store)await store.close();await rm(base,{recursive:true,force:true}); }
});

test('peer events wait on libuv poll via notify_fd without starving the worker pool',{skip:process.platform==='win32'},async()=>{
 const code=`import assert from 'node:assert/strict';
  import {stat} from 'node:fs/promises';
  import {loadEngine} from ${JSON.stringify(new URL('./index.mjs',import.meta.url).href)};
  const engine=loadEngine(process.env.EXT_ENGINE_ADDON);
  const peers=Array.from({length:6},()=>new engine.Peer({mode:'directory'}));
  try{
   assert.deepEqual(await peers[0].events({timeout_ms:30}),[]);
   const t0=Date.now();
   const waits=peers.map(p=>p.events({timeout_ms:5000}).then(()=>'ok',e=>e.code));
   // With UV_THREADPOOL_SIZE=1, if events() consumed a libuv worker thread this stat()
   // and close() would stall for 5000ms.
   const st=await stat(process.execPath);
   assert.ok(st.size>0);
   await Promise.all(peers.map(p=>p.close()));
   const codes=await Promise.all(waits);
   const elapsed=Date.now()-t0;
   assert.ok(elapsed<2000,'expected immediate wakeup on close, took '+elapsed+'ms');
   for(const c of codes)assert.ok(c==='closed'||c==='not_found','unexpected code: '+c);
  }finally{await Promise.allSettled(peers.map(p=>p.close()));}`;
 execFileSync(process.execPath,['--input-type=module','-e',code],{env:{...process.env,UV_THREADPOOL_SIZE:'1'}});
});

test('EngineObject retains its watch callback across idle GC',async()=>{
 const code=`import assert from 'node:assert/strict';
  import {readFile} from 'node:fs/promises';
  import {loadEngine} from ${JSON.stringify(new URL('./index.mjs',import.meta.url).href)};
  const engine=loadEngine(process.env.EXT_ENGINE_ADDON);
  const descriptor=JSON.parse(await readFile(${JSON.stringify(new URL('../../../lib/pledge/testdata/v1/descriptor.json',import.meta.url).pathname)},'utf8'));
  const envelope=()=>({apiVersion:'ext.io.pc/v1',id:'1',plugin:descriptor.identity,contract:{name:'ext.conformance',version:'v1'},operation:'echo',payload:{value:7},deadline:new Date(Date.now()+5000).toISOString()});
  const g=new engine.Guest({descriptor,handle:async r=>({payload:r.payload})});
  try{
   assert.deepEqual((await g.invoke(envelope())).payload,{value:7});
   globalThis.gc();
   globalThis.gc();
   assert.deepEqual((await g.invoke(envelope())).payload,{value:7});
  }finally{g.close();}`;
 execFileSync(process.execPath,['--expose-gc','--input-type=module','-e',code],{env:process.env});
});
// Event streams (ext.stream/v2) on a guest written with ../index.mjs.
const streamHost=async()=>{
 const {registry}=await import('./testdata/stream-guest.mjs');
 return engine.Host.open({executable:process.execPath,arguments:[fileURLToPath(new URL('./testdata/stream-guest.mjs',import.meta.url)),'--serve'],descriptor:registry.descriptor,verify:()=>true,authorize:()=>true});
};
test('an event stream',async()=>{
 const host=await streamHost();
 try{
  const stream=await host.openStream({count:500});
  let n=0;
  while(n<500){
   const batch=await stream.read({timeout:10_000});
   assert.ok(batch.items.length>0);
   for(const item of batch.items)assert.deepEqual(item,{seq:++n,value:n});
   stream.ack(n);
  }
  assert.deepEqual(await stream.read({timeout:100}),{items:[],state:'running'});
  // A read waits while an input goes through.
  const reading=stream.read({timeout:10_000});
  await stream.send({hello:1});
  assert.deepEqual(await reading,{items:[{seq:501,value:{hello:1}}],state:'running'});
  // Leave it, and read on from the item before.
  const at=stream.position();
  assert.deepEqual({...at,id:''},{id:'',lifetime:'process',after:501,input:1});
  stream.detach();stream.detach();
  await assert.rejects(stream.read(),e=>e.status===status.CLOSED);
  const again=await host.resumeStream({...at,after:500});
  assert.deepEqual((await again.read({timeout:10_000})).items,[{seq:501,value:{hello:1}}]);
  await again.send(null);
  assert.deepEqual((await again.read({timeout:10_000})).items,[{seq:502,value:null}]);
  await again.stop();
  const rest=[];for await(const item of again)rest.push(item);
  assert.deepEqual(rest,[{seq:503,value:'bye'}]);
  assert.equal((await again.read()).state,'stopped');
  await assert.rejects(again.send('late'),e=>e.code==='sequence');
  await again.close();
  const gone=await host.resumeStream({...at,after:500});
  await assert.rejects(gone.read({timeout:10_000}),e=>e.status===status.NOT_FOUND);
 }finally{host.close();}
});
test('event stream refusals, cancellation and the end of the session',async()=>{
 const host=await streamHost();
 await assert.rejects(host.openStream({count:'many'}),e=>e.code==='invalid'&&e.status===undefined&&e.message!=='');
 const streams=[];for(let i=0;i<4;i++)streams.push(await host.openStream({count:0}));
 await assert.rejects(host.openStream({count:0}),e=>e.code==='busy');
 await streams.pop().close();
 const failing=await host.openStream({count:-1});
 await assert.rejects(async()=>{for await(const item of failing)assert.fail(item);},{code:'negative',message:'count is negative'});
 await failing.close();
 const abort=new AbortController();setTimeout(()=>abort.abort(),30);
 await assert.rejects(streams[0].read({signal:abort.signal}),e=>e.status===status.CANCELED);
 await streams[0].send(1);assert.deepEqual((await streams[0].read({timeout:10_000})).items,[{seq:1,value:1}]);
 const reads=streams.map(stream=>assert.rejects(stream.read(),e=>e.status===status.CLOSED));
 await new Promise(resolve=>setTimeout(resolve,30));
 streams[1].detach();await reads[1];
 host.close();await Promise.all(reads);
 await assert.rejects(host.openStream({count:0}),e=>e.status===status.CLOSED);
});
