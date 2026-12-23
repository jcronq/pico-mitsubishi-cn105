// Emulator tests: recovery, OTA and rollback with the real binaries.
//   pio run -e emu_good -e emu_good2 -e emu_nowifi -e emu_crash -e emu_hang
//   test/emu/setup.sh && node test/emu/run.mjs [name] [-v]
import { Board } from './board.mjs';

const args = process.argv.slice(2), verbose = args.includes('-v'), only = args.find(a => a !== '-v');
let failed = 0, current;
const check = (ok, what) => { if (!ok) { failed++; console.log(`  FAIL [${current}] ${what}`); } };
const board = (env, o = {}) => new Board(env, { log: verbose ? console.log : undefined, ...o });
const confirm = b => check(b.run(200, /saved as fallback/), 'firmware confirms itself within 200 s');
const passive = b => check(b.unit.sets.length === 0, 'nothing was ever written to the heat pump');

const tests = {
  link_survives_blocked_loop() {
    const b = board('emu_good');
    b.run(20); b.key('b'); b.run(65);
    const l = b.last(/^t=/);
    check(/connected=1/.test(l), 'reconnected: ' + l);
    check(/free_sm=5/.test(l), 'no leaked PIO state machine: ' + l);
    check(b.resets === 0, 'no reset needed');
    passive(b);
  },
  link_silent_then_reboot_then_back() {
    const b = board('emu_good');
    confirm(b);
    b.unit.mode = 'silent';
    check(b.run(660, /BOOT .*reason=link_recovery/), 'reboots after 10 min of silence');
    check(b.run(1500, /BOOT /) === null, 'the next reboot waits longer');
    check(/connected=0/.test(b.last(/^t=/)) && /free_sm=5/.test(b.last(/^t=/)), 'still retrying, no leak');
    b.unit.mode = 'good'; b.run(80);
    check(/connected=1/.test(b.last(/^t=/)), 'comes back: ' + b.last(/^t=/));
    passive(b);
  },
  garbled_line() {
    const b = board('emu_good', { unit: { mode: 'garbled' } });
    b.run(300); check(b.resets === 0, 'no crash');
    b.unit.mode = 'good'; b.run(80);
    check(/connected=1/.test(b.last(/^t=/)), 'comes back');
  },
  hang_is_reset() {
    const b = board('emu_good');
    b.run(20); b.key('h');
    check(b.run(40, /BOOT .*reason=watchdog .*crashes=1/), 'stuck loop reset within 40 s');
  },
  ota_three_times() {
    const b = board('emu_good');
    confirm(b);
    for (const env of ['good2', 'good', 'good2']) {
      b.upload('emu_' + env);
      check(b.run(60, /upload/)?.includes('accepted'), 'upload accepted');
      check(b.run(60, new RegExp(`BOOT fw=${env} reason=ota .*trial=1`)), env + ' boots on trial: ' + b.last(/BOOT/));
      confirm(b);
    }
    check(b.run(660, /BOOT/) === null, 'confirmed firmware stays');
    passive(b);
  },
  ota_broken_upload() {
    const b = board('emu_good');
    confirm(b);
    b.upload('emu_good2', { truncate: true });
    check(b.run(60, /upload/)?.includes('rejected'), 'half an upload is rejected');
    check(b.run(60, /BOOT fw=good reason=ota_failed .*confirmed=1/), 'old firmware goes on');
    b.upload('emu_good2');
    check(b.run(90, /BOOT fw=good2 reason=ota/), 'next upload works');
  },
  ota_no_wifi_rolls_back() {
    const b = board('emu_good');
    confirm(b);
    b.upload('emu_nowifi');
    check(b.run(90, /BOOT fw=nowifi .*trial=1/), 'bad build boots');
    const t = b.now;
    check(b.run(2400, /BOOT fw=good reason=rollback .*confirmed=1.*rejected=nowifi/), 'rolled back: ' + b.last(/BOOT/));
    if (verbose) console.log(`rollback took ${((b.now - t) / 60).toFixed(1)} min`);
    check(b.run(700, /BOOT/) === null, 'and stays');
    passive(b);
  },
  ota_crash_rolls_back() {
    for (const bad of ['crash', 'hang']) {
      const b = board('emu_good');
      confirm(b);
      b.upload('emu_' + bad);
      check(b.run(90, new RegExp(`BOOT fw=${bad} `)), bad + ' boots');
      check(b.run(200, /BOOT fw=good reason=rollback .*confirmed=1/), bad + ' rolled back: ' + b.last(/BOOT/));
    }
  },
  power_cut_while_flashing() {
    // Cut the power at points all over the copy onto the running firmware, and
    // again shortly after the next start.
    const start = () => {
      const b = board('emu_good');
      confirm(b);
      b.upload('emu_good2');
      b.run(60, /upload/);
      const r = b.resets;
      while (b.resets === r) b.run(0.001);
      b.flashWrites = 0;
      return b;
    };
    const whole = start();
    check(whole.run(90, /BOOT fw=good2/), 'undisturbed copy');
    const total = whole.flashWrites;
    check(total > 100, `the images really differ (${total} flash writes)`);
    for (const part of [0.01, 0.2, 0.5, 0.8, 0.97]) {
      const b = start(), n = Math.max(1, Math.floor(total * part));
      b.cutPowerAfterWrites = n;
      const r = b.resets;
      while (b.resets === r) b.run(0.001);
      b.flashWrites = 0; b.cutPowerAfterWrites = 5;
      check(b.run(90, /BOOT fw=good2/), `cut after ${n} of ${total} writes: ` + b.last(/BOOT/));
      b.cutPowerAfterWrites = Infinity;
      confirm(b);
    }
  },
  power_cut_while_saving_fallback() {
    for (const n of [1, 5, 60, 200, 262, 265, 268, 271, 275]) {
      const b = board('emu_good');
      b.run(119);
      b.flashWrites = 0; b.cutPowerAfterWrites = n;
      b.run(60);
      b.cutPowerAfterWrites = Infinity;
      b.run(300);
      check(/confirmed=1/.test(b.last(/^t=/)), `cut after ${n} writes: ` + b.last(/^t=/));
    }
  },
  crash_loop_ends_in_safe_mode() {
    const b = board('emu_crash');  // flashed over USB: nothing to go back to
    check(b.run(200, /BOOT .*crashes=3 safe=1/), 'safe mode after 3 crashes: ' + b.last(/BOOT/));
  },
};

for (const [name, fn] of Object.entries(tests)) {
  if (only && only !== name) continue;
  current = name;
  const before = failed, t = Date.now();
  try { fn(); } catch (e) { failed++; console.log(`  FAIL [${name}]`, e); }
  console.log(`${failed === before ? 'ok  ' : 'FAIL'} ${name} (${((Date.now() - t) / 1000).toFixed(0)} s)`);
}
console.log(`${failed} failure(s)`);
process.exit(failed ? 1 : 0);
