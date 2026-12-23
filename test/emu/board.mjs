// RP2040 emulator board: rp2040js plus what it lacks for us, i.e. a PIO that runs
// in simulated time, flash writes through the boot ROM, watchdog resets that
// keep flash and scratch registers, and a simulated heat pump on GP4/GP5.
import fs from 'fs';
import { SimulationClock } from './node_modules/rp2040js/dist/esm/clock/simulation-clock.js';
import { RP2040, ConsoleLogger, LogLevel } from './node_modules/rp2040js/dist/esm/index.js';

const here = p => new URL(p, import.meta.url);
const bootrom = new Uint32Array(fs.readFileSync(here('./bootrom.ts'), 'utf8').split('[')[1].split(']')[0]
  .split(',').map(s => s.trim()).filter(Boolean).map(Number));
const image = env => fs.readFileSync(here(`../../.pio/build/${env}/firmware.bin`));

const parity = b => { let p=0; for(;b;b>>=1) p^=b&1; return p; };
// Simulated indoor unit: listens on GP5 at 2400 8E1, answers on GP4.
class Unit {
  constructor(mcu, clock, log, opts={}) { Object.assign(this,{mcu,clock,log,mode:'good',room:19.5,setpoint:10,power:1,rx:[],sets:[],reqs:0,connects:0,bad:0,baud:2400},opts);
    this.bit=1e9/this.baud; this.line=1; this.sampling=false; this.txBusy=0;
    mcu.gpio[4].setInputValue(true);
    mcu.gpio[5].addListener((s)=>{ const v = s===0?0:1; if(v===this.line) return; this.line=v; if(v===0 && !this.sampling) this.startByte(); }); }
  at(ns, fn){ const a=this.clock.createAlarm(fn); a.schedule(ns); }
  startByte(){ this.sampling=true; let bits=[],i=0; const step=()=>{ bits.push(this.line); if(++i<11) this.at(this.bit,step); else { this.sampling=false;
      let b=0; for(let k=0;k<8;k++) b|=bits[1+k]<<k; const ok = bits[0]===0 && bits[10]===1 && bits[9]===parity(b);
      if(!ok) this.bad++; else this.onByte(b); } }; this.at(this.bit/2,step); }
  onByte(b){ this.rx.push(b); while(this.rx.length && this.rx[0]!==0xfc) this.rx.shift();
    if(this.rx.length>=5){ const n=5+this.rx[4]+1; if(this.rx.length>=n){ const f=this.rx.splice(0,n); let s=0; for(let i=0;i<n-1;i++) s+=f[i]; if(((0xfc-s)&0xff)===f[n-1]) this.onFrame(f); else this.bad++; } } }
  onFrame(f){ if(this.mode==='silent') return; let t=f[1],d;
    if(t===0x5a){ this.connects++; this.log('unit: CONNECT received'); d=[0]; this.reply(0x7a,d); return; }
    if(t===0x42){ this.reqs++; d=new Array(16).fill(0); d[0]=f[5];
      if(f[5]===2){ d[3]=this.power; d[4]=1; d[11]=this.setpoint*2+128; d[6]=0; d[7]=7; d[10]=0x0c; }
      if(f[5]===3){ d[6]=this.room*2+128; d[3]=9; }
      this.reply(0x62,d); return; }
    if(t===0x41){ this.sets.push(f); this.log('unit: SET '+f.map(x=>x.toString(16)).join(' ')); if(f[6]&4) this.setpoint=(f[19]-128)/2; if(f[6]&1) this.power=f[8]; this.reply(0x61,new Array(16).fill(0)); } }
  reply(t,d){ const f=[0xfc,t,1,0x30,d.length,...d]; f.push((0xfc-f.reduce((a,b)=>a+b,0))&0xff);
    if(this.mode==='garbled') for(let i=0;i<f.length;i++) if(Math.random()<.3) f[i]=(Math.random()*256)|0;
    this.at(20e6,()=>this.send(f)); }
  send(f){ const bits=[]; for(const b of f){ bits.push(0); for(let k=0;k<8;k++) bits.push((b>>k)&1); bits.push(parity(b),1); } let i=0;
    const step=()=>{ if(i<bits.length){ this.mcu.gpio[4].setInputValue(!!bits[i++]); this.at(this.bit,step);} }; step(); }
}

// rp2040js steps its PIO from setTimeout, i.e. not in simulated time. Drive it from the
// clock instead, one PIO step per 8 ns, fast-forwarding `jmp y--/x--` self-loops.
function attachPio(mcu){ for(const p of mcu.pio) p.run=()=>{}; }
function pioIdleSteps(p){ // how many steps can be skipped with no visible effect (Infinity = fully blocked)
  let m=Infinity;
  for(const s of p.machines){ if(!s.enabled) continue;
    if(s.waiting){ if(s.waitType===1){ if(p.rp2040.gpio[s.waitIndex].inputValue===s.waitPolarity) return 0; } continue; }
    if(s.cycles!==undefined && s.skipBase===undefined) s.skipBase=0;
    const ins=p.instructions[s.pc], op=ins>>>13, cond=(ins>>5)&7, dst=ins&31, ds=(ins>>8)&31;
    if(op===0 && dst===s.pc && ds===0 && (cond===4||cond===2)){ const v=cond===4?s.y:s.x; if(v>1){ m=Math.min(m,v-1); continue; } }
    return 0; }
  return m; }
function pioAdvance(p,n){ if(p.stopped) return; while(n>0){ let k=pioIdleSteps(p); if(k>0){ k=Math.min(k,n); if(k!==Infinity) for(const s of p.machines){ if(!s.enabled||s.waiting) continue; const cond=(p.instructions[s.pc]>>5)&7; if(cond===4) s.y-=k; else s.x-=k; } n-=k; } else { p.step(); n--; } } }

