'use strict';
// Executes the actual packet script against a minimal DOM/WebAudio test double.
// This verifies UI state/transport logic, not browser decoding or sound quality.
const fs=require('fs'),path=require('path'),vm=require('vm'),assert=require('assert');
const root=path.resolve(process.argv[2]);
const html=fs.readFileSync(path.join(root,'index.html'),'utf8');
const packet=JSON.parse(html.match(/<script id="packet-data" type="application\/json">([\s\S]*?)<\/script>/)[1]);
class Element{
 constructor(id){this.id=id;this.value='';this.textContent='';this.hidden=false;this.disabled=false;this.listeners={};this.children=[];this.attrs={};this.dataset={};}
 addEventListener(k,f){this.listeners[k]=f;}append(...x){this.children.push(...x);}replaceChildren(){this.children=[];}setAttribute(k,v){this.attrs[k]=v;}click(){return this.listeners.click?.();}
 async fire(k,value){if(value!==undefined)this.value=value;return this.listeners[k]?.();}
}
const elements=new Map();const get=id=>{if(!elements.has(id))elements.set(id,new Element(id));return elements.get(id);};get('packet-data').textContent=JSON.stringify(packet);
const sourceButtons=['A','B','dry'].map(s=>{const e=new Element('source-'+s);e.dataset.source=s;return e;});
let contexts=[],blobResult,holdFetch=false,fetchWaiters=[],animationTick=null;
const fetchRequests=[];
class Context{
 constructor(){this.currentTime=0;this.sampleRate=48000;this.nodes=[];contexts.push(this);}
 async resume(){}createGain(){return {gain:{value:1,setValueAtTime(v){this.value=v;},linearRampToValueAtTime(v){this.value=v;},setTargetAtTime(v){this.value=v;},cancelScheduledValues(){}},connect(){},disconnect(){}};}
 createBufferSource(){const n={connect(){},disconnect(){},start(at,offset){this.started={at,offset};},stop(at){this.stopped=at;}};this.nodes.push(n);return n;}
 async decodeAudioData(array){const b=Buffer.from(array);let i=12;while(i+8<=b.length){const tag=b.toString('ascii',i,i+4),len=b.readUInt32LE(i+4);if(tag==='data')return {duration:len/8/48000};i+=8+len+len%2;}throw Error('missing data');}
}
const storage=new Map();const sandbox={document:{getElementById:get,querySelectorAll:()=>sourceButtons,createElement:tag=>new Element(tag),createTextNode:text=>text,activeElement:null},window:{AudioContext:Context,addEventListener(){}},localStorage:{getItem:k=>storage.get(k),setItem:(k,v)=>storage.set(k,v)},URL:{createObjectURL:blob=>{blobResult=blob;return 'blob:test';},revokeObjectURL(){}},Blob,fetch:async(name,options)=>{fetchRequests.push({name,cache:options?.cache});if(holdFetch)await new Promise(r=>fetchWaiters.push(r));const b=fs.readFileSync(path.join(root,name));return {ok:true,arrayBuffer:async()=>b.buffer.slice(b.byteOffset,b.byteOffset+b.byteLength)};},setTimeout:()=>0,requestAnimationFrame:f=>{animationTick=f;return 0;},Date,Math,JSON,Error,console};
const scriptPath=process.argv[3]?path.resolve(process.argv[3]):path.join(root,'packet.js');
vm.runInNewContext(fs.readFileSync(scriptPath,'utf8'),sandbox,{filename:'packet.js'});
let count=0;function check(fn){fn();count++;}
(async()=>{
 check(()=>assert.equal(get('trial').children.length,4));
 check(()=>assert.equal(get('revealed').hidden,true));
 check(()=>assert(!get('trialTitle').textContent.includes('undefined')));
 await get('play').click();const ctx=contexts[0];check(()=>assert.equal(get('play').textContent,'Pause'));
 check(()=>assert(fetchRequests.length===5&&fetchRequests.every(r=>r.cache==='no-store'),'all audio fetches must bypass the browser HTTP cache'));
 check(()=>assert.equal(ctx.nodes.length,1));ctx.currentTime=3.006;await sourceButtons[1].click();
 check(()=>assert(Math.abs(ctx.nodes.at(-1).started.offset-3)<1e-8,'A/B source position preserved'));
 check(()=>assert.equal(sourceButtons[1].attrs['aria-pressed'],'true'));
 await get('gain').fire('input','6');await get('gain').fire('change');check(()=>assert.equal(get('gainValue').textContent,'6.0 dB'));
 await get('seek').fire('input','7');await get('seek').fire('change');check(()=>assert.equal(ctx.nodes.at(-1).started.offset,7));
 sandbox.document.activeElement=get('seek');ctx.currentTime+=3;animationTick();check(()=>assert(Math.abs(Number(get('seek').value)-9.994)<1e-8,'focused seek follows playback'));
 await get('seek').fire('input','7');await get('seek').fire('change');
 await get('alignment').fire('change','raw');check(()=>assert.equal(ctx.nodes.at(-1).started.offset,7));
 await sourceButtons[2].click();check(()=>assert.equal(ctx.nodes.at(-1).started.offset,7));
 await get('play').click();check(()=>assert.equal(get('play').textContent,'Play'));
 // A paused source/view/restart must describe its current transport state.
 check(()=>assert.match(get('status').textContent,/^Paused dry reference · raw/));
 const pausedNodes=ctx.nodes.length;await sourceButtons[0].click();
 check(()=>assert.match(get('status').textContent,/^Paused A · raw/));
 await get('alignment').fire('change','aligned');
 check(()=>assert.match(get('status').textContent,/^Paused A · PDC-aligned/));
 await get('restart').click();animationTick();
 check(()=>assert.match(get('status').textContent,/^Paused A · PDC-aligned/));
 check(()=>assert.equal(Number(get('seek').value),0));
 check(()=>assert.equal(ctx.nodes.length,pausedNodes,'paused transport changes must not start audio'));
 await get('preference').fire('input','A');await get('notes').fire('input','TEST ONLY: transport contract, not a listening verdict');await get('save').click();await get('reveal').click();
 check(()=>assert.equal(get('revealed').hidden,false));check(()=>assert.equal(get('reveal').disabled,true));
 await get('preference').fire('input','B');await get('export').click();let exported=JSON.parse(await blobResult.text());const first=exported.listener_entries[packet.trials[0].id];
 check(()=>assert.equal(first.pre_reveal_snapshot.preference,'A'));check(()=>assert.equal(first.preference,'B'));check(()=>assert.equal(first.edited_after_reveal,true));
 check(()=>assert.equal(exported.identities.length,4));
 await get('trial').fire('change','1');check(()=>assert.equal(get('revealed').hidden,true));check(()=>assert.equal(get('reveal').disabled,false));
 // Cancel while five asynchronous loads are outstanding: no duplicate or late playback.
 holdFetch=true;const before=ctx.nodes.length,pending=get('play').click();await new Promise(r=>setImmediate(r));await get('play').click();holdFetch=false;fetchWaiters.forEach(f=>f());await pending;
 check(()=>assert.equal(ctx.nodes.length,before));check(()=>assert.equal(get('play').textContent,'Play'));
 await get('play').click();check(()=>assert.equal(ctx.nodes.length,before+1));await get('play').click();
 await get('trial').fire('change','0');check(()=>assert.equal(get('revealed').hidden,false));check(()=>assert.equal(get('preference').value,'B'));
 // Source at raw tail must not restart dry from zero.
 await get('play').click();await get('alignment').fire('change','raw');await get('seek').fire('input',String(packet.trials[0].frames/48000+.2));const beforeDry=ctx.nodes.length;await sourceButtons[2].click();
 check(()=>assert.equal(ctx.nodes.length,beforeDry));check(()=>assert.equal(get('play').textContent,'Play'));
 check(()=>assert.match(get('status').textContent,/^End of dry reference · raw/));
 console.log(JSON.stringify({passed:true,checks:count,scope:'actual packet JavaScript with test-double DOM/WebAudio; browser/audio output unverified',packet_id:packet.packet_id},null,2));
})().catch(e=>{console.error(e);process.exitCode=1;});
