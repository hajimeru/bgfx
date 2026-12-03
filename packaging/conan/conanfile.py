import json
import tempfile
from pathlib import Path

from conan import ConanFile
from conan.errors import ConanInvalidConfiguration
from conan.tools.build import check_min_cppstd
from conan.tools.cmake import CMake, CMakeToolchain, cmake_layout
from conan.tools.files import copy


class MxRenderBgfx(ConanFile):
    name = "bgfx"
    version = "1.154.0-mxrpatches.1"
    homepage = "https://github.com/bkaradzic/bgfx"
    description = "BGFX API 154 built with https://github.com/hajimeru/bgfx.cmake"
    package_type = "static-library"
    license = "BSD-2-Clause", "CC0-1.0"
    settings = "os", "arch", "compiler", "build_type"
    options = {"with_tint": [True, False]}
    default_options = {"with_tint": False}
    exports_sources = "source-lock.json", "upstream/*"
    no_copy_source = True

    def validate(self):
        if str(self.settings.os) not in ("Windows", "Linux"):
            raise ConanInvalidConfiguration("The package supports native Windows and Linux builds.")
        check_min_cppstd(self, "20")

    def layout(self):
        cmake_layout(self)

    def _upstream(self):
        sources = Path(self.source_folder)
        lock = json.loads((sources / "source-lock.json").read_text(encoding="utf8"))
        return {
            name: sources / "upstream" / entry["directoryName"]
            for name, entry in lock["dependencies"].items()
        }

    def generate(self):
        sources = self._upstream()
        toolchain = CMakeToolchain(self)
        toolchain.variables.update({
            "BGFX_DIR": sources["bgfx"].as_posix(),
            "BX_DIR": sources["bx"].as_posix(),
            "BIMG_DIR": sources["bimg"].as_posix(),
            "BGFX_LIBRARY_TYPE": "STATIC",
            "BGFX_BUILD_TOOLS": True,
            "BGFX_BUILD_TOOLS_SHADER": True,
            "BGFX_BUILD_TOOLS_TINT": bool(self.options.with_tint),
            "BGFX_BUILD_TOOLS_TEXTURE": False,
            "BGFX_BUILD_TOOLS_GEOMETRY": False,
            "BGFX_BUILD_TOOLS_BIN2C": False,
            "BGFX_BUILD_EXAMPLES": False,
            "BGFX_BUILD_TESTS": False,
            "BGFX_CONFIG_VIDEO": False,
            "BGFX_WITH_WAYLAND": False,
            "BGFX_OPENGL_VERSION": "33",
            "BX_CONFIG_DEBUG": True,
            "BGFX_INSTALL": True,
            "CMAKE_INSTALL_LIBDIR": "lib",
        })
        toolchain.preprocessor_definitions["SHADERC_CONFIG_HAS_DXC"] = "0"
        toolchain.generate()

    def build(self):
        cmake = CMake(self)
        cmake.configure(build_script_folder=str(self._upstream()["bgfx.cmake"]))
        cmake.build()

    def package(self):
        destination = Path(self.package_folder)
        copy(self, "source-lock.json", self.source_folder, str(destination / "share" / "bgfx"))
        with tempfile.TemporaryDirectory(prefix="bgfx-install-", dir=self.build_folder) as temp:
            self.run(f'cmake --install "{self.build_folder}" --prefix "{temp}" '
                     f'--config {self.settings.build_type}')
            installed = Path(temp)
            for name in ("bgfx", "bimg", "bx"):
                libraries = [installed / "lib" / filename
                             for filename in (f"{name}.lib", f"lib{name}.a")]
                library = next((path for path in libraries if path.is_file()), None)
                if library is None:
                    raise ConanInvalidConfiguration(f"The upstream install did not produce {name}.")
                copy(self, library.name, str(library.parent), str(destination / "lib"))
            shaderc = "shaderc.exe" if str(self.settings.os) == "Windows" else "shaderc"
            if not (installed / "bin" / shaderc).is_file():
                raise ConanInvalidConfiguration("The upstream install did not produce shaderc.")
            copy(self, shaderc, str(installed / "bin"), str(destination / "bin"))
            copy(self, "*", str(installed / "include"), str(destination / "include"))
        for name, upstream in self._upstream().items():
            for path in upstream.rglob("*"):
                if path.is_file() and path.name.lower().startswith(
                    ("license", "licence", "copying", "copyright", "notice")
                ):
                    relative = path.parent.relative_to(upstream)
                    copy(self, path.name, str(path.parent),
                         str(destination / "licenses" / name / relative))

    def package_info(self):
        self.cpp_info.set_property("cmake_file_name", "bgfx")
        self.cpp_info.set_property("cmake_target_name", "bgfx::bgfx")
        self.cpp_info.libs = ["bgfx", "bimg", "bx"]
        self.cpp_info.defines = ["BX_CONFIG_DEBUG=1", "BGFX_CONFIG_VIDEO=0",
                                 "BGFX_CONFIG_MULTITHREADED=1"]
        if str(self.settings.os) == "Windows":
            self.cpp_info.system_libs = ["psapi", "gdi32", "user32", "opengl32"]
        else:
            self.cpp_info.system_libs = ["X11", "GL", "pthread", "dl", "rt"]
        self.buildenv_info.prepend_path("PATH", str(Path(self.package_folder) / "bin"))

