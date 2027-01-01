// js-source guests (docs/adr-source-guests.md): a tree of JavaScript modules run in this process.
//
// The host opens an ordinary engine session whose backend is events; this module answers them. When
// the host starts, after `verify`, it reads the tree once into memory, holds what it read to the
// artifact's directory digest, and imports the root index.mjs from those bytes, never from disk, under
// URLs of the tree's own (ext-source://<digest>/index.mjs). Its default export is the SDK's Guest, which
// serveGuest then serves over memory instead of stdio, so a call, its progress and its reverse calls
// are what they are in a process, and the engine checks every frame the same way.
//
// JavaScript has no boundary inside a process: a source guest has this process's access, shares its
// event loop, stays loaded until the process ends and cannot be stopped at its deadline. A tree is
// imported once per process, and every host of it shares its guest.
import {createHash} from 'node:crypto';
import {constants} from 'node:fs';
import {lstat,open,opendir} from 'node:fs/promises';
import * as module from 'node:module';
import {isAbsolute,join} from 'node:path';
import {API_VERSION,decodeJSON,serveGuest} from '../index.mjs';

const ENTRY='index.mjs',SCHEME='ext-source:',MAX_DEPTH=64;
export const MAX_SOURCE_BYTES=16<<20,MAX_SOURCE_FILES=4096;

/** Why a tree did not start: `code` is the engine's name for it. */
class Refused extends Error{constructor(code,message,cause){super(message,{cause});this.code=code;}}

/** The regular files below root, as a Map of slash path to bytes. Links, special files, names with line
 * breaks and trees past the bounds are refused. */
export async function readTree(root,{maxBytes=MAX_SOURCE_BYTES,maxFiles=MAX_SOURCE_FILES}={}){
 const files=new Map();let total=0;
 async function walk(directory,prefix,depth){
   if(depth>MAX_DEPTH)throw new Refused('invalid','the tree is nested too deeply');
   for await(const {name} of await opendir(directory)){
     const path=prefix+name,full=join(directory,name),info=await lstat(full);
     if(/[\r\n]/.test(name))throw new Refused('invalid','a name in the tree has a line break');
     if(info.isDirectory()){await walk(full,path+'/',depth+1);continue;}
     if(!info.isFile())throw new Refused('invalid',`the tree holds a link or a special file: ${path}`);
     if(files.size>=maxFiles)throw new Refused('invalid','the tree has too many files');
     const file=await open(full,constants.O_RDONLY|(constants.O_NOFOLLOW??0));
     try{
       // Read from the open file, up to one byte past the bound, so a file that grows is caught too.
       const chunks=[];
       for(let left=maxBytes-total+1;left>0;){
         const {bytesRead,buffer}=await file.read(Buffer.allocUnsafe(Math.min(left,1<<16)));
         if(bytesRead===0)break;
         chunks.push(buffer.subarray(0,bytesRead));left-=bytesRead;total+=bytesRead;
       }
       if(total>maxBytes)throw new Refused('invalid','the tree is too large');
       files.set(path,Buffer.concat(chunks));
     }finally{await file.close();}
   }
 }
 await walk(root,'',0);
 return files;
}
/** The directory digest of a tree read by readTree: SHA-256 over one line `./<path> <sha256 of the
 * file>` per file, in the order of the paths' bytes, as lowercase hex. */
export function treeDigest(files){
 const sha256=data=>createHash('sha256').update(data).digest('hex');
 const paths=[...files.keys()].map(path=>[Buffer.from(path),path]).sort(([a],[b])=>Buffer.compare(a,b));
 return sha256(paths.map(([,path])=>`./${path} ${sha256(files.get(path))}\n`).join(''));
}

