import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';

const bytes = execFileSync(process.argv[2]);
const { entries } = JSON.parse(new TextDecoder('utf-8', { fatal: true }).decode(bytes));
assert.equal(entries.length, 8);
assert.equal(entries[0].domain, 'a"b');
assert.equal(entries[0].phase, 'x\\y');
assert.equal(entries[0].detail, '音声\n\t\r\x01\x1f.wav');
for (let room = 0; room <= 4; ++room) {
  assert.equal(entries[room + 1].detail, 'a'.repeat(47 - room) + (room === 4 ? '🎧' : ''));
}
assert.equal(entries[6].detail, '\ufffd\ufffd\ufffd');
// Lenient UTF-8 decoding replaces each invalid byte, including encoded surrogates.
assert.equal(entries[7].detail, 'a\ufffd\ufffd\ufffdb\ufffd\ufffd\ufffdc');
