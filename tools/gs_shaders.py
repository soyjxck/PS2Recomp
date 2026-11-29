#!/usr/bin/env python3
"""The GS renderer's shaders for Vulkan and Direct3D, from the one text
OpenGL compiles (ps2xRuntime/src/lib/gs/gs_gpu_shaders.cpp).

    python3 tools/gs_shaders.py [--check]

Writes, beside that file,
    gs_gpu_shaders_spirv.inl   SPIR-V words, by glslangValidator
    gs_gpu_shaders_hlsl.inl    HLSL (shader model 5.0), by spirv-cross from that SPIR-V
Both are kept in the repository, so a build needs neither tool. Run it again
whenever the shader text changes; --check only says whether the files are
what this would write. The tools come with the Vulkan SDK (VULKAN_SDK, or
on PATH).
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
GS = os.path.join(HERE, "..", "ps2xRuntime", "src", "lib", "gs")
SOURCE = os.path.join(GS, "gs_gpu_shaders.cpp")

# name, stage, the texts it is made of, and the lines of #define before them
SHADERS = [
    ("DrawVertex", "vert", ["kPrelude", "kDrawUniforms", "kDrawVertex"], ""),
    ("DrawFragment", "frag", ["kPrelude", "kDrawUniforms", "kDrawFragment"], ""),
    ("DrawFrameBlendFragment", "frag", ["kPrelude", "kDrawUniforms", "kDrawFragment"], "#define PS2X_FRAME_BLEND 1\n"),
    ("FillVertex", "vert", ["kPrelude", "kFillUniforms", "kFillVertex"], ""),
    ("FillFragment", "frag", ["kPrelude", "kFillUniforms", "kFillFragment"], ""),
]


def tool(name):
    found = shutil.which(name)
    if not found and os.environ.get("VULKAN_SDK"):
        for folder in ("Bin", "bin"):
            for ending in ("", ".exe"):
                path = os.path.join(os.environ["VULKAN_SDK"], folder, name + ending)
                if os.path.isfile(path):
                    found = path
    if not found:
        sys.exit(f"{name} is not on PATH nor in VULKAN_SDK: it comes with the Vulkan SDK")
    return found


def run(*args):
    done = subprocess.run(args, capture_output=True, text=True)
    if done.returncode != 0:
        sys.exit(f"{' '.join(args)}\n{done.stdout}{done.stderr}")


def main():
    text = open(SOURCE, encoding="utf-8").read()
    texts = dict(re.findall(r"const char \*const (k\w+) = R\"GLSL\((.*?)\)GLSL\";", text, re.S))
    glslang, cross = tool("glslangValidator"), tool("spirv-cross")
    spirv = ["// Made by tools/gs_shaders.py from gs_gpu_shaders.cpp: do not edit.\n"]
    hlsl = ["// Made by tools/gs_shaders.py from gs_gpu_shaders.cpp: do not edit.\n"]
    with tempfile.TemporaryDirectory() as work:
        for name, stage, parts, defines in SHADERS:
            source = "#version 450\n#define PS2X_BLOCKS 1\n" + defines + "".join(texts[part] for part in parts)
            glsl, spv, out = (os.path.join(work, f"{name}.{ending}") for ending in (stage, "spv", "hlsl"))
            open(glsl, "w", encoding="utf-8", newline="\n").write(source)
            run(glslang, "-V", "-S", stage, "-o", spv, glsl)
            run(cross, spv, "--hlsl", "--shader-model", "50", "--output", out)
            data = open(spv, "rb").read()
            words = [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]
            spirv.append(f"\nstatic const uint32_t k{name}Spirv[] = {{\n")
            for i in range(0, len(words), 8):
                spirv.append("    " + ", ".join(f"0x{word:08x}" for word in words[i:i + 8]) + ",\n")
            spirv.append("};\n")
            made = open(out, encoding="utf-8").read().replace("\r\n", "\n")
            if ')HLSL"' in made:
                sys.exit(f"{name}: the HLSL holds the end of the string it goes in")
            hlsl.append(f"\nstatic const char k{name}Hlsl[] = R\"HLSL({made})HLSL\";\n")
    wrong = 0
    for path, lines in ((os.path.join(GS, "gs_gpu_shaders_spirv.inl"), spirv), (os.path.join(GS, "gs_gpu_shaders_hlsl.inl"), hlsl)):
        made = "".join(lines)
        if "--check" in sys.argv[1:]:
            have = open(path, encoding="utf-8").read().replace("\r\n", "\n") if os.path.exists(path) else ""
            if have != made:
                wrong += 1
                print(f"{os.path.basename(path)} is not what the shader text gives: run tools/gs_shaders.py")
        else:
            open(path, "w", encoding="utf-8", newline="\n").write(made)
            print(f"{os.path.basename(path)}: {len(made)} bytes")
    sys.exit(1 if wrong else 0)


if __name__ == "__main__":
    main()
