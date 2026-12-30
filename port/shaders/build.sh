#!/bin/sh
# Compile the shaders into spirv.h (committed, so a build needs no shader compiler). Needs glslangValidator and python3.
cd "$(dirname "$0")" || exit 1
T=$(mktemp -d) || exit 1
echo "/* made by port/shaders/build.sh from the .vert and .frag files and src/sprite_filter_hlsl.h: do not edit */" > "$T/all.h"
echo "#include <stdint.h>" >> "$T/all.h"
add() { sed -e '/^[[:space:]]*\/\//d' -e '/#pragma once/d' -e 's/^const uint32_t/static const uint32_t/' "$1" >> "$T/all.h"; }
for f in *.vert *.frag; do
  [ "$f" = game.frag ] && continue
  n=$(echo "$f" | tr . _)
  glslangValidator -V -Os --quiet --vn "spv_$n" -o "$T/$n.h" "$f" || exit 1
  add "$T/$n.h"
done
for x in 0 1 2; do for a in 0 1 2 3; do             # the game's pixel, in kinds
  glslangValidator -V -Os --quiet -DTEX=$x -DTEST=$a --vn "spv_game_frag_$x$a" -o "$T/g$x$a.h" game.frag || exit 1
  add "$T/g$x$a.h"
done; done
python3 filters.py ../../src/sprite_filter_hlsl.h "$T" || exit 1
for f in "$T"/sf_*.hlsl; do
  n=$(basename "$f" .hlsl)
  glslangValidator -D -V -Os --quiet -S frag --source-entrypoint ps -e main --auto-map-locations --vn "spv_$n" -o "$T/$n.h" "$f" || exit 1
  add "$T/$n.h"
done
mv "$T/all.h" spirv.h
rm -r "$T"
