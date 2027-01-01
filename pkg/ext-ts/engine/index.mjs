import {createRequire} from 'node:module';
import {mkdtemp,rm} from 'node:fs/promises';
import {tmpdir} from 'node:os';
import {join} from 'node:path';
import {download} from './download.mjs';
import {Source} from './source.mjs';
export {download,MAX_REDIRECTS,DEFAULT_MAX_BYTES} from './download.mjs';
const require=createRequire(import.meta.url);
const json=value=>JSON.stringify(value??null);
const timeout=value=>{value??=30_000;if(!Number.isInteger(value)||value<1||value>0xffffffff)throw new TypeError('timeout must be 1..4294967295 milliseconds');return value;};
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
export const status=Object.freeze({INVALID:1,DENIED:2,MISMATCH:3,UNSUPPORTED:4,CLOSED:5,TIMEOUT:6,IO:7,NOT_FOUND:10,CANCELED:12,PROTOCOL:16,EXPIRED:17,EXISTS:18,MISSING:19});
/** Load a caller-selected addon built from this package and the C engine. */
export function loadEngine(addonPath){
 const native=require(addonPath);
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
 const engineError=(code,status)=>Object.assign(new Error(code),{status,code});
 const {CLOSED,CANCELED}=status;
 /** An object of the engine's described interface (ext_pledge_open), driven from Node's own
  * loop. An operation that may wait is submitted and settles when its result is taken; the
  * object's events are handed to onEvent as they are queued; both are taken when the object's
  * notify descriptor is readable, so no thread of Node's waits on the engine. */
 class EngineObject{
   #box;#pending=new Map();#onEvent;#onReady;#watched;#timer;#closed=false;
   constructor(config,onEvent){
     this.#box=native.open(json(config));this.#onEvent=onEvent;
     this.#onReady=()=>this.#pump();
     try{this.#watched=native.watch(this.#box,this.#onReady);}
     catch(error){this.#onReady=undefined;native.close(this.#box);throw error;}
   }
   get handle(){return native.handleOf(this.#box);}
   /** An operation that does not wait, run now: its result, or a throw with status and code. */
   call(operation,input={}){return JSON.parse(native.call(this.#box,operation,json(input)));}
   /** An operation run on the engine's pool: settles with its result, or rejects with status and
    * code; an aborted signal cancels it and it rejects as canceled. */
   submit(operation,input,signal){
     if(this.#closed)return Promise.reject(engineError('closed',CLOSED));
     let id;
     try{({id}=this.call('submit',{op:operation,input}));}catch(error){return Promise.reject(error);}
     return new Promise((resolve,reject)=>{
       const abort=()=>{try{this.call('cancel',{id});}catch{}};
       this.#pending.set(id,{resolve,reject,signal,abort});
       if(this.#pending.size===1)this.#hold(true);
       signal?.addEventListener('abort',abort,{once:true});
       if(signal?.aborted)abort();
     });
   }
   // While a call waits the watch holds the loop open, as the call's own work would.
   #hold(on){
     if(this.#watched){native.ref(this.#box,on);return;}
     if(on)this.#timer??=setInterval(()=>this.#pump(),5);
     else{clearInterval(this.#timer);this.#timer=undefined;}
   }
   // Results first, then every event queued so far, then the results settle: a call's events
   // are queued before its result, so each reaches onEvent before its call settles.
   #pump(){
     if(this.#closed)return;
     const results=[];
     try{for(let batch;(batch=this.call('results',{timeout_ms:0,max:64})).length;){results.push(...batch);if(batch.length<64)break;}}catch{}
     if(this.#onEvent){
       try{for(let batch;(batch=this.call('events',{timeout_ms:0,max:64})).length;){for(const event of batch){try{this.#onEvent(event);}catch{}}if(batch.length<64)break;}}catch{}
     }
     for(const result of results)this.#settle(result);
   }
   #settle(result){
     const call=this.#pending.get(result.id);if(!call)return;
     this.#pending.delete(result.id);
     if(this.#pending.size===0)this.#hold(false);
     call.signal?.removeEventListener('abort',call.abort);
     if(call.signal?.aborted)call.reject(engineError('canceled',CANCELED));
     else if(result.status)call.reject(engineError(result.code,result.status));
     else call.resolve(result.result);
   }
   /** Closes the object: its calls are canceled and reject as closed. */
   close(){
     if(this.#closed)return;
     this.#closed=true;this.#onReady=undefined;this.#hold(false);native.close(this.#box);
     for(const call of this.#pending.values()){call.signal?.removeEventListener('abort',call.abort);call.reject(engineError('closed',CLOSED));}
     this.#pending.clear();
   }
 }
 const registryObject=Symbol('registry'),hostObject=Symbol('host');
 const end=(value,name)=>({name:text(value?.name,name+'.name'),version:text(value?.version,name+'.version'),operation:text(value?.operation,name+'.operation')});
 /** A guest registry (ext_registry_* in ext_pledge_host.h): a reverse call one guest makes is
  * served by a forward call to another guest, along an edge declared with route. An
  * undeclared edge is refused with reverse_undeclared, an unregistered target with
  * reverse_unavailable, and a call that would re-enter a host already on its call chain
  * with denied; the target's answer passes through unchanged. A Host is a source when it
  * is created with options.registry, and a target once register names a contract it
  * serves; it is unregistered when it is closed. Errors carry the engine's status. */
 class Registry{
   #object=new EngineObject({object:'registry'});#targets=new Map();
   get [registryObject](){return this.#object;}
   register(contract,host){
     const name=text(contract?.name,'contract.name'),version=text(contract?.version,'contract.version');
     if(!(host instanceof Host))throw new TypeError('host must be a Host');
     const target=host[hostObject];
     this.#object.call('register',{name,version,target:target.handle});
     this.#targets.set(name+'\0'+version,host);
     target.registered(this,name,version);
   }
   unregister(contract){
     const name=text(contract?.name,'contract.name'),version=text(contract?.version,'contract.version');
     this.#object.call('unregister',{name,version});
     this.#targets.delete(name+'\0'+version);
   }
   route(from,to){const f=end(from,'from'),t=end(to,'to');this.#object.call('route',{name:f.name,version:f.version,operation:f.operation,target_name:t.name,target_version:t.version,target_operation:t.operation});}
 }
 const starting=Symbol('start');
 const guestError=error=>Object.assign(new Error(error.message),{code:error.code,...(error.retryAfterMilliseconds?{retryAfterMilliseconds:error.retryAfterMilliseconds}:{})});
 /** One event stream of a guest, on the engine's stream object: the engine keeps the position,
  * checks that no item is missing and waits for the guest's signals. One read runs at a time. */
 class EventStream{
   #object;#detached;
   constructor(config,detached){this.#object=new EngineObject(config);this.#detached=detached;}
   async [starting](signal){const {error}=await this.#object.submit('start',{},signal);if(error)throw guestError(error);}
   /** The items after the last ones read, at most limit, once there are any or the stream has ended:
    * {items:[{seq,value}],state,error?}. After timeout milliseconds (absent: as long as it takes)
    * there are none and state is running. After a failure the same read gets the same items. */
   async read({timeout:most,limit=256,signal}={}){
     const until=most===undefined?Infinity:Date.now()+natural(most,'timeout');
     while(true){
       const batch=await this.#object.submit('read',{timeout_ms:Math.min(30_000,Math.max(0,until-Date.now())),limit},signal);
       if(batch.items.length||batch.state!=='running'||Date.now()>=until)return batch;
     }
   }
   /** Every item up to seq is stored, so the guest may forget them; it is told with the next read. */
   ack(seq){this.#object.call('ack',{seq});}
   /** Every item to the end, each acknowledged when the next is asked for. A failed stream throws
    * an Error with the code of its work after the last item. */
   async *[Symbol.asyncIterator](){
     while(true){
       const {items,state,error}=await this.read();
       for(const item of items){yield item;this.ack(item.seq);}
       if(state==='failed')throw guestError(error);
       if(state!=='running')return;
     }
   }
   /** Gives the work one input. capacity: the guest's queue is full; sequence: the work has ended.
    * After any other failure, sending the same value again has no second effect. */
   async send(value,options){await this.#object.submit('send',{value:value??null},options?.signal);}
   /** Asks the work to end; what it still produces is read as before. */
   async stop(){await this.#object.submit('stop',{});}
   /** What to keep to read the stream on later. A host that stores items keeps the number of the
    * last one it stored as after, not the last one read. */
   position(){const {id,lifetime,after,input}=this.#object.call('position');return {id,lifetime,after,input};}
   /** Has the guest forget the stream, stopping its work, and releases it here. */
   async close(){try{await this.#object.submit('close',{});}finally{this.detach();}}
   /** Releases the stream here and leaves it in the guest. Its calls reject as closed. */
   detach(){this.#object.close();this.#detached();}
 }
 // Answers to events the host asks: a policy allows unless it returns false or fails; a reverse
 // handler answers {payload} or {error}, and one that fails is the engine's own failure.
 const SERVICE_FAILED={code:'operation_failed',message:'host service failed'};
 class Host{
   #object;#policy;#calls=new Map();#next=0;#eventTimeout=30_000;#registrations=[];#streams=new Set();#source;#closed=false;
   constructor(options){
     if(typeof options?.verify!=='function'||typeof options.authorize!=='function')throw new TypeError('verify and authorize are required');
     if(options.observe!==undefined&&typeof options.observe!=='function')throw new TypeError('observe must be a function');
     // Services for the plugin's reverse calls: the engine admits a request (declared,
     // within bounds, before the plugin's deadline, below the in-flight bound) and
     // refuses it with a stable code; these two functions are the host's policy.
     // With options.registry the host is a source of that Registry: the registry serves
     // its reverse calls, so reverse.authorize is required and reverse.handle is not given.
     const reverse=options.reverse,registry=options.registry;
     if(registry!==undefined&&!(registry instanceof Registry))throw new TypeError('registry must be a Registry');
     if(registry!==undefined&&(typeof reverse?.authorize!=='function'||reverse.handle!==undefined))throw new TypeError('a registry source needs reverse.authorize and no reverse.handle');
     // A source guest runs here: its backend is events this process answers (source.mjs). The engine then
     // leaves a call its own time, however long, and the policies keep to the event timeout themselves.
     if(options.source!==undefined){
       if(options.executable!==undefined||options.arguments!==undefined||options.environment!==undefined)throw new TypeError('a source guest has no executable, arguments or environment');
       this.#source=new Source(options.source);
     }
     const config={object:'host',descriptor:options.descriptor,
       ...(this.#source?{event_timeout_ms:0xffffffff}:{}),
       backend:this.#source?{kind:'events'}:{kind:'process',executable:options.executable,arguments:options.arguments??[],environment:options.environment??[]},
       verify:'event',authorize:'event',observe:options.observe!==undefined};
     if(reverse!==undefined){
       if(typeof reverse.authorize!=='function'||(registry===undefined&&typeof reverse.handle!=='function'))throw new TypeError('reverse.authorize and reverse.handle are required');
       config.services={timeout_ms:reverse.timeout===undefined?0:timeout(reverse.timeout),max_payload_bytes:natural(reverse.maxPayloadBytes,'maxPayloadBytes'),max_in_flight:natural(reverse.maxInFlight,'maxInFlight')};
     }
     if(registry!==undefined)config.registry=registry[registryObject].handle;
     this.#policy={verify:options.verify,authorize:options.authorize,observe:options.observe,reverseAuthorize:reverse?.authorize,reverse:registry===undefined?reverse?.handle:undefined,reverseTimeout:reverse?.timeout};
     this.#object=new EngineObject(config,event=>this.#event(event));
   }
   // What a Registry needs of a host it registers: its handle, and to be told so close leaves it.
   get [hostObject](){
     if(this.#closed)throw engineError('closed',CLOSED);
     return {handle:this.#object.handle,registered:(registry,name,version)=>this.#registrations.push({registry,name,version})};
   }
   static async open(options,callOptions){const h=new Host(options);try{await h.start(callOptions);return h;}catch(e){h.close();throw e;}}
   // Each call is tagged, so the events it causes (its policy questions and progress) are known as its.
   #invoke(operation,input,options={}){
     if(this.#closed)return Promise.reject(engineError('closed',CLOSED));
     let duration,onProgress=options.onProgress,rates;
     try{
       duration=timeout(options.timeout);
       if(onProgress!==undefined&&typeof onProgress!=='function')throw new TypeError('onProgress must be a function');
       if(onProgress!==undefined&&operation==='call'){
         const r=options.progress??{};
         rates={events_per_second:rate(r.eventsPerSecond,'eventsPerSecond',1<<20),bytes_per_second:rate(r.bytesPerSecond,'bytesPerSecond',2**30)};
       }
     }catch(error){return Promise.reject(error);}
     const tag='c'+(++this.#next);
     this.#calls.set(tag,{deadline:Date.now()+duration,onProgress:rates?onProgress:undefined});
     return this.#object.submit(operation,{...input,timeout_ms:duration,tag,...(rates?{progress:rates}:{})},options.signal)
       .finally(()=>this.#calls.delete(tag));
   }
   #event(event){
     if(this.#source?.event(event,this.#object))return;
     switch(event.kind){
       case 'verify':return this.#ask(event,this.#policy.verify,true);
       case 'authorize':return this.#ask(event,this.#policy.authorize,true);
       case 'reverse_authorize':return this.#ask(event,this.#policy.reverseAuthorize,true);
       case 'reverse':return this.#ask(event,this.#policy.reverse,false);
       case 'progress':return quietly(this.#calls.get(event.tag)?.onProgress,event.data);
       case 'observe':return quietly(this.#policy.observe,event.data);
     }
   }
   // The time an answer has: the event's own bound, and no more than its call has left.
   #remaining(event){
     let left=this.#eventTimeout;
     if(event.kind.startsWith('reverse')&&this.#policy.reverseTimeout!==undefined)left=Math.min(left,this.#policy.reverseTimeout);
     const call=this.#calls.get(event.tag);
     if(call)left=Math.min(left,Math.max(1,call.deadline-Date.now()));
     return left;
   }
   #ask(event,fn,policy){
     const remaining=this.#remaining(event),controller=new AbortController();
     const timer=setTimeout(()=>{
       controller.abort();
       // A source guest's engine waits for a policy as long as the call has, so its time ends here.
       if(policy&&this.#source&&!this.#closed)try{this.#object.call('answer',{ticket:event.ticket,allow:false});}catch{}
     },remaining);timer.unref();
     Promise.resolve().then(()=>fn(event.data,{signal:controller.signal,timeout:remaining})).then(
       value=>policy?{ticket:event.ticket,allow:value!==false}
         :value?.error!==undefined?{ticket:event.ticket,error:value.error}:{ticket:event.ticket,payload:value?.payload??null},
       ()=>policy?{ticket:event.ticket,allow:false}:{ticket:event.ticket,error:SERVICE_FAILED},
     ).then(reply=>{if(!this.#closed&&!controller.signal.aborted){try{this.#object.call('answer',reply);}catch{}}}).finally(()=>clearTimeout(timer));
   }
   async start(options){
     try{return await this.#invoke('start',{},options);}
     catch(error){
       // The engine knows a source guest that did not start as a backend that failed; this is why.
       const refusal=this.#source?.refusal;
       throw refusal?Object.assign(new Error(refusal.message,{cause:refusal.cause}),{code:refusal.code,status:status[refusal.code.toUpperCase()]}):error;
     }
   }
   invoke(envelope,options){return this.#invoke('invoke',{request:envelope},options);}
   call(contract,operation,payload,options){return this.#invoke('call',{call:{contract,operation,payload}},options);}
   /** Starts an event stream of the guest (ext.stream/v2); parameters is what the guest opens it with.
    * A guest that refuses rejects with an Error that has its code and message.
    * The engine takes the guest's signals itself, so this needs no options.reverse. */
   openStream(parameters,options){return this.#stream({parameters:parameters??null},options);}
   /** Reads a stream on, on this session or a new one, from its position(). When it did not survive,
    * the first read rejects as not_found. */
   resumeStream({id,after=0,input=0},options){return this.#stream({id:text(id,'id'),after,input},options);}
   async #stream(config,options={}){
     if(this.#closed)throw engineError('closed',CLOSED);
     const stream=new EventStream({...config,object:'stream',host:this.#object.handle,call_timeout_ms:timeout(options.callTimeout),poll_ms:timeout(options.poll??5_000)},()=>this.#streams.delete(stream));
     this.#streams.add(stream);
     try{await stream[starting](options.signal);return stream;}catch(error){stream.detach();throw error;}
   }
   async drain(options){await this.#invoke('drain',{},options);this.close();}
   /** Closes the host: it leaves every registry it serves in first, and its calls reject as closed. */
   close(){
     if(this.#closed)return;
     this.#closed=true;
     for(const stream of [...this.#streams])stream.detach();
     for(const {registry,name,version} of this.#registrations.splice(0)){try{registry.unregister({name,version});}catch{}}
     this.#source?.close();
     this.#object.close();
   }
 }
 // Progress and observations are handed over as they come; a function that throws or rejects
 // does not fail anything.
 function quietly(fn,value){if(typeof fn!=='function')return;try{Promise.resolve(fn(value)).catch(()=>{});}catch{}}
 // What a guest answers when its handler fails: the engine's own failure, so nothing private leaks.
 const PLUGIN_FAILED={code:'operation_failed',message:'plugin operation failed'};
 /** A plugin served from JS: the engine validates each request and frames each response (the
  * guest object of the described interface), and each request reaches options.handle on the JS
  * thread as the guest's event, answered with {payload} or {error}. */
 class Guest{
   #object;#handle;#maxCall;#calls=new Map();#next=0;#closed=false;
   constructor(options){
     if(typeof options?.handle!=='function')throw new TypeError('callback required');
     this.#handle=options.handle;this.#maxCall=timeout(options.maxCallDuration);
     this.#object=new EngineObject({object:'guest',descriptor:options.descriptor,max_call_ms:this.#maxCall},event=>this.#event(event));
   }
   async descriptor(){
     if(this.#closed)throw new Error('guest closed');
     return this.#object.call('descriptor');
   }
   // A request the engine cannot even parse (for example an unusable ID) is
   // answered like every other malformed request: as a public invalid_request
   // response, matching the Go guest, not as a failed call.
   async invoke(envelope,options={}){
     if(this.#closed)throw new Error('guest closed');
     const duration=timeout(options.timeout),tag='g'+(++this.#next);
     this.#calls.set(tag,Date.now()+Math.min(duration,this.#maxCall));
     try{return await this.#object.submit('invoke',{request:envelope??null,timeout_ms:duration,tag},options.signal);}
     catch(error){
       if(error?.status!==status.INVALID)throw error;
       const id=typeof envelope?.id==='string'?envelope.id:'';
       return {apiVersion:'ext.io.pc/v1',id,error:{code:'invalid_request',message:'request does not match selected contract'}};
     }
     finally{this.#calls.delete(tag);}
   }
   #event(event){
     if(event.kind!=='request'||!event.ticket)return;
     const deadline=this.#calls.get(event.tag)??Date.now()+this.#maxCall;
     const remaining=Math.max(1,deadline-Date.now()),controller=new AbortController();
     const timer=setTimeout(()=>controller.abort(),remaining);timer.unref();
     Promise.resolve().then(()=>this.#handle(event.data,{signal:controller.signal,timeout:remaining})).then(
       value=>value?.error!==undefined?{ticket:event.ticket,error:value.error}:{ticket:event.ticket,payload:value?.payload??null},
       ()=>({ticket:event.ticket,error:PLUGIN_FAILED}),
     ).then(reply=>{if(!this.#closed&&!controller.signal.aborted){try{this.#object.call('answer',reply);}catch{}}}).finally(()=>clearTimeout(timer));
   }
   close(){if(!this.#closed){this.#closed=true;this.#object.close();}}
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