const trees=new Map(); // digest -> {files,guest: Promise}
let hooked=false;
const notFound=(specifier,parent)=>Object.assign(new Error(`Cannot find ${specifier} in the tree, imported from ${parent}`),{code:'ERR_MODULE_NOT_FOUND'});
const FORMATS={mjs:'module',js:'module',json:'json'};
function hook(){
 if(hooked)return;
 if(typeof module.registerHooks!=='function')throw new Refused('unsupported','js-source guests need Node.js 22.15 or later (module.registerHooks)');
 module.registerHooks({
   resolve(specifier,context,next){
     const parent=context.parentURL,inside=parent?.startsWith(SCHEME);
     if(specifier.startsWith(SCHEME)||(inside&&/^\.{0,2}\//.test(specifier))){
       const url=new URL(specifier,inside?parent:undefined);
       if(!fileOf(url))throw notFound(specifier,parent);
       return {url:url.href,shortCircuit:true};
     }
     // What a tree imports from outside itself is the process's: found as this package finds it, which
     // gives a tree the host's own copy of the SDK.
     return next(specifier,inside?{...context,parentURL:import.meta.url}:context);
   },
   load(url,context,next){
     if(!url.startsWith(SCHEME))return next(url,context);
     const file=fileOf(new URL(url));
     if(!file)throw notFound(url,'the host');
     const format=FORMATS[file.path.slice(file.path.lastIndexOf('.')+1)];
     if(!format)throw new TypeError(`${file.path}: a tree's modules are .mjs, .js (read as an ES module) and .json files`);
     return {format,source:new TextDecoder('utf-8',{fatal:true}).decode(file.data),shortCircuit:true};
   },
 });
 hooked=true;
}
function fileOf(url){
 let path;
 try{path=decodeURIComponent(url.pathname.slice(1));}catch{return undefined;}
 const data=trees.get(url.host)?.files.get(path);
 return data&&{path,data};
}
async function importTree(digest,files){
 hook();
 let tree=trees.get(digest);
 if(!tree){
   if(!files.has(ENTRY))throw new Refused('invalid',`the tree has no ${ENTRY} at its root`);
   trees.set(digest,tree={files});
   tree.guest=import(`${SCHEME}//${digest}/${ENTRY}`).then(({default:guest})=>{
     if(typeof guest?.handshake!=='function'||typeof guest.invoke!=='function')throw new Refused('invalid',`the tree's ${ENTRY} must export an ext-io Guest as its default`);
     return guest;
   },cause=>{throw new Refused('invalid','importing the tree failed',cause);});
 }
 return tree.guest;
}

const line=value=>Buffer.from(JSON.stringify(value)+'\n');
/** The guest's end of an in-memory connection, and what the host does with its lines. */
class Connection{
 #in=[];#wake;#closed=false;#take;
 constructor(take){
   this.#take=take;
   this.io={
     read:async()=>{
       while(!this.#in.length&&!this.#closed)await new Promise(resolve=>{this.#wake=resolve;});
       return this.#closed?null:this.#in.shift();
     },
     write:async bytes=>{
       if(this.#closed)throw new Error('the session is closed');
       // One frame a write, as the SDK writes them.
       this.#take(decodeJSON(bytes));
     },
     close:async()=>this.close(),
   };
 }
 send(value){if(!this.#closed){this.#in.push(line(value));this.#wake?.();}}
 close(){this.#closed=true;this.#wake?.();}
}

/** The events backend of one host: answers backend_connect and backend_invoke with the guest's. */
export class Source{
 #directory;#digest;#bounds;#object;#connection;#waiting=new Map();#last=Promise.resolve();#closed=false;
 /** Why the tree did not start, once it has not. */
 refusal;
 constructor({directory,digest,maxBytes=MAX_SOURCE_BYTES,maxFiles=MAX_SOURCE_FILES}){
   if(typeof directory!=='string'||!isAbsolute(directory))throw new TypeError('source.directory must be an absolute path');
   if(typeof digest!=='string'||!/^[0-9a-f]{64}$/.test(digest))throw new TypeError('source.digest must be 64 lowercase hexadecimal digits');
   if(!Number.isInteger(maxBytes)||maxBytes<1||maxBytes>1<<30)throw new TypeError('source.maxBytes must be 1..1073741824');
   if(!Number.isInteger(maxFiles)||maxFiles<1||maxFiles>1_000_000)throw new TypeError('source.maxFiles must be 1..1000000');
   this.#directory=directory;this.#digest=digest;this.#bounds={maxBytes,maxFiles};
 }
 /** Takes one of the host's events; true when it was this backend's. object is the host's. */
 event(event,object){
   switch(event.kind){
     case 'backend_connect':this.#answer(object,event.ticket,this.#connect(object));return true;
     case 'backend_invoke':
       // One call at a time, as over stdio: the engine may hand over the next before this one is done.
       this.#last=this.#last.then(()=>this.#answer(object,event.ticket,this.#exchange(event.data)));
       return true;
     case 'backend_close':this.close();return true;
   }
   return false;
 }
 async #answer(object,ticket,answer){
   let reply;
   try{reply={ticket,payload:await answer};}
   catch(error){reply={ticket,error:{code:'operation_failed',message:'the source guest failed'}};if(error instanceof Refused)this.refusal=error;}
   if(!this.#closed)try{object.call('answer',reply);}catch{} // too late, or the host has closed
 }
 async #connect(object){
   let files;
   try{files=await readTree(this.#directory,this.#bounds);}
   catch(error){throw error instanceof Refused?error:new Refused('io','the tree could not be read',error);}
   if(treeDigest(files)!==this.#digest)throw new Refused('mismatch','the tree is not what its digest says');
   const guest=await importTree(this.#digest,files);
   if(this.#closed)throw new Refused('closed','the host closed');
   this.#connection=new Connection(frame=>this.#frame(frame,object));
   // However the guest's side ends, the calls that wait on it end with it.
   serveGuest(this.#connection.io,guest).catch(()=>{}).then(()=>this.#end());
   const hello=await this.#exchange({apiVersion:API_VERSION,id:'hello',operation:'session.hello',deadline:new Date(Date.now()+30_000).toISOString()});
   return hello.payload;
 }
 #exchange(request){
   return new Promise((resolve,reject)=>{
     if(this.#closed||!this.#connection)return reject(new Error('the session is closed'));
     this.#waiting.set(request.id,{resolve,reject});
     this.#connection.send(request);
   });
 }
 #frame(frame,object){
   if(frame.frame==='progress'){object.call('backend_progress',{frame});return;}
   if(frame.frame==='reverse_request'){
     object.submit('backend_reverse',{frame}).then(answer=>this.#connection.send(answer),()=>this.close());
     return;
   }
   const waiting=this.#waiting.get(frame.id);
   this.#waiting.delete(frame.id);
   waiting?.resolve(frame);
 }
 #end(){
   for(const {reject} of this.#waiting.values())reject(new Error('the session has ended'));
   this.#waiting.clear();
 }
 /** Ends the guest's side: its signals abort, and what it still does reaches nobody. */
 close(){this.#closed=true;this.#connection?.close();this.#end();}
}