const rom16 = a => (bootrom[a >> 2] >>> ((a & 2) * 8)) & 0xffff;
function romFunc(a, b) {
  for (let t = rom16(0x14); rom16(t); t += 4) if (rom16(t) === (a.charCodeAt(0) | b.charCodeAt(0) << 8)) return rom16(t + 2) & ~1;
  throw new Error('no rom function ' + a + b);
}
const FLASH = { [romFunc('I', 'F')]: 'nop', [romFunc('E', 'X')]: 'nop', [romFunc('F', 'C')]: 'nop',
  [romFunc('R', 'E')]: 'erase', [romFunc('R', 'P')]: 'program' };

export class Board {
  constructor(env, { log = () => {}, unit = {} } = {}) {
    this.flash = new Uint8Array(2 << 20).fill(0xff);
    this.flash.set(image(env));
    this.scratch = new Uint32Array(8);
    this.reason = 0; this.t0 = 0; this.resets = 0; this.lines = []; this.log = log;
    this.unitOpts = unit; this.flashWrites = 0; this.cutPowerAfterWrites = Infinity;
    this.start();
  }
  get now() { return this.t0 + this.clock.nanos / 1e9; }
  start() {
    this.clock = new SimulationClock();
    const mcu = this.mcu = new RP2040(this.clock);
    mcu.logger = new ConsoleLogger(LogLevel.Error); mcu.logger.error = () => {};
    mcu.loadBootrom(bootrom);
    mcu.flash.set(this.flash);
    if (this.pending) mcu.flash.set(this.pending, 0x400000);
    mcu.watchdog = mcu.peripherals[0x40058];
    mcu.watchdog.scratchData.set(this.scratch);
    mcu.watchdog.reason = this.reason;
    mcu.watchdog.onWatchdogTrigger = () => { this.resetNow = true; mcu.watchdog.alarm.enable = false; };
    mcu.onBreak = () => { this.broken = true; };  // hard fault handler: spins until the watchdog bites
    let l = '';
    mcu.uart[0].onByte = b => { const c = String.fromCharCode(b);
      if (c === '\n') { this.lines.push(l.trim()); this.log(`${this.now.toFixed(1).padStart(8)}  ${l.trim()}`); l = ''; } else l += c; };
    const old = this.unit;
    this.unit = new Unit(mcu, this.clock, () => {}, { ...this.unitOpts, ...(old ? { mode: old.mode, room: old.room, setpoint: old.setpoint, sets: old.sets } : {}) });
    attachPio(mcu);
    mcu.core.PC = 0x10000000;
  }
  reset(powerCut) {
    this.flash = this.mcu.flash.slice(0, 2 << 20);
    this.scratch = powerCut ? new Uint32Array(8) : this.mcu.watchdog.scratchData.slice();
    this.reason = powerCut ? 0 : this.mcu.watchdog.reason;
    this.t0 = this.now; this.resets++; this.resetNow = false; this.broken = false;
    this.start();
  }
  upload(env, { corrupt = false, truncate = false } = {}) {
    const img = Buffer.from(image(env)), h = Buffer.alloc(16);
    h.writeUInt32LE(0x55504c44, 0); h.writeUInt32LE(img.length, 4); h.writeUInt32LE(truncate ? img.length >> 1 : img.length, 8);
    this.pending = Buffer.concat([h, img]);
    this.mcu.flash.set(this.pending, 0x400000);
    this.key('u');
  }
  key(c) { this.mcu.uart[0].feedByte(c.charCodeAt(0)); }
  flashCall(kind, core) {
    const r = core.registers, off = r[0] >>> 0;
    if (kind !== 'nop') {
      if (++this.flashWrites > this.cutPowerAfterWrites) { this.cutPowerAfterWrites = Infinity; this.powerCut = true; }
      const f = this.mcu.flash;
      if (off >= 2 << 20) throw new Error('flash write outside the chip');
      if (kind === 'erase') { f.fill(0xff, off, off + r[1]); this.clock.tick(45e6 * r[1] / 4096); }
      else { for (let i = 0; i < r[2]; i++) f[off + i] &= this.mcu.readUint8((r[1] + i) >>> 0); this.clock.tick(0.4e6 * r[2] / 256); }
    }
    core.PC = core.LR & ~1;
  }
  // Runs until `seconds` have passed or a new line matches `until`.
  run(seconds, until) {
    const end = this.now + seconds; let seen = this.lines.length;
    while (this.now < end) {
      const { mcu, clock } = this, core = mcu.core, dt = 1e9 / (mcu.clkSys || 125e6);
      for (let i = 0; i < 2000; i++) {
        let c;
        if (core.waiting) c = Math.max(1, Math.min(Math.floor(clock.nanosToNextAlarm / dt) || 1, 2000));
        else { const pc = core.PC; if (pc < 0x4000 && FLASH[pc]) this.flashCall(FLASH[pc], core); if (this.broken) c = 1000; else c = core.executeInstruction(); }
        pioAdvance(mcu.pio[0], c); pioAdvance(mcu.pio[1], c); clock.tick(c * dt);
        if (this.powerCut) { this.powerCut = false; this.reset(true); break; }
        if (this.resetNow) { this.reset(false); break; }
      }
      for (; seen < this.lines.length; seen++) if (until && until.test(this.lines[seen])) return this.lines[seen];
    }
    return null;
  }
  last(re) { return this.lines.filter(l => re.test(l)).pop(); }
}
