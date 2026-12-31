"""Conan deployer: copy the runtime binaries of every dependency into one folder.

    conan install . -d scripts/conan_deploy --deployer-folder build/Release/bin

Only the shared libraries are taken (DLLs on Windows, shared objects elsewhere),
not the dependency tools or headers, so the build tree's bin/ runs radapter.exe
without the conan cache on PATH.
"""

import os
import shutil


def _copy_files(src_dir, dst_dir, wanted):
    for name in os.listdir(src_dir):
        if not wanted(name):
            continue
        src = os.path.join(src_dir, name)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(dst_dir, name))


def deploy(graph, output_folder):
    os.makedirs(output_folder, exist_ok=True)
    windows = graph.root.conanfile.settings.get_safe("os") == "Windows"
    wanted = (lambda name: name.lower().endswith(".dll")) if windows else \
             (lambda name: name.endswith((".so", ".dylib")) or ".so." in name)
    dirs_attr = "bindirs" if windows else "libdirs"
    for req, dep in graph.root.conanfile.dependencies.host.items():
        if not req.run or not dep.package_folder:
            continue
        cpp_info = dep.cpp_info.aggregated_components()
        for folder in getattr(cpp_info, dirs_attr):
            if os.path.isdir(folder):
                _copy_files(folder, output_folder, wanted)
