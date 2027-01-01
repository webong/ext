// One of the engine's C libraries (ext_ledger, ext_agenda and any that follows) through the one
// interface they all have: a library opens objects, runs operations with JSON in and out, and
// describes itself (its interface.json). Nothing here knows one library from another.
//
// What calls into C is the runtime's own FFI: bun:ffi, Deno.dlopen, or node:ffi where Node.js has it
// (`--experimental-ffi`). Any other Node.js needs library.c built for it, a Node-API addon.
import {createRequire} from 'node:module';
import {Worker,isMainThread,parentPort,workerData} from 'node:worker_threads';
import process from 'node:process';

/** A library refused or failed: `code` is its code by name ("invalid", "not_found", ...). */
export class EngineError extends Error{
 constructor(code,action){super(`${action}: ${code}`);this.name='EngineError';this.code=code;}
}

const bytes=text=>new TextEncoder().encode(text);
const text=data=>new TextDecoder('utf-8',{fatal:true}).decode(data);
const exportsOf=name=>Object.fromEntries(['abi_version','open','call','close','free','code_name'].map(f=>[f,`${name}_${f}`]));

// Each loader returns {abiVersion(),codeName(code),open(config),call(handle,operation,input),close(handle)},
// where open and call answer [code,value].
// From an FFI's six functions: `read(address,length)` are bytes of C's, and `string(pointer)` its string.
function overFFI(c,{read,string,size=Number}){
 return {
   abiVersion:()=>c.abi_version(),
   codeName:code=>string(c.code_name(code)),
   open(config){
     const data=bytes(config),handle=new BigUint64Array(1);
     const code=c.open(data,size(data.length),handle);
     return [code,Number(handle[0])];
   },
   call(handle,operation,input){
     const data=bytes(input),out=new BigUint64Array(1),length=new BigUint64Array(1);
     const code=c.call(BigInt(handle),bytes(operation+'\0'),data,size(data.length),out,length);
     if(out[0]===0n)return [code,''];
     try{return [code,text(read(out[0],Number(length[0])))];}finally{c.free(out[0]);}
   },
   close:handle=>c.close(BigInt(handle)),
 };
}
function bun(name,path){
 const {dlopen,toArrayBuffer}=createRequire(import.meta.url)('bun:ffi'),names=exportsOf(name);
 const {symbols}=dlopen(path,{
   [names.abi_version]:{args:[],returns:'u32'},
   [names.open]:{args:['ptr','usize','ptr'],returns:'i32'},
   [names.call]:{args:['u64','ptr','ptr','usize','ptr','ptr'],returns:'i32'},
   [names.close]:{args:['u64'],returns:'i32'},
   [names.free]:{args:['ptr'],returns:'void'},
   [names.code_name]:{args:['i32'],returns:'cstring'},
 });
 const c=Object.fromEntries(Object.entries(names).map(([f,symbol])=>[f,symbols[symbol]]));
 return overFFI({...c,free:address=>c.free(Number(address))},{read:(address,length)=>new Uint8Array(toArrayBuffer(Number(address),0,length)),string:String});
}
function deno(name,path){
 const names=exportsOf(name),{UnsafePointer,UnsafePointerView}=Deno;
 const {symbols}=Deno.dlopen(path,{
   abi_version:{name:names.abi_version,parameters:[],result:'u32'},
   open:{name:names.open,parameters:['buffer','usize','buffer'],result:'i32'},
   call:{name:names.call,parameters:['u64','buffer','buffer','usize','buffer','buffer'],result:'i32'},
   close:{name:names.close,parameters:['u64'],result:'i32'},
   free:{name:names.free,parameters:['pointer'],result:'void'},
   code_name:{name:names.code_name,parameters:['i32'],result:'pointer'},
 });
 return overFFI({...symbols,free:address=>symbols.free(UnsafePointer.create(address))},{
   read:(address,length)=>new Uint8Array(UnsafePointerView.getArrayBuffer(UnsafePointer.create(address),length)),
   string:pointer=>pointer===null?'':UnsafePointerView.getCString(pointer),size:BigInt,
 });
}
function node(ffi,name,path){
 const names=exportsOf(name);
 const {functions}=ffi.dlopen(path,{
   [names.abi_version]:{arguments:[],return:'uint32'},
   [names.open]:{arguments:['buffer','uint64','buffer'],return:'int32'},
   [names.call]:{arguments:['uint64','buffer','buffer','uint64','buffer','buffer'],return:'int32'},
   [names.close]:{arguments:['uint64'],return:'int32'},
   [names.free]:{arguments:['pointer'],return:'void'},
   [names.code_name]:{arguments:['int32'],return:'pointer'},
 });
 const c=Object.fromEntries(Object.entries(names).map(([f,symbol])=>[f,functions[symbol]]));
 return overFFI(c,{read:(address,length)=>ffi.toBuffer(address,length),string:pointer=>pointer?ffi.toString(pointer):'',size:BigInt});
}
function load(name,path,addon){
 if(process.versions.bun)return bun(name,path);
 if(globalThis.Deno?.dlopen)return deno(name,path);
 if(addon)return createRequire(import.meta.url)(addon).load(name,path);
 const ffi=process.getBuiltinModule?.('node:ffi');
 if(ffi)return node(ffi,name,path);
 throw new Error(`no way to load ${name}: start Node.js 26 or later with --experimental-ffi, or build library.c and give its path as \`addon\` or in EXT_LIBRARY_ADDON`);
}
function defaultPath(name){
 const path=process.env[`${name.toUpperCase()}_LIBRARY`];
 if(path)return path;
 return process.platform==='win32'?`${name}.dll`:`lib${name}.${process.platform==='darwin'?'dylib':'so'}`;
}

