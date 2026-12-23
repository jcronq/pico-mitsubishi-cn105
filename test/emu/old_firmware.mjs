// Reproduces the failure of 15 Nov and 16 Dec 2026 with the old link code.
//   pio run -e emu_old && node test/emu/old_firmware.mjs
import { Board } from './board.mjs';

for (const missOne of [true, false]) {
  console.log(missOne ? '\n--- after the outage the heat pump misses one CONNECT, then is healthy'
                      : '\n--- after the outage the heat pump answers at once');
  const b = new Board('emu_old', { log: console.log });
  if (missOne) {
    const onFrame = b.unit.onFrame.bind(b.unit);
    b.unit.onFrame = f => { if (b.now > 60 && b.now < 63) return; onFrame(f); };
    b.run(600);
    console.log(`10 min: ${b.last(/^t=/)}  (heat pump heard ${b.unit.connects} valid CONNECT, ${b.unit.bad} garbled bytes)`);
  } else {
    b.run(75);
    console.log(`loop still running after the reply: ${/^t=(6[5-9]|7)/.test(b.last(/^t=/))}; CPU in interrupt ${b.mcu.core.IPSR} (25 = PIO1_IRQ_0)`);
  }
}
