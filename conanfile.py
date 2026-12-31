import os

from conan import ConanFile
from conan.tools.cmake import CMakeDeps, CMakeToolchain, CMake, cmake_layout
from conan.tools.files import copy

class Radapter(ConanFile):
    name = "radapter"
    version = "3.0"
    url = "https://github.com/cyanidle/radapter"
    settings = "os", "arch", "compiler", "build_type"

    options = {
        "gui": [True, False],
        "shared": [True, False],
        "fPIC": [True, False],
        "lib_only": [True, False],
        "jit": ["off", "static", "shared"],
        "system_libs": [True, False],
        "pq": [True, False],
    }

    default_options = {
        "gui": True,
        "shared": True,
        "fPIC": True,
        "lib_only": False,
        "jit": "shared",
        "system_libs": False,
        "pq": True,
    }

    def layout(self):
        cmake_layout(self)

    def requirements(self):
        # libpq and a shared LuaJIT cannot be cross-built by the project itself;
        # everything else (the fetched AWS-LC included) is built from source.
        if self.options.pq:
            self.requires("libpq/[~17]")
        if self.options.gui:
            # TODO: https://mirror.yandex.ru/mirrors/qt.io/official_releases/qt/
            qtopts = {
                "shared": True,
                "opengl": "dynamic",
                "qtdeclarative": True,
                "with_harfbuzz": True,
                "qtshadertools": True,
                "qtcharts": True,
                "with_glib": False,
                "with_openal": False,
                "with_pq": False,
                "with_odbc": False,
                "with_sqlite3": False,
            }
            if self.settings.os == "Linux":
                qtopts.update({
                    "with_dbus": True,
                })
            self.requires("qt/[~6]", options=qtopts)
        if self.options.jit != "off":
            self.requires("luajit/2.1.0-beta3", options={"shared": self.options.jit == "shared"})

    def generate(self):
        deps = CMakeDeps(self)
        deps.generate()
        tc = CMakeToolchain(self)
        tc.variables["RADAPTER_JIT"] = self.options.jit != "off"
        tc.variables["RADAPTER_JIT_STATIC"] = self.options.jit != "shared"
        tc.variables["RADAPTER_GUI"] = bool(self.options.gui)
        tc.variables["RADAPTER_STATIC"] = not self.options.shared
        tc.variables["RADAPTER_PREFER_SYSTEM_LIBS"] = bool(self.options.system_libs)
        tc.variables["RADAPTER_PQ"] = bool(self.options.pq)
        tc.generate()

        if self.options.gui:
            qt_folder = self.dependencies["qt"].package_folder
            copy(self, "plugins/*", qt_folder, self.build_folder)
            # the conan Qt carries no usable install prefix: point the build
            # tree's bin/ at its plugins and QML modules
            qt_conf = os.path.join(self.build_folder, "bin", "qt.conf")
            os.makedirs(os.path.dirname(qt_conf), exist_ok=True)
            with open(qt_conf, "w", encoding="utf-8") as f:
                f.write("[Paths]\nPrefix={}\nPlugins=plugins\nQmlImports=qml\n"
                        .format(qt_folder.replace("\\", "/")))

    def build(self):
        cmake = CMake(self)
        cmake.configure()
        cmake.build()

    def package(self):
        cmake = CMake(self)
        cmake.install()

        if self.options.gui:
            copy(self, "plugins/*", self.build_folder, self.package_folder)

    def package_info(self):
        self.cpp_info.libs += ["radapter-sdk"]