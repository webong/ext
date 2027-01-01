// library.mjs on lib/ledger and lib/agenda, in Node.js, Bun and Deno: the cases every language's
// binding runs (lib/<library>/testdata/binding/v1/cases.json). scripts/library-cases.sh builds both
// and runs it as a program: a runtime's own test runner is not needed.
import assert from 'node:assert/strict';
import {mkdtempSync,readFileSync,rmSync} from 'node:fs';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import process from 'node:process';
import {setTimeout as sleep} from 'node:timers/promises';
import {EngineError,Library} from './library.mjs';

const missing=['EXT_LEDGER_LIBRARY','EXT_AGENDA_LIBRARY'].filter(name=>!process.env[name]);
if(missing.length){
 console.log(`skip: set ${missing.join(' and ')}, or run scripts/library-cases.sh`);
 process.exit(process.env.EXT_LIBRARY_REQUIRED?1:0);
}
let failed=0;
async function test(name,body){
 try{await body();console.log(`ok   ${name}`);}catch(error){failed++;console.log(`FAIL ${name}\n`,error);}
}
const plain=value=>value!==null&&typeof value==='object'&&!Array.isArray(value);
function matches(want,got){
 if(plain(want))return plain(got)&&(Object.keys(want).length>0||Object.keys(got).length===0)&&Object.entries(want).every(([name,value])=>name in got&&matches(value,got[name]));
 if(Array.isArray(want))return Array.isArray(got)&&want.length===got.length&&want.every((value,i)=>matches(value,got[i]));
 return want===got;
}
async function runStep(library,objects,directory,step,call){
 const input={...step.input};
 for(const [member,name] of Object.entries(step.objects??{}))input[member]=objects[name];
 for(const [member,name] of Object.entries(step.paths??{}))input[member]=join(directory,name);
 if(step.open){objects[step.as]=library.open(step.open,input);return undefined;}
 if(step.close)return objects[step.close].close();
 return (step.on?objects[step.on]:library)[call](step.call,input);
}
const code=expected=>error=>error instanceof EngineError&&error.code===expected;

for(const name of ['ext_ledger','ext_agenda']){
 const library=new Library(name);
 const {cases}=JSON.parse(readFileSync(new URL(`../../../lib/${name.slice(4)}/testdata/binding/v1/cases.json`,import.meta.url),'utf8'));
 assert(cases.length>0);
 for(const call of ['call','callAsync'])for(const {name:title,steps} of cases)await test(`${name}: ${title} (${call})`,async()=>{
   const directory=mkdtempSync(join(tmpdir(),'ext-es-library-')),objects={};
   try{
     for(const step of steps){
       const answer=runStep(library,objects,directory,step,call);
       if(step.code){await assert.rejects(answer,code(step.code),JSON.stringify(step));continue;}
       const got=await answer;
       if('expect' in step)assert(matches(step.expect,got),`${JSON.stringify(step)}\ngot ${JSON.stringify(got)}`);
     }
   }finally{rmSync(directory,{recursive:true,force:true});}
 });
}
const ledger=new Library('ext_ledger');
await test('a call that waits leaves the event loop free',async()=>{
 const store=ledger.open('store',{backend:'memory'}),watches=[1,2,3].map(()=>ledger.open('watch',{store,buffer:8}));
 store.call('register',{schema:{namespace:'test.threads',version:'1'}});
 const next=Promise.all(watches.map(watch=>watch.callAsync('next',{timeout_ms:20_000})));
 await sleep(50);
 store.call('apply',{transaction:{namespace:'test.threads',vertices:[{id:'a',kind:'test.threads/node'}]}});
 assert.deepEqual((await next).map(change=>change.cursor),[1,1,1]);
 for(const watch of watches)watch.close();
 store.close();
});
await test('an object left behind is closed after those built on it',async()=>{
 const collect=globalThis.Bun?()=>globalThis.Bun.gc(true):globalThis.gc;
 if(!collect){assert(!process.env.EXT_LIBRARY_REQUIRED,'run with --expose-gc');return;}
 // What the binding keeps of an object, which does not keep the object itself.
 const stateOf=object=>object[Object.getOwnPropertySymbols(object)[0]];
 const states=(()=>{const store=ledger.open('store',{backend:'memory'}),watch=ledger.open('watch',{store,buffer:8});return [stateOf(store),stateOf(watch)];})();
 assert.deepEqual(states.map(state=>state.open),[true,true]);
 for(let i=0;i<50&&states.some(state=>state.open);i++){collect();await sleep(10);}
 assert.deepEqual(states.map(state=>state.open),[false,false]);
});
await test('what cannot be loaded',()=>{
 assert.throws(()=>new Library('ext_ledger',{path:'/does/not/exist/libext_ledger.so'}));
 assert.throws(()=>new Library('ext_ledger',{path:process.env.EXT_AGENDA_LIBRARY}));
 assert.throws(()=>new Library('../ext_ledger'),TypeError);
 assert.throws(()=>ledger.call('describe',[]),TypeError);
});
if(failed){console.log(`${failed} failed`);process.exitCode=1;}
