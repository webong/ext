import {createRequire} from 'node:module';
import {mkdtemp,rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {download} from './download.mjs';
export {download,MAX_REDIRECTS,DEFAULT_MAX_BYTES} from './download.mjs';
const require=createRequire(import.meta.url);
const json=value=>JSON.stringify(value??null);
const timeout=value=>{value??=30_000;if(!Number.isInteger(value)||value<1||value>0xffffffff)throw new TypeError('timeout must be 1..4294967295 milliseconds');return value;};
// Cancellation belongs to each callback invocation. A late promise can settle
// safely after native timeout; the addon retains no borrowed engine pointers.
function callback(fn,policy){
  if(typeof fn!=='function')throw new TypeError('callback required');
  return (raw,remaining,reply)=>{
    const controller=new AbortController();const timer=setTimeout(()=>controller.abort(),remaining);timer.unref();
    Promise.resolve().then(()=>fn(JSON.parse(raw),{signal:controller.signal,timeout:remaining})).then(value=>{
      if(policy){reply(value===false?2:0,0,'null');return;}
      if(value?.error!==undefined)reply(0,1,json(value.error));else reply(0,0,json(value?.payload));
    }).catch(()=>reply(policy?2:7,0,'null')).finally(()=>clearTimeout(timer));
  };
}

// Resource managers: C calls this function on engine threads; the addon blocks
// the calling worker until reply. Fields are NUL separated after the operation.
function managerCallback(handlers){
  return (raw,remaining,reply)=>{
    const [op,...fields]=raw.split('\0');
    const controller=new AbortController();const timer=setTimeout(()=>controller.abort(),remaining);timer.unref();
    const context={signal:controller.signal,timeout:remaining};
    Promise.resolve().then(()=>handlers[op]?.(fields,context)).then(value=>reply(0,0,value===undefined?'null':String(value))).catch(error=>reply(error?.status??7,0,'null')).finally(()=>clearTimeout(timer));
  };
}
const invalid=message=>Object.assign(new Error(message),{status:1});
// Progress events are handed to the caller's function one at a time, in order, and
// the call's promise settles only after the last one has been: a function that
// throws or rejects must not fail the call.
function progressCallback(fn){
  return (raw,_remaining,reply)=>{
    try{Promise.resolve(fn(JSON.parse(raw))).catch(()=>{});}catch{}
    reply(0,0,'null');
  };
}
const rate=(value,name,max)=>{
  if(value===undefined)return 0;
  if(!Number.isInteger(value)||value<0||value>max)throw new TypeError(name+' must be 0..'+max);
  return value;
};
const natural=(value,name)=>{
  if(value===undefined)return 0;
  if(!Number.isInteger(value)||value<0||value>0xffffffff)throw new TypeError(name+' must be 0..4294967295');
  return value;
};
/** The statuses the engine reports in the `status` of a rejection. */
export const status=Object.freeze({INVALID:1,DENIED:2,MISMATCH:3,UNSUPPORTED:4,NOT_FOUND:10,PROTOCOL:16,EXPIRED:17,EXISTS:18,MISSING:19});
/** Load a caller-selected addon built from this package and the C engine. */
export function loadEngine(addonPath){
 const native=require(addonPath);
 async function request(handle,operation,input,options={}){
   const duration=timeout(options.timeout);
   // A call that reports progress hands each event to onProgress; the rate the
   // plugin may report at travels to it in the request.
   const progress=[];
   if(options.onProgress!==undefined){
     if(typeof options.onProgress!=='function')throw new TypeError('onProgress must be a function');
     if(operation==='call'){
       const rates=options.progress??{};
       progress.push(progressCallback(options.onProgress),rate(rates.eventsPerSecond,'eventsPerSecond',1<<20),rate(rates.bytesPerSecond,'bytesPerSecond',2**30));
     }
   }
   const cancel=native.newCancel();
   const abort=()=>native.cancel(cancel);options.signal?.addEventListener('abort',abort,{once:true});
   if(options.signal?.aborted)abort();
   try{return JSON.parse(await native.request(handle,operation,json(input),duration,cancel,...progress));}
   finally{options.signal?.removeEventListener('abort',abort);}
 }

 async function managerRequest(handle,operation,fields,options={},lease){
   const duration=timeout(options.timeout),cancel=native.newCancel();
   const abort=()=>native.cancel(cancel);options.signal?.addEventListener('abort',abort,{once:true});
   if(options.signal?.aborted)abort();
   const [a='',b='',c='']=fields;
   try{const raw=lease===undefined?native.managerRequest(handle,operation,a,b,c,duration,cancel):native.managerRequest(handle,operation,a,b,c,duration,cancel,lease);return await raw;}
   finally{options.signal?.removeEventListener('abort',abort);}
 }
 const text=(value,name)=>{if(typeof value!=='string'||value.length===0||value.includes('\0'))throw new TypeError(name+' must be a non-empty string without NUL');return value;};
 const capacity=value=>{if(!Number.isInteger(value)||value<1||value>4096)throw new TypeError('capacity must be 1..4096');return value;};
 /** Keyed, revisioned, leased resources. Values stay alive for their leases. */
 class Instances{
   #handle;#values=new Map();#next=1;#leases=0;#closed=false;#drained=false;#destroyed=false;#destroy;
   constructor(options){
     const {create,dispose,validate}=options;
     if(typeof create!=='function')throw new TypeError('create required');
     this.#handle=native.createInstances(capacity(options.capacity??64),managerCallback({
       validate:async([config],context)=>{try{await validate?.(JSON.parse(config),context);}catch{throw invalid('invalid configuration');}},
       create:async([key,config],context)=>{const value=await create({key,config:JSON.parse(config)},context);const id=this.#next++;this.#values.set(id,value);return id;},
       dispose:async([id])=>{const key=Number(id);const value=this.#values.get(key);this.#values.delete(key);await dispose?.(value);},
     }));
   }
   configure(key,revision,config,options){return managerRequest(this.#handle,'configure',[text(key,'key'),text(revision,'revision'),json(config)],options).then(()=>undefined);}
   async acquire(key){
     if(this.#closed)throw Object.assign(new Error('closed'),{status:5});
     const lease=await managerRequest(this.#handle,'acquire',[text(key,'key')],{});
     const {revision,id}=native.leaseInfo(lease);this.#leases++;let released=false;
     return {value:this.#values.get(id),revision,release:async options=>{
       if(released)return;released=true;
       try{await managerRequest(this.#handle,'release',[],options,lease);}finally{this.#leases--;await this.#maybeDestroy();}
     }};
   }
   remove(key){return managerRequest(this.#handle,'remove',[text(key,'key')]).then(()=>undefined);}
   /** Stops admission and waits for leases. A timeout leaves the manager closed
    * but undrained; release leases and call close again. */
   async close(options){
     this.#closed=true;
     if(this.#destroyed)return;
     await managerRequest(this.#handle,'close',[],options);
     this.#drained=true;
     await this.#maybeDestroy();
   }
   async #maybeDestroy(){
     if(!this.#drained||this.#leases>0||this.#destroy||this.#destroyed)return;
     this.#destroy=managerRequest(this.#handle,'destroy',[],{timeout:60_000}).then(()=>{this.#destroyed=true;},()=>{this.#destroy=undefined;});await this.#destroy;
   }
 }
 /** Scoped pull streams with bounded capacity and expiry. */
 class Streams{
   #handle;#values=new Map();#next=1;#closed=false;
   constructor(options){
     const {open}=options;if(typeof open!=='function')throw new TypeError('open required');
     const take=id=>{const value=this.#values.get(Number(id));if(!value)throw new Error('unknown stream');return value;};
     this.#handle=native.createStreams(capacity(options.capacity??64),timeout(options.maxAge??300_000),managerCallback({
       open:async([parameters],context)=>{const stream=await open(parameters===''?null:JSON.parse(parameters),context);const id=this.#next++;this.#values.set(id,stream);return id;},
       read:async([id,limit],context)=>JSON.stringify(await take(id).read(Number(limit),context)),
       close:async([id])=>{await take(id).close?.();},
       release:async([id])=>{this.#values.delete(Number(id));},
     }));
   }
   async open(scope,parameters,options){return JSON.parse(await managerRequest(this.#handle,'open',[text(scope,'scope'),JSON.stringify(parameters??null)],options));}
   async read(scope,id,sequence,limit,options){
     if(!Number.isSafeInteger(sequence)||sequence<1||!Number.isInteger(limit)||limit<1||limit>256)throw new TypeError('sequence must be >= 1 and limit 1..256');
     return JSON.parse(await managerRequest(this.#handle,'read',[text(scope,'scope'),text(id,'id'),sequence+' '+limit],options));
   }
   remove(scope,id){return managerRequest(this.#handle,'remove',[text(scope,'scope'),text(id,'id')]).then(()=>undefined);}
   async close(options){
     if(this.#closed)return;this.#closed=true;
     await managerRequest(this.#handle,'close',[],options);
     await managerRequest(this.#handle,'destroy',[],{timeout:60_000});
   }
 }
 const registryHandle=Symbol('registry'),hostHandle=Symbol('host');
 const end=(value,name)=>({name:text(value?.name,name+'.name'),version:text(value?.version,name+'.version'),operation:text(value?.operation,name+'.operation')});
 /** A guest registry (ext_registry_* in ext_pledge_host.h): a reverse call one guest makes is
  * served by a forward call to another guest, along an edge declared with route. An
  * undeclared edge is refused with reverse_undeclared, an unregistered target with
  * reverse_unavailable, and a call that would re-enter a host already on its call chain
  * with denied; the target's answer passes through unchanged. A Host is a source when it
  * is created with options.registry, and a target once register names a contract it
  * serves; it is unregistered when it is closed. Errors carry the engine's status. */
 class Registry{
   #handle=native.createRegistry();
   get [registryHandle](){return this.#handle;}
   register(contract,host){native.registryRegister(this.#handle,text(contract?.name,'contract.name'),text(contract?.version,'contract.version'),host[hostHandle]);}
   unregister(contract){native.registryUnregister(this.#handle,text(contract?.name,'contract.name'),text(contract?.version,'contract.version'));}
   route(from,to){const f=end(from,'from'),t=end(to,'to');native.registryRoute(this.#handle,f.name,f.version,f.operation,t.name,t.version,t.operation);}
 }
 class Host{
   #handle;#closed=false;
   constructor(options){
     if(options.observe!==undefined&&typeof options.observe!=='function')throw new TypeError('observe must be a function');
     const observe=options.observe===undefined?undefined:raw=>{try{Promise.resolve(options.observe(JSON.parse(raw))).catch(()=>{});}catch{}};
     // Services for the plugin's reverse calls: the engine admits a request (declared,
     // within bounds, before the plugin's deadline, below the in-flight bound) and
     // refuses it with a stable code; these two functions are the host's policy.
     // With options.registry the host is a source of that Registry: the registry serves
     // its reverse calls, so reverse.authorize is required and reverse.handle is not given.
     const reverse=options.reverse,registry=options.registry;
     let authorizeReverse,handleReverse,bounds=[0,0,0];
     if(registry!==undefined&&!(registry instanceof Registry))throw new TypeError('registry must be a Registry');
     if(registry!==undefined&&(typeof reverse?.authorize!=='function'||reverse.handle!==undefined))throw new TypeError('a registry source needs reverse.authorize and no reverse.handle');
     if(reverse!==undefined){
       if(typeof reverse.authorize!=='function'||(registry===undefined&&typeof reverse.handle!=='function'))throw new TypeError('reverse.authorize and reverse.handle are required');
       authorizeReverse=callback(reverse.authorize,true);handleReverse=registry===undefined?callback(reverse.handle,false):undefined;
       bounds=[reverse.timeout===undefined?0:timeout(reverse.timeout),natural(reverse.maxPayloadBytes,'maxPayloadBytes'),natural(reverse.maxInFlight,'maxInFlight')];
     }
     this.#handle=native.createHost(options.executable,json(options.descriptor),options.arguments??[],options.environment??[],callback(options.verify,true),callback(options.authorize,true),observe,authorizeReverse,handleReverse,bounds,registry?.[registryHandle]);
   }
   get [hostHandle](){if(this.#closed)throw new Error('host closed');return this.#handle;}
   static async open(options,callOptions){const h=new Host(options);try{await h.start(callOptions);return h;}catch(e){h.close();throw e;}}
   #invoke(op,input,options){if(this.#closed)return Promise.reject(new Error('host closed'));return request(this.#handle,op,input,options);}
   start(options){return this.#invoke('start',null,options);}
   invoke(envelope,options){return this.#invoke('invoke',envelope,options);}
   call(contract,operation,payload,options){return this.#invoke('call',{contract,operation,payload},options);}
   async drain(options){await this.#invoke('drain',null,options);this.close();}
   close(){if(!this.#closed){this.#closed=true;native.closeHost(this.#handle);this.#handle=null;}}
 }
 class Guest{
   #handle;#closed=false;
   constructor(options){this.#handle=native.createGuest(json(options.descriptor),timeout(options.maxCallDuration),callback(options.handle,false));}
   descriptor(){if(this.#closed)return Promise.reject(new Error('guest closed'));return request(this.#handle,'descriptor',null);}
   // A request the engine cannot even parse (for example an unusable ID) is
   // answered like every other malformed request: as a public invalid_request
   // response, matching the Go guest, not as a failed call.
   async invoke(envelope,options){
     if(this.#closed)throw new Error('guest closed');
     try{return await request(this.#handle,'guest.invoke',envelope,options);}
     catch(error){
       if(error?.status!==1)throw error;
       const id=typeof envelope?.id==='string'?envelope.id:'';
       return {apiVersion:'ext.io.pc/v1',id,error:{code:'invalid_request',message:'request does not match selected contract'}};
     }
   }
   close(){if(!this.#closed){this.#closed=true;native.closeHost(this.#handle);this.#handle=null;}}
 }
 // The package store of the C engine: install, upgrade, replace, remove and load reviewed
 // packages under a root, as pkg/ext-go/cengine/pledge/host/store does. A call settles with the
 // installed plugin.json as text, or rejects with the engine's status.
 const size=(value,name)=>{
   if(value===undefined)return 0;
   if(!Number.isSafeInteger(value)||value<0)throw new TypeError(name+' must be a non-negative integer');
   return value;
 };
 class PackageWriter{
   #handle;
   constructor(home){this.#handle=native.openWriter(json({object:'package_writer',root:text(home,'home')}));}
   close(){native.closeWriter(this.#handle);}
 }
 async function withPackageWriter(home,operation){
   if(typeof operation!=='function')throw new TypeError('writer callback required');
   const writer=new PackageWriter(home);
   try{return await operation();}finally{writer.close();}
 }
 class Peer{
   #handle;#closing;
   constructor(config){
     this.#handle=native.openPeer(json({...config,object:'peer'}));
   }
   async #request(operation,input={}){
     return JSON.parse(await native.peerRequest(this.#handle,operation,json(input)));
   }
   async start(input={}){await this.#request('start',input);}
   status(){return this.#request('status');}
   events(options={}){
     if(options&&typeof options==='object'&&!Array.isArray(options)){
       const keys=Object.keys(options);
       const okKeys=keys.every(k=>k==='timeout_ms'||k==='max');
       const t=options.timeout_ms??0,m=options.max??64;
       if(okKeys&&Number.isInteger(t)&&t>=0&&t<=0xffffffff&&Number.isInteger(m)&&m>=1&&m<=0xffffffff){
         return Promise.resolve(native.peerEvents(this.#handle,t,m)).then(raw=>JSON.parse(raw));
       }
     }
     return this.#request('events',options);
   }
   async answer(reply){await this.#request('answer',reply);}
   async stop(){await this.#request('stop');}
   async close(){
     this.#closing??=native.closePeer(this.#handle);
     await this.#closing;
   }
 }
 class PackageStore{
   withWriter(home,operation){
     if(typeof operation!=='function')return Promise.reject(new TypeError('writer callback required'));
     return withPackageWriter(home,()=>operation(this));
   }

   #handle;#closed=false;#maxArchiveBytes;
   constructor(root,limits={}){
     if(typeof root!=='string'||root==='')throw new TypeError('root required');
     this.#maxArchiveBytes=size(limits.maxArchiveBytes,'maxArchiveBytes');
     this.#handle=native.openStore(root,size(limits.maxArtifactBytes,'maxArtifactBytes'),natural(limits.maxTreeFiles,'maxTreeFiles'),size(limits.maxTreeBytes,'maxTreeBytes'),limits.manifestPath??'plugin.json');
   }
   #call(operation,argument,flags=0,fields,maxBytes){
     if(this.#closed)return Promise.reject(Object.assign(new Error('store closed'),{status:5}));
     if(typeof argument!=='string')return Promise.reject(new TypeError('a string is required'));
     if(maxBytes!==undefined)return native.storeRequest(this.#handle,operation,argument,flags,fields,maxBytes);
     if(fields!==undefined)return native.storeRequest(this.#handle,operation,argument,flags,fields);
     return native.storeRequest(this.#handle,operation,argument,flags);
   }
   install(source,options){return this.#call('install',source,options?.preserveExecutable?1:0);}
   upgrade(source,options){return this.#call('upgrade',source,options?.preserveExecutable?1:0);}
   replace(source,options){return this.#call('replace',source,options?.preserveExecutable?1:0);}
   // Installs or upgrades from the archive file `archive` (zip, tar.gz or plain tar), which must have the
   // SHA-256 `sha256` (see ext_pledge_store_install_archive in ext_pledge_host.h); resolves with the installed plugin.json.
   // `id`, when given, is the package the archive must hold. The store's maxArchiveBytes bounds the file.
   installArchive(archive,sha256,options){
     if(typeof sha256!=='string')return Promise.reject(new TypeError('sha256 must be a string'));
     const id=options?.id;
     if(id!==undefined&&typeof id!=='string')return Promise.reject(new TypeError('id must be a string'));
     // A URL is never a file to open, whatever the file system would make of it: download it first.
     if(typeof archive==='string'&&archive.includes('://'))return Promise.reject(invalid('archive must be a file path, not a URL'));
     return this.#call('installArchive',archive,options?.preserveExecutable?1:0,[sha256,id??null,null,null,null,null,null],this.#maxArchiveBytes);
   }
   // Downloads the archive at the HTTPS URL `url` under the shared rules (see download.mjs) into a private
   // temporary directory, installs it as installArchive does and removes the download.
   async installArchiveFrom(url,sha256,options={}){
     if(this.#closed)throw Object.assign(new Error('store closed'),{status:5});
     const directory=await mkdtemp(join(options.temporaryDirectory??tmpdir(),'ext-archive-'));
     try{
       const file=join(directory,'archive');
       await download(url,file,{...options,maxBytes:this.#maxArchiveBytes});
       return await this.installArchive(file,sha256,options);
     }finally{await rm(directory,{recursive:true,force:true});}
   }
   // The receipt an archive install left: {id, revision, artifact_sha256}. Rejects with NOT_FOUND when none.
   async receipt(id){return JSON.parse(await this.#call('receipt',id));}
   async remove(id){await this.#call('remove',id);}
   load(id){return this.#call('load',id);}
   async ids(){return JSON.parse(await this.#call('ids',''));}
   // Whole-root reports; each resolves with the engine's JSON parsed (see ext_pledge_store_list in ext_pledge_host.h).
   async list(){return JSON.parse(await this.#call('list',''));}
   async verify(){return JSON.parse(await this.#call('verify',''));}
   async listUnverified(){return JSON.parse(await this.#call('listUnverified',''));}
   // The entrypoint a reviewed package offers for a protocol on a platform (see ext_pledge_store_resolve_entrypoint in
   // ext_pledge_host.h); resolves with {name,artifact,path,digest}. `os` and `arch` are Go's GOOS and GOARCH names and
   // default to the platform the engine was built for.
   async resolveEntrypoint(request){
     const {id,contract,version,protocol,reviewedDigest,os,arch}=request??{};
     for(const [name,value] of Object.entries({id,contract,version,protocol,reviewedDigest}))
       if(typeof value!=='string')throw new TypeError(name+' must be a string');
     for(const [name,value] of Object.entries({os,arch}))
       if(value!==undefined&&typeof value!=='string')throw new TypeError(name+' must be a string');
     return JSON.parse(await this.#call('resolveEntrypoint','',0,[id,contract,version,protocol,reviewedDigest,os??null,arch??null]));
   }
   close(){if(!this.#closed){this.#closed=true;native.closeStore(this.#handle);this.#handle=null;}}
 }
 // A read-only view over several roots in priority order, highest first. An id is served from the first
 // root that holds it; a damaged winner fails closed instead of falling back to a lower copy.
 class LayeredPackageStore{
   #handle;#closed=false;
   constructor(roots,limits={}){
     if(!Array.isArray(roots)||roots.length===0||roots.some(root=>typeof root!=='string'||root===''))throw new TypeError('roots required');
     this.#handle=native.openLayered(roots,size(limits.maxArtifactBytes,'maxArtifactBytes'),natural(limits.maxTreeFiles,'maxTreeFiles'),size(limits.maxTreeBytes,'maxTreeBytes'),limits.manifestPath??'plugin.json');
   }
   #call(operation,argument){
     if(this.#closed)return Promise.reject(Object.assign(new Error('store closed'),{status:5}));
     if(typeof argument!=='string')return Promise.reject(new TypeError('a string is required'));
     return native.storeRequest(this.#handle,operation,argument,0);
   }
   load(id){return this.#call('load',id);}
   async list(){return JSON.parse(await this.#call('list',''));}
   async verify(){return JSON.parse(await this.#call('verify',''));}
   async listUnverified(){return JSON.parse(await this.#call('listUnverified',''));}
   close(){if(!this.#closed){this.#closed=true;native.closeStore(this.#handle);this.#handle=null;}}
 }
 // Loopback data endpoints. An outcome is a status and never text, because an
 // endpoint is a credential: a rejection carries status INVALID (malformed),
 // DENIED (the policy does not admit it) or EXPIRED, and nothing of the endpoint.
 const endpoint={
   check:value=>{native.service('endpoint.check',json(value));},
   validate:(value,policy)=>{native.service('endpoint.validate',json({endpoint:value,policy}));},
 };
 return {Host,Guest,Registry,Instances,Streams,Peer,PackageWriter,withPackageWriter,PackageStore,LayeredPackageStore,endpoint,service:(operation,input)=>JSON.parse(native.service(operation,json(input))),
   directoryDigest:async root=>JSON.parse(await native.integrity('digest',root,'null')),
   verifyArtifacts:async(manifest,root)=>{await native.integrity('verify',root,json(manifest));}};
}
