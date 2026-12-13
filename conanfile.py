"""Conan 2 recipe for development dependencies.

Usage (see README for details):
    conan install . --build=missing -s build_type=Release
    cmake --preset conan-release
    cmake --build --preset conan-release
    ctest --preset conan-release

Versions must match cmake/Dependencies.cmake (except Boost; see below).
"""

from conan import ConanFile
from conan.tools.cmake import cmake_layout


class HpcTradingEngineConan(ConanFile):
    name = "hpc-trading-engine"
    settings = "os", "compiler", "build_type", "arch"
    generators = "CMakeToolchain", "CMakeDeps"
    # Only Boost.Asio/Beast (header-only) are used.
    default_options = {"boost/*:header_only": True}

    def requirements(self):
        self.requires("simdjson/5.1.1")
        # Networking (HTE_BUILD_NETWORK). Conan Center's newest Boost is
        # 1.91; any Boost >= 1.83 works (the FetchContent fallback pins 1.92).
        self.requires("boost/1.91.0")
        self.requires("openssl/[>=3.0 <4]")
        self.test_requires("gtest/1.17.0")
        self.test_requires("benchmark/1.9.4")

    def layout(self):
        # Keep Conan's build tree separate from the CMakePresets.json trees
        # (build/debug, build/release, ...): macOS filesystems are
        # case-insensitive, so "build/Release" would collide with them.
        cmake_layout(self, build_folder="build/conan")
