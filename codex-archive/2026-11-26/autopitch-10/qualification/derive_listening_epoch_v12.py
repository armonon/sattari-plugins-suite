#!/usr/bin/env python3
"""Derive the separate Ultra/Range listening renderer from immutable v11."""
from pathlib import Path
import difflib
import hashlib

q = Path(__file__).resolve().parent
base = q / 'au-listening-probe-v11.mm'
assert hashlib.sha256(base.read_bytes()).hexdigest() == '62d4f07f772fea9334b230e044e01d314f968a2dbf3505ff2967a4173107a5f2'
original = base.read_text()
s = original

def replace_once(old, new):
    global s
    assert s.count(old) == 1, old
    s = s.replace(old, new)

replace_once('if(p>2)throw std::runtime_error("unknown listening preset");',
             'if(p>4)throw std::runtime_error("unknown listening preset");\n        const bool natural = p==0 || p>=3;')
# For presets 0..2 these conditions are identical to v11.
for old, new in [
    ('p==0?.85f:1.f', 'natural?.85f:1.f'),
    ('p==0?.35f:p==1?.85f:1.f', 'natural?.35f:p==1?.85f:1.f'),
    ('p==0?.35f:0.f', 'natural?.35f:0.f'),
    ('p==0?.5f:0.f', 'natural?.5f:0.f'),
    ('p==0?.85:1.', 'natural?.85:1.'),
    ('p==0?.35:p==1?.85:1.', 'natural?.35:p==1?.85:1.'),
    ('p==0?.35:0.', 'natural?.35:0.'),
    ('p==0?.5:0.', 'natural?.5:0.'),
]:
    replace_once(old, new)
replace_once('void listening(const char* input,const std::string& prefix,double seconds) {',
             'void listening(const char* input,const std::string& prefix,double seconds,bool epochOnly=false) {')
replace_once('const char* names[]={"natural-studio","live-extreme","hard-studio"};\n    for(int preset=0;preset<3;++preset) {\n        Config c;c.listeningPreset=preset;c.profile=preset==1?1:0;c.block=preset==1?64:512;c.offline=true;',
             'const char* names[]={"natural-studio","live-extreme","hard-studio","natural-ultra","natural-range"};\n    for(int preset=epochOnly?3:0;preset<(epochOnly?5:3);++preset) {\n        Config c;c.listeningPreset=preset;c.profile=preset>=3?preset-1:preset==1?1:0;c.block=c.profile>0?64:512;c.offline=true;')
needle='            if(requested=="listening"){'
replace_once(needle,
             '            if(requested=="listening-epoch"){if(argc!=5&&argc!=6)throw std::runtime_error("listening-epoch requires input WAV output-prefix [maximum-seconds]");listening(argv[3],argv[4],argc==6?std::stod(argv[5]):20.,true);std::printf("SUMMARY checks=%d failures=%d\\n",checks,failures);return failures?1:0;}\n'+needle)
target = q / 'au-listening-probe-v12.mm'
if target.exists():
    assert target.read_text() == s, 'existing v12 differs; use a new version'
else:
    target.write_text(s)
(q / 'au-listening-probe-v12.diff').write_text(''.join(difflib.unified_diff(original.splitlines(True), s.splitlines(True), fromfile=base.name, tofile=target.name)))
print(hashlib.sha256(target.read_bytes()).hexdigest())