// A call that waits runs in a worker thread, which loads the same library: handles belong to the
// process. A worker serves one call at a time, and up to idleLimit of them are kept for the next.
const idleLimit=4,workerMark='ext_engine_library',idle=[];
if(!isMainThread&&workerData?.[workerMark]){
 const libraries=new Map();
 parentPort.on('message',({name,path,addon,handle,operation,input})=>{
   let answer;
   try{
     const key=JSON.stringify([name,path]);
     if(!libraries.has(key))libraries.set(key,load(name,path,addon));
     answer={answer:libraries.get(key).call(handle,operation,input)};
   }catch(error){answer={error:String(error?.message??error)};}
   parentPort.postMessage(answer);
 });
}
function inWorker(request){
 const worker=idle.pop()??new Worker(new URL(import.meta.url),{workerData:{[workerMark]:true}});
 worker.ref();
 return new Promise((resolve,reject)=>{
   const settle=(action,value,alive)=>{
     worker.off('message',onMessage);worker.off('error',onError);worker.off('exit',onExit);
     if(alive&&idle.length<idleLimit){worker.unref();idle.push(worker);}else void worker.terminate();
     action(value);
   };
   const onMessage=({answer,error})=>error===undefined?settle(resolve,answer,true):settle(reject,new Error(error),true);
   const onError=error=>settle(reject,error,false);
   const onExit=()=>settle(reject,new Error('the worker thread ended'),false);
   worker.on('message',onMessage);worker.on('error',onError);worker.on('exit',onExit);
   worker.postMessage(request);
 });
}

// What is left of an object without the object: what closes it once nothing refers to it. Collection
// has no order, so a store may be found before the watch on it; it is busy then, and the watch closes it.
function end(state){
 if(state.holders>0||state.native.close(state.handle)!==0){state.abandoned=true;return;}
 ended(state);
}
function ended(state){
 state.open=false;
 for(const built of state.keep){built.holders--;if(built.abandoned&&built.open&&built.holders===0)end(built);}
 state.keep=[];
}
const left=new FinalizationRegistry(end);
const stateOf=Symbol('state'),run=Symbol('run'),check=Symbol('check');

