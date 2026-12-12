import pathlib, re, shlex, subprocess, json

root = pathlib.Path(__file__).resolve().parents[3]
scratch = pathlib.Path(__file__).resolve().parent
build = root / 'work/autopitch-recovery/build'
source = root / 'work/autopitch-recovery/source'
ninja = (build / 'build.ninja').read_text()
section = ninja.split('build CMakeFiles/AutoPitchVocalEvaluation.dir/tools/auto_pitch_vocal_evaluation.cpp.o:', 1)[1].split('\nbuild ', 1)[0]
def field(text, name):
    return shlex.split(re.search(r'^  ' + name + r' = (.*)$', text, re.M).group(1))
compile_args = ['/usr/bin/clang++', *field(section, 'DEFINES'), *field(section, 'INCLUDES'), '-std=c++17', '-O3', '-DNDEBUG', '-arch', 'arm64', '-mmacosx-version-min=13.3', '-c', str(scratch / 'preparation_probe.cpp'), '-o', str(scratch / 'preparation_probe.o')]
subprocess.run(compile_args, cwd=build, check=True)
single = source / 'third_party/rubberband/single/RubberBandSingle.cpp'
text = single.read_text()
text = re.sub(r'#include "(\.\./[^"]+)"', lambda m: '#include "' + str((single.parent / m.group(1)).resolve()) + '"', text)
text = text.replace(str(source / 'third_party/rubberband/src/common/BQResampler.cpp'), str(scratch / 'patched-BQResampler.cpp'))
(scratch / 'patched-RubberBandSingle.cpp').write_text(text)
single_args = ['/usr/bin/clang++', '-std=c++17', '-O3', '-DNDEBUG', '-arch', 'arm64', '-mmacosx-version-min=13.3', '-fPIC', '-I' + str(source / 'third_party/rubberband'), '-I' + str(source / 'third_party/rubberband/src/common'), '-c', str(scratch / 'patched-RubberBandSingle.cpp'), '-o', str(scratch / 'patched-RubberBandSingle.o')]
subprocess.run(single_args, cwd=build, check=True)
link_section = ninja.split('build AutoPitchVocalEvaluation: ', 1)[1].split('\n\n', 1)[0]
libs = field(link_section, 'LINK_LIBRARIES')
link_commands = []
for kind in ['original', 'patched']:
    selected = [str(scratch / 'patched-RubberBandSingle.o') if lib == 'libsattari_rubberband.a' and kind == 'patched' else lib for lib in libs]
    cmd = ['/usr/bin/clang++', '-O3', '-arch', 'arm64', '-mmacosx-version-min=13.3', str(scratch / 'preparation_probe.o'), str(next(build.glob('CMakeFiles/AutoPitchVocalEvaluation.dir/**/juce_audio_plugin_client_ARA.cpp.o'))), *selected, '-o', str(scratch / ('preparation-' + kind))]
    subprocess.run(cmd, cwd=build, check=True)
    link_commands.append(cmd)
(scratch / 'preparation-build-commands.json').write_text(json.dumps({'compile': compile_args, 'rubberband': single_args, 'link': link_commands}, indent=2) + '\n')
