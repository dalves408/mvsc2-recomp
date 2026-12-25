# The sprite filters' shaders (src/sprite_filter_hlsl.h), one .hlsl file each for build.sh, with the registers where SDL's GPU API has them.
import re, sys
text = open(sys.argv[1], encoding='utf-8').read() + '\n'
for m in re.finditer(r'static const char s_sf_(\w+)\[\] =\n(.*?);\n\n', text, re.S):
    s = ''.join(x.encode().decode('unicode_escape') for x in re.findall(r'^"(.*)"\s*$', m[2], re.M))
    s = re.sub(r'register\(([ts])(\d)\)', r'register(\1\2, space2)', s).replace('register(b0)', 'register(b0, space3)')
    open(f'{sys.argv[2]}/sf_{m[1]}.hlsl', 'w', newline='\n').write(s)
