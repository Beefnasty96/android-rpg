#!/bin/sh
# Compiles engine/shaders/*.vert|frag to SPIR-V C headers in engine/shaders/gen/.
# Needs glslangValidator (Vulkan SDK / glslang-tools). Re-run after editing a shader.
set -e
cd "$(dirname "$0")/../engine/shaders"
mkdir -p gen
for f in *.vert *.frag; do
    name=$(echo "$f" | tr '.' '_')
    glslangValidator -V --target-env vulkan1.1 --vn "spv_$name" -o "gen/$name.h" "$f" >/dev/null
    echo "compiled $f"
done
