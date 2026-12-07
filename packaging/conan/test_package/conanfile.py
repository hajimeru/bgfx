from pathlib import Path
import struct
import subprocess
import tempfile

from conan import ConanFile
from conan.tools.build import can_run


def writes_spirv_point_size(data):
    # BGFX stores the SPIR-V module after the shader header, with a byte count before its magic.
    start = data.index(b"\x03\x02\x23\x07")
    size, = struct.unpack_from("<I", data, start - 4)
    module = data[start:start + size]
    words = memoryview(module)
    point_size_outputs = set()
    stores = set()
    offset = 20  # Skip the five-word SPIR-V header.
    while offset < len(words):
        instruction, = struct.unpack_from("<I", words, offset)
        length, opcode = instruction >> 16, instruction & 0xffff
        if length == 0 or offset + length * 4 > len(words):
            raise RuntimeError("Invalid SPIR-V instruction")
        if opcode == 71 and length == 4:  # OpDecorate
            target, decoration, builtin = struct.unpack_from("<III", words, offset + 4)
            if (decoration, builtin) == (11, 1):  # BuiltIn PointSize
                point_size_outputs.add(target)
        elif opcode == 62 and length >= 3:  # OpStore
            target, = struct.unpack_from("<I", words, offset + 4)
            stores.add(target)
        offset += length * 4
    return bool(point_size_outputs & stores)


class ShadercPackageTest(ConanFile):
    settings = "os", "arch", "compiler", "build_type"

    def requirements(self):
        self.requires(self.tested_reference_str)

    def test(self):
        if not can_run(self):
            return

        package = self.dependencies["bgfx"]
        use_tint = bool(package.options.with_tint)
        is_windows = str(self.settings.os) == "Windows"
        bin_name = "shaderc.exe" if is_windows else "shaderc"
        shaderc = Path(package.package_folder) / "bin" / bin_name
        platform = "windows" if is_windows else "linux"
        shader_include = Path(package.package_folder) / "include/bgfx"
        version = subprocess.check_output([str(shaderc), "--version"], text=True).strip()
        if "version 1.19.154." not in version:
            raise RuntimeError(f"Unexpected shaderc version: {version}")
        self.output.info(version)

        profiles = ["150", "spirv"]
        if is_windows:
            profiles.append("s_5_0")
        with tempfile.TemporaryDirectory(prefix="mxr-shaderc-") as temp:
            work = Path(temp)
            varying = work / "varying.def.sc"
            varying.write_text("vec3 a_position : POSITION;\n", encoding="utf-8")
            vertex = work / "vs_smoke.sc"
            vertex.write_text(
                "$input a_position\n\n#include <bgfx_shader.sh>\n\nvoid main()\n{\n"
                "    gl_Position = vec4(a_position, 1.0);\n}\n", encoding="utf-8"
            )
            fragment = work / "fs_smoke.sc"
            fragment.write_text(
                "#include <bgfx_shader.sh>\n\nvoid main()\n{\n    gl_FragColor = vec4(1.0, 1.0, 1.0, 1.0);\n}\n", encoding="utf-8"
            )

            def compile_shader(source, stage, profile, output, expect_success):
                args = [str(shaderc), "-f", str(source), "-o", str(output),
                        "--type", stage, "--platform", platform, "--profile", profile,
                        "--varyingdef", str(varying), "-i", str(shader_include)]
                result = subprocess.run(args, capture_output=True, text=True)
                if expect_success:
                    if result.returncode:
                        raise RuntimeError(f"{profile} {stage}: {result.stdout}{result.stderr}")
                    data = output.read_bytes()
                    magic = b"VSH" if stage == "vertex" else b"FSH"
                    if not data.startswith(magic) or len(data) <= 16:
                        raise RuntimeError(f"Invalid {profile} {stage} output")
                    self.output.info(f"Validated {source.name} ({profile} {stage}): {len(data)} bytes")
                    return data
                else:
                    message = result.stdout + result.stderr
                    if result.returncode == 0 or "WGSL compiler (tint) is not compiled in." not in message:
                        raise RuntimeError(f"Expected a Tint-disabled diagnostic: {message}")
                    self.output.info("WGSL rejected with the Tint-disabled diagnostic.")

            for profile in profiles + ["wgsl"] if use_tint else profiles:
                for source, stage in [(vertex, "vertex"), (fragment, "fragment")]:
                    data = compile_shader(source, stage, profile, work / f"{stage}-{profile}.bin", True)
                    if profile == "spirv" and stage == "vertex" and writes_spirv_point_size(data):
                        raise RuntimeError("The ordinary Vulkan vertex shader unexpectedly writes PointSize")

            point_size = work / "vs_point_size.sc"
            point_size.write_text(
                vertex.read_text(encoding="utf-8").replace("\n}\n", "\n    gl_PointSize = 3.0;\n}\n"),
                encoding="utf-8",
            )
            data = compile_shader(point_size, "vertex", "spirv", work / "point-size.bin", True)
            if not writes_spirv_point_size(data):
                raise RuntimeError("The Vulkan vertex shader does not store to BuiltIn PointSize")
            self.output.info("Validated Vulkan SPIR-V BuiltIn PointSize and its store.")

            if not use_tint:
                compile_shader(vertex, "vertex", "wgsl", work / "disabled-wgsl.bin", False)
