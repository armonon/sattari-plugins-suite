// Validate isolated evaluation artifacts; this is NOT a musical-quality or release gate.
// Usage: node scripts/check_rapidly_eval.mjs /tmp/stemdeck-rapidly-run.XXXXXX
import assert from 'node:assert/strict';
import { readFileSync, writeFileSync } from 'node:fs';
import { join, resolve } from 'node:path';

assert.equal(process.argv.length, 3, 'Expected an evaluation results directory');
const directory = resolve(process.argv[2]);
const cases = ['single', 'dual-paced', 'mix', 'no-drums', 'drums', 'muted'];
const reports = Object.fromEntries(cases.map(name => [name, JSON.parse(readFileSync(join(directory, `${name}.json`), 'utf8'))]));
for (const [name, report] of Object.entries(reports)) {
  assert.equal(report.demo_watermarked, true, `${name}: demo status`);
  assert.equal(report.hardware_audio_test, false, `${name}: no device claim`);
  assert.equal(report.parameter_readback_ok, true, `${name}: gain controls`);
  assert.deepEqual(report.busses, ['vocals', 'bass', 'guitar', 'drums', 'piano', 'residual']);
  assert.equal(report.nonfinite_samples, 0, `${name}: finite output`);
  assert.ok(report.output_frames.every(n => n > 0), `${name}: output received`);
  for (const key of ['wall_ms', 'process_cpu_seconds', 'peak_rss_mib', 'feed_p99_ms', 'peak', 'rms']) {
    assert.ok(Number.isFinite(report[key]) && report[key] > 0, `${name}: ${key}`);
  }
}
const dual = reports['dual-paced'];
assert.equal(dual.decks, 2);
assert.equal(dual.paced, true);
assert.ok(dual.reset_ms >= 0 && dual.reset_first_output_input_ms > 0, 'Seek recovered');
const audio = {};
for (const name of ['mix', 'no-drums', 'drums', 'muted']) {
  const pcm = readFileSync(join(directory, `${name}.f32`));
  assert.equal(pcm.byteLength, 8 * 48000 * 2 * 4, `${name}: exact eight-second render`);
  let sum = 0, peak = 0;
  for (let offset = 0; offset < pcm.length; offset += 4) {
    const sample = pcm.readFloatLE(offset);
    assert.ok(Number.isFinite(sample), `${name}: finite PCM`);
    sum += sample * sample;
    peak = Math.max(peak, Math.abs(sample));
  }
  audio[name] = { rms: Math.sqrt(sum / (pcm.length / 4)), peak };
}
const summary = {
  dataIntegrityPassed: true,
  musicalQualityQualified: false,
  djayParityDemonstrated: false,
  hardwareDropoutsMeasured: false,
  productionEngineModified: false,
  sdkRevision: readFileSync(join(directory, 'sdk-revision.txt'), 'utf8').trim(),
  checksums: readFileSync(join(directory, 'checksums.txt'), 'utf8').trim().split('\n'),
  results: reports,
  renderedAudio: audio,
  warnings: [
    'All audio is deliberately watermarked. All-muted output need not be silent.',
    'Eight-second fixture repeats in the stress test; this is not a representative music corpus.',
    'Paced wall RTF includes sleeping. CPU and feed-processing RTF describe work.',
    'Feed-budget overruns are not device XRUNs; SDK calls require a buffered worker design.',
    'Seek recovery records first available output, not verified musical alignment or artifact-free seeking.',
    'Public SDK interface returns a weighted stereo mix, not simultaneous separate PCM stem busses.',
  ],
};
writeFileSync(join(directory, 'evaluation-summary.json'), JSON.stringify(summary, null, 2) + '\n');
console.log('PASS: demo data integrity and seek recovery. NOT a production or quality sign-off.');