const encode=(input={})=>{
 if(input===null||typeof input!=='object'||Array.isArray(input))throw new TypeError('input must be an object');
 return JSON.stringify(input);
};
const operationName=operation=>{
 if(typeof operation!=='string'||operation.includes('\0'))throw new TypeError('operation must be a string without NUL');
 return operation;
};

/** A library by its prefix, from the shared library at `path`, which stays loaded. */
export class Library{
 #native;#path;#addon;
 constructor(name,{path,addon}={}){
   if(!/^[a-z][a-z0-9_]*$/.test(name))throw new TypeError(`${JSON.stringify(name)} is not a library's prefix`);
   this.name=name;this.#path=path||defaultPath(name);this.#addon=addon||process.env.EXT_LIBRARY_ADDON;
   this.#native=load(name,this.#path,this.#addon);
   this.description=this.call('describe');
   if(this.description?.library!==name||this.description.abi_version!==this.#native.abiVersion())throw new EngineError('unsupported',name);
 }
 /** Runs one of the library's own operations and returns its result. */
 call(operation,input){return this[run](0,operationName(operation),encode(input));}
 /** As `call`, on a worker thread: the event loop goes on while the library works or waits. */
 async callAsync(operation,input){return this[run](0,operationName(operation),encode(input),true);}
 /** Opens an object of `kind`. An object as a value of `config` stands for its handle, and is kept
  * open while the new one is. */
 open(kind,config={}){
   const keep=[],values={...config,object:kind};
   for(const [member,value] of Object.entries(values))if(value instanceof LibraryObject){
     const state=value[stateOf];
     if(!state.open)throw new EngineError('closed',`${this.name} ${value.kind}`);
     keep.push(state);values[member]=state.handle;
   }
   const [code,handle]=this.#native.open(JSON.stringify(values));
   this[check](code,`open ${kind}`);
   return new LibraryObject(this,kind,{native:this.#native,handle,keep,open:true,holders:0,abandoned:false});
 }
 [run](handle,operation,input,wait=false){
   const result=([code,json])=>{this[check](code,operation);return json===''?null:JSON.parse(json);};
   if(!wait)return result(this.#native.call(handle,operation,input));
   return inWorker({name:this.name,path:this.#path,addon:this.#addon,handle,operation,input}).then(result);
 }
 [check](code,action){if(code!==0)throw new EngineError(this.#native.codeName(code)||'unknown',`${this.name} ${action}`);}
}

/** An object a library opened (`Library.open`), closed by `close`, by `using`, or some time after
 * nothing refers to it. */
export class LibraryObject{
 constructor(library,kind,state){
   this.library=library;this.kind=kind;
   Object.defineProperty(this,stateOf,{value:state});
   for(const built of state.keep)built.holders++;
   left.register(this,state,this);
 }
 #handle(){
   const state=this[stateOf];
   if(!state.open)throw new EngineError('closed',`${this.library.name} ${this.kind}`);
   return state.handle;
 }
 /** Runs one operation and returns its result. It blocks the thread until the library answers. */
 call(operation,input){return this.library[run](this.#handle(),operationName(operation),encode(input));}
 /** As `call`, on a worker thread: for an operation that waits. Where the operation takes
  * `timeout_ms`, that bounds the wait. */
 async callAsync(operation,input){
   const state=this[stateOf],handle=this.#handle();
   state.holders++; // until it settles, nothing closes the object behind its caller's back
   try{return await this.library[run](handle,operationName(operation),encode(input),true);}
   finally{state.holders--;if(state.abandoned&&state.open&&state.holders===0)end(state);}
 }
 /** Closes the object; closing it again does nothing. Throws `busy` while another open object is
  * built on it, and then it stays open. */
 close(){
   const state=this[stateOf];
   if(!state.open)return;
   this.library[check](state.native.close(state.handle),`close ${this.kind}`);
   left.unregister(this);
   ended(state);
 }
 [Symbol.dispose](){this.close();}
}
