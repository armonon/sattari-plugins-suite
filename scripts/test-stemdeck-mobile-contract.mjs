import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync, existsSync } from 'node:fs';
import { fileURLToPath } from 'node:url';
import { resolve } from 'node:path';

const root = fileURLToPath(new URL('..', import.meta.url));
const read = (path) => readFileSync(resolve(root, path), 'utf8');
test('build forwards concurrency to CMake only once', () => {
  const script = read('scripts/build-stemdeck-ios.sh');
  assert.match(script, /--parallel "\$CMAKE_BUILD_PARALLEL_LEVEL" -- CODE_SIGNING_ALLOWED=NO/);
  assert.doesNotMatch(script, /-- -jobs/);
});
test('mobile and desktop compile one real product source list', () => {
  const desktop = read('plugins/stemdeck/CMakeLists.txt');
  const mobile = read('plugins/stemdeck/mobile/CMakeLists.txt');
  assert.match(desktop, /SOURCES \$\{STEMDECK_PRODUCT_SOURCES\}/);
  assert.match(mobile, /target_sources\(StemDeckNativeMobile PRIVATE \$\{STEMDECK_PRODUCT_SOURCES\}\)/);
  const sources = read('plugins/stemdeck/StemDeckSources.cmake').match(/\b\w+\.(cpp|h)\b/g);
  assert.equal(new Set(sources).size, sources.length);
  for (const file of sources) assert.ok(existsSync(resolve(root, 'plugins/stemdeck/src', file)), file);
  for (const engine of ['MainPluginProcessor.cpp', 'DeckPlayer.cpp', 'MasterRecorder.cpp', 'PerformanceRecorder.cpp', 'ArrangementBuilder.cpp']) {
    assert.ok(sources.includes(engine), `Native mobile must include ${engine}`);
  }
});
test('mobile cannot accidentally become a hosted web or desktop dependency build', () => {
  const mobile = read('plugins/stemdeck/mobile/CMakeLists.txt');
  assert.match(mobile, /CMAKE_SYSTEM_NAME STREQUAL "iOS"/);
  assert.match(mobile, /FORMATS Standalone/);
  assert.match(mobile, /TARGETED_DEVICE_FAMILY "1,2"/);
  assert.match(mobile, /JUCE_WEB_BROWSER=0/);
  assert.match(mobile, /JUCE_PLUGINHOST_VST3=0/);
  assert.match(mobile, /SATTARI_STEMDECK_HAS_ONNX=0/);
  assert.doesNotMatch(mobile, /find_library\(.*onnx|\/opt\/homebrew\/lib|https:\/\//);
  assert.match(mobile, /BACKGROUND_AUDIO_ENABLED FALSE/);
  assert.match(mobile, /MICROPHONE_PERMISSION_ENABLED TRUE/);
});
test('mobile never advertises desktop plugin hosting or attempts separator subprocesses', () => {
  assert.match(read('plugins/stemdeck/src/HostGraph.cpp'), /#if JucePlugin_Build_Standalone && ! JUCE_IOS/);
  const separator = read('plugins/stemdeck/src/StemProvider.cpp');
  assert.match(separator, /#if ! JUCE_IOS\s+separatorCommand/);
  assert.match(separator, /#if JUCE_IOS\s+juce::ignoreUnused \(command, sourceFile, cacheDirectory\)/);
  const transcriber = read('plugins/stemdeck/src/NeuralTranscriber.h');
  assert.match(transcriber, /detectCommand\(\)\s*\{\s*#if JUCE_IOS/);
  assert.match(transcriber, /#if JUCE_IOS\s+juce::ignoreUnused \(input, outNotes\)/);
});
