"""Generate ESP-IDF's LP artifacts before PlatformIO compiles the main application."""
import os
from pathlib import Path
import subprocess

Import("env")

platform = env.PioPlatform()
build = Path(env.subst("$BUILD_DIR"))
sdk = Path(platform.get_package_dir("framework-espidf"))
cmake_dir = Path(platform.get_package_dir("tool-cmake")) / "bin"
cmake = str(cmake_dir / ("cmake.exe" if os.name == "nt" else "cmake"))
ninja_dir = platform.get_package_dir("tool-ninja")
compiler_dir = Path(platform.get_package_dir("toolchain-riscv32-esp")) / "bin"
process_env = os.environ.copy()
process_env.update(IDF_PATH=str(sdk), PATH=os.pathsep.join(map(str, (compiler_dir, cmake_dir, ninja_dir, process_env["PATH"]))))
subprocess.run([cmake, "--build", str(build), "--target", "usb_watch"], env=process_env, check=True)
artifacts = build / "esp-idf" / "src" / "usb_watch"
# SCons consumes the ESP-IDF component sources directly. Materialize the
# generated assembly for binary/text resources that CMake would normally embed.
def embed(source, file_type):
    assembly = build / (source.name + ".S")
    if not assembly.exists() or source.stat().st_mtime_ns > assembly.stat().st_mtime_ns:
        subprocess.run([cmake, f"-DDATA_FILE={source}", f"-DSOURCE_FILE={assembly}", f"-DFILE_TYPE={file_type}",
                        "-P", str(sdk / "tools/cmake/scripts/data_file_embed_asm.cmake")], check=True)

embed(artifacts / "usb_watch.bin", "BINARY")
components = Path(env.subst("$PROJECT_DIR")) / "managed_components"
for directory in ("espressif__esp_insights", "espressif__esp_rainmaker"):
    for cert in (components / directory / "server_certs").glob("*.crt"):
        embed(cert, "TEXT")
