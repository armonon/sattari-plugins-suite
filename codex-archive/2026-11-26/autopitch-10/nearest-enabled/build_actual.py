from pathlib import Path
import hashlib, json, re, shlex, subprocess

root = Path(__file__).resolve().parents[3]
p = Path(__file__).resolve().parent
scratch = p / 'actual-processor'
build = root / 'work/autopitch-recovery/build'
ninja = (build / 'build.ninja').read_text()
def section(prefix): return ninja.split(prefix, 1)[1].split('\n\n', 1)[0]
def field(text, name): return shlex.split(re.search(r'^  ' + name + r' = (.*)$', text, re.M).group(1))
test_section = section('build CMakeFiles/AutoPitchVocalEvaluation.dir/tools/auto_pitch_vocal_evaluation.cpp.o:')
processor_section = section('build CMakeFiles/SattariAutoPitch.dir/src/PluginProcessor.cpp.o:')
link_section = section('build AutoPitchVocalEvaluation:')
commands = []
for filename, flags in [('nearest_enabled_contract', test_section), ('PluginProcessor', processor_section)]:
    cmd = ['/usr/bin/clang++', *field(flags, 'DEFINES'), '-I' + str(scratch), '-I' + str(root / 'work/autopitch-recovery/source/plugins/auto-pitch/src'), *field(flags, 'INCLUDES'), '-std=c++17', '-O3', '-DNDEBUG', '-arch', 'arm64', '-mmacosx-version-min=13.3', '-c', str(scratch / (filename + '.cpp')), '-o', str(scratch / (filename + '.o'))]
    commands.append(cmd)
    with (scratch / (filename + '-compile.log')).open('w') as log:
        subprocess.run(cmd, cwd=build, stdout=log, stderr=subprocess.STDOUT, check=True)
libraries = field(link_section, 'LINK_LIBRARIES')
archive_paths = [build / f for f in libraries if f.endswith('.a')]
hashes = {str(f): hashlib.sha256(f.read_bytes()).hexdigest() for f in archive_paths}
ara = next(build.glob('CMakeFiles/AutoPitchVocalEvaluation.dir/**/juce_audio_plugin_client_ARA.cpp.o'))
for variant in ['baseline', 'patched']:
    objects = [str(scratch / 'nearest_enabled_contract.o'), str(ara)]
    if variant == 'patched': objects.insert(0, str(scratch / 'PluginProcessor.o'))
    cmd = ['/usr/bin/clang++', '-O3', '-arch', 'arm64', '-mmacosx-version-min=13.3', *objects, *libraries, '-o', str(scratch / ('contract-' + variant))]
    commands.append(cmd)
    with (scratch / (variant + '-link.log')).open('w') as log:
        subprocess.run(cmd, cwd=build, stdout=log, stderr=subprocess.STDOUT, check=True)
assert all(hashlib.sha256(Path(f).read_bytes()).hexdigest() == h for f, h in hashes.items())
(p / 'actual-build-record.json').write_text(json.dumps({'commands': commands, 'r7_link_input_sha256': hashes, 'binary_sha256': {v: hashlib.sha256((scratch / ('contract-' + v)).read_bytes()).hexdigest() for v in ['baseline', 'patched']}}, indent=2) + '\n')
