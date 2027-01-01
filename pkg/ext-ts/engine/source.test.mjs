// js-source guests (docs/adr-source-guests.md): `new engine.Host({source})` runs a tree of JavaScript in
// this process. Every case of lib/pledge/testdata/v1/host-cases.json on testdata/source-guest, the
// frames and streams guests as trees, then what a source guest adds: the digest, the tree's bounds and
// links, where its modules come from, and one import per tree. Needs EXT_ENGINE_ADDON, as test.mjs does.
import assert from 'node:assert/strict';
import {mkdirSync,mkdtempSync,readFileSync,rmSync,symlinkSync,writeFileSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {dirname,join} from 'node:path';
import test,{after} from 'node:test';
import {fileURLToPath} from 'node:url';
import {loadEngine,status} from './index.mjs';
import {readTree,treeDigest} from './source.mjs';

const engine=loadEngine(process.env.EXT_ENGINE_ADDON);
const fixture=name=>JSON.parse(readFileSync(new URL('../../../lib/pledge/testdata/v1/'+name,import.meta.url),'utf8'));
const here=path=>fileURLToPath(new URL(path,import.meta.url));
const descriptor=fixture('descriptor.json'),contract={name:'ext.conformance',version:'v1'},TREE=here('./testdata/source-guest');
const allow={verify:()=>true,authorize:()=>true};
const roots=[];
after(()=>{for(const root of roots)rmSync(root,{recursive:true,force:true});});
function tree(files){
 const root=mkdtempSync(join(tmpdir(),'ext-js-source-'));roots.push(root);
 for(const [path,data] of Object.entries(files)){mkdirSync(dirname(join(root,path)),{recursive:true});writeFileSync(join(root,path),data);}
 return root;
}
const probe=(body,files)=>tree({'index.mjs':`import {Guest} from 'ext-io/plugin';\n${body}\nexport default new Guest(${JSON.stringify(descriptor)},{handler:({payload},signal)=>probe(payload,signal)});\n`,...files});
const source=async(directory,options)=>({directory,digest:options?.digest??await engine.directoryDigest(directory),...options});
const open=async(directory,options,host)=>engine.Host.open({...allow,descriptor,source:await source(directory,options),...host},{timeout:10_000});
const echo=async(host,payload={},options)=>{const {payload:result,error}=await host.call(contract,'echo',payload,options);assert.equal(error,undefined);return result;};
const refused=(code,message)=>error=>error.code===code&&error.status===status[code.toUpperCase()]&&(!message||message.test(error.message));

test('every shared host case on a source tree',async t=>{
 const names=Object.fromEntries(Object.entries(status).map(([name,value])=>[value,name.toLowerCase()]));
 for(const c of fixture('host-cases.json').cases)await t.test(c.name,async()=>{
   const d=structuredClone(descriptor);if(c.revision)d.identity.revision=c.revision;
   const host=new engine.Host({descriptor:d,source:await source(TREE),verify:()=>c.verify!=='deny',authorize:()=>c.authorize!=='deny'});
   try{
     assert.equal(await host.start({timeout:5_000}).then(()=>'ok',e=>names[e.status]),c.start??'ok');
     if(c.start)return;
     for(const step of c.steps??[]){
       if(step.close){host.close();continue;}
       if(step.state)continue; // this host has no state to ask; the calls around it show it
       const got=await host.call(contract,step.call,step.payload??null,{timeout:step.timeoutMs??3_000}).catch(e=>({status:names[e.status]}));
       if(step.fails)assert(got.status||got.error,JSON.stringify(got));
       else if(step.status)assert([step.status].flat().includes(got.status),JSON.stringify(got));
       else if(step.error)assert.deepEqual(got.error,step.error);
       else assert.deepEqual(got.payload,step.result);
     }
   }finally{host.close();}
 });
});
test('progress and reverse calls, as over stdio',async()=>{
 // The frames conformance guest, whose last line serves stdio: as a tree it exports its guest instead.
 const text=readFileSync(here('../examples/frames/guest.mjs'),'utf8').replace('../../index.mjs','ext-io/plugin')
   .replace("import { nodeIO } from '../../node.mjs';\n",'').replace('await serveGuest(nodeIO(process.stdin, process.stdout), guest);','export default guest;');
 const calls=[],frames={name:'ext.frames',version:'v1'};
 const host=await open(tree({'index.mjs':text}),{},{descriptor:fixture('frames-descriptor.json'),reverse:{
   authorize:request=>request.operation!=='secret',
   handle:async request=>{calls.push(request.operation);return request.operation==='sign'?{payload:'signed'}:request.operation==='errok'?{error:{code:'policy',message:'refused for you',retryAfterMilliseconds:5}}:{payload:null};},
 }});
 const run=async(operation,payload,options)=>(await host.call(frames,operation,payload,options)).payload;
 const events=[];
 assert.deepEqual(await run('stream',null,{onProgress:event=>{events.push(event);}}),{done:true});
 assert.deepEqual(events,[{kind:'progress',completed:1,total:3},{kind:'log',stream:'out',text:'hello'},{kind:'log',stream:'err',text:'oops'}]);
 const flood=[],{dropped}=await run('flood',{count:300},{onProgress:event=>{flood.push(event);},progress:{eventsPerSecond:10}});
 assert(dropped>0);assert.equal(flood.reduce((sum,event)=>sum+(event.dropped??0),0),dropped);
 assert.deepEqual(await run('call',{op:'sign',payload:{n:1}}),{result:'signed'});
 assert.equal((await run('call',{op:'secret'})).error.code,'denied');
 assert.deepEqual(await run('call',{op:'errok'}),{error:{code:'policy',message:'refused for you',retry:5}});
 // A call outside any call, from the guest's own background work.
 await run('idle');
 assert.deepEqual(await run('collect',null,{timeout:10_000}),{result:'signed'});
 assert.deepEqual(calls,['sign','errok','sign']);
 host.close();
});
test('event streams',async()=>{
 const text=readFileSync(here('./testdata/stream-guest.mjs'),'utf8').replace('../../index.mjs','ext-io/plugin')
   .replace("import { nodeIO } from '../../node.mjs';\n",'')+'\nexport default registry.guest({ authorize() { } });\n';
 const {registry}=await import('./testdata/stream-guest.mjs');
 const host=await open(tree({'index.mjs':text}),{},{descriptor:registry.descriptor});
 const stream=await host.openStream({count:120});
 for(let n=0;n<120;){const {items}=await stream.read({timeout:10_000});for(const item of items)assert.deepEqual(item,{seq:++n,value:n});stream.ack(n);}
 const reading=stream.read({timeout:10_000});
 await stream.send('in');
 assert.deepEqual((await reading).items,[{seq:121,value:'in'}]);
 await stream.stop();
 const rest=[];for await(const item of stream)rest.push(item.value);
 assert.deepEqual(rest,['bye']);
 await stream.close();host.close();
});
test('the digest is the engine\'s, and a tree must match it when the host starts',async()=>{
 const digest=await engine.directoryDigest(TREE);
 assert.match(digest,/^[0-9a-f]{64}$/);
 // Byte order, not JavaScript's order of UTF-16 units.
 const odd=tree({'index.mjs':'x','a/b':'1','a.b':'2','\u{1F600}':'3','\uFF21':'4'});
 for(const root of [TREE,odd])assert.equal(treeDigest(await readTree(root)),await engine.directoryDigest(root));
 await assert.rejects(open(TREE,{digest:(digest[0]==='0'?'1':'0')+digest.slice(1)}),refused('mismatch'));
 const root=probe('const probe=()=>1;');
 const host=new engine.Host({...allow,descriptor,source:await source(root)});
 writeFileSync(join(root,'index.mjs'),'// changed\n');
 await assert.rejects(host.start(),refused('mismatch'));
 host.close();
});
test('the options are checked',async()=>{
 const good=await source(TREE);
 for(const bad of [{...good,directory:'relative'},{...good,digest:'abc'},{...good,digest:good.digest.toUpperCase()},{...good,maxBytes:0},{...good,maxFiles:1.5}])
   assert.throws(()=>new engine.Host({...allow,descriptor,source:bad}),TypeError);
 assert.throws(()=>new engine.Host({...allow,descriptor,source:good,executable:'/bin/true'}),TypeError);
});
test('a tree without a guest does not start',async()=>{
 for(const [files,message] of [[{'main.mjs':'export default 1'},/no index\.mjs/],[{'index.mjs':'export default 1'},/export an ext-io Guest/],
   [{'index.mjs':'throw new Error("broken")'},/importing the tree failed/],[{'index.mjs':'this is not JavaScript'},/importing/],[{'index.mjs':Buffer.from([0xff,0xfe])},/importing/],
   [{'index.mjs':'import "./missing.mjs"'},/importing/],[{'index.mjs':'import "./data.txt"','data.txt':'x'},/importing/]])
   await assert.rejects(open(tree(files)),refused('invalid',message));
 await assert.rejects(open(join(tmpdir(),'ext-js-source-absent'),{digest:'0'.repeat(64)}),refused('io'));
});
test('the tree is bounded, and holds no links',async()=>{
 const root=probe('const probe=()=>1;',{'data.txt':'-'.repeat(4096)});
 await assert.rejects(open(root,{maxBytes:4096}),refused('invalid',/too large/));
 await assert.rejects(open(root,{maxFiles:1}),refused('invalid',/too many files/));
 (await open(root)).close();
 if(process.platform==='win32')return; // links need privileges there
 const digest=await engine.directoryDigest(root);
 symlinkSync('index.mjs',join(root,'link.mjs'));
 await assert.rejects(open(root,{digest}),refused('invalid',/link/));
});
test('modules come from the tree, and never from disk',async()=>{
 const root=probe(`import {counter} from './lib/counter.js';import data from './data.json' with {type:'json'};
const probe=async()=>({n:++counter.n,data,late:(await import('./lib/late%20one.mjs')).default,url:import.meta.url.startsWith('ext-source://')});`,
   {'lib/counter.js':'export const counter={n:0};','data.json':'[1]','lib/late one.mjs':"import {counter} from './counter.js';export default counter.n;"});
 const host=await open(root);
 rmSync(root,{recursive:true});
 assert.deepEqual(await echo(host),{n:1,data:[1],late:1,url:true});
 assert.deepEqual(await echo(host),{n:2,data:[1],late:1,url:true});
 host.close();
});
test('a tree is imported once per process, and two trees do not meet',async()=>{
 const root=probe('let n=0;const probe=()=>++n;');
 const [a,b]=await Promise.all([open(root),open(root)]);
 assert.equal(await echo(a),1);assert.equal(await echo(b),2);
 const body="import {value} from './handler.mjs';const probe=()=>value;";
 const [c,d]=await Promise.all(['c','d'].map(v=>open(probe(body,{'handler.mjs':`export const value=${JSON.stringify(v)};`}))));
 assert.equal(await echo(c),'c');assert.equal(await echo(d),'d');
 for(const host of [a,b,c,d])host.close();
});
test('calls made together are served one at a time, and a closed host ends them',async()=>{
 const host=await open(probe('let busy=0;const probe=async({wait},signal)=>{if(busy++)throw new Error("two at once");await new Promise((resolve,reject)=>{const timer=setTimeout(resolve,wait);signal.addEventListener("abort",()=>{clearTimeout(timer);globalThis.extSourceAborted=true;reject(signal.reason);});});busy--;return wait;};'));
 assert.deepEqual(await Promise.all([5,1,3].map(wait=>echo(host,{wait}))),[5,1,3]);
 const waiting=assert.rejects(echo(host,{wait:60_000}),refused('closed'));
 await new Promise(resolve=>setTimeout(resolve,50));
 host.close();
 await waiting;
 await new Promise(resolve=>setTimeout(resolve,50));
 assert.equal(globalThis.extSourceAborted,true,'the guest\'s signal');
});
test('a policy that does not answer denies within the call\'s time',async()=>{
 const host=await open(TREE,{},{authorize:()=>new Promise(()=>{})});
 await assert.rejects(host.call(contract,'echo',null,{timeout:200}),e=>[status.DENIED,status.TIMEOUT].includes(e.status));
 host.close();
});
