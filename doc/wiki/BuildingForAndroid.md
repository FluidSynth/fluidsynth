# 🤖 Building for Android

This page demonstrates how to cross-compile the upstream version of fluidsynth for Android, along with **all the dependencies** that fluidsynth requires. Other users have taken shortcuts by custom modifications to fluidsynth's code base that we do not officially support.

You may find more information about FluidSynth on Android [in the /doc folder](https://github.com/FluidSynth/fluidsynth/tree/master/doc/android).

## Preface

So, you want to compile fluidsynth for Android? Are you aware of the fact that fluidsynth is written in C? That means you cannot benefit from nicely portable bytecode, i.e. compile once and deploy for all smartphone architectures and Android versions out there. The code being compiled will be **native** to the device and Android NDK you are targeting. 
Thus, you will need to deploy fat binaries to your users. You'll have to do this for all architectures and Android versions you want to support!

fluidsynth is licensed under **LGPL-2.1**; [make sure you understand what that means](LicensingFAQ.md) when using it in your app!

Note that many of fluidsynth's dependencies are licensed under the LGPL, too. If you **statically link** any of them into your proprietary, closed-source app, you violate the LGPL and end up with a serious license infringement!
Further note that fluidsynth can be optionally compiled with dependencies that are GPL licensed. In this case **fluidsynth and your app become GPL licensed**! If you don't respect those terms and understand its consequences, you are a potential subject to legal prosecution.

When using the methods and scripts explained here, there is no guarantee of any kind that they work as expected, esp. not in a commercial product. **NO warranty is provided; not even for MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE**.

If, despite all that, you still want to use fluidsynth on Android, ...well thank you, here's a guide that hopefully turns out to be useful and gives you an idea of the cross-compilation process as a whole.

If you just want to use fluidsynth on Android without going through all the compilation trouble yourself, you may use the prebuilt archives from [GitHub Releases](https://github.com/FluidSynth/fluidsynth/releases) or the build artifacts from the CI build (cf. README.md and [Using prebuilt libraries on Android](Using-prebuilt-libraries-on-Android.md)).

If you have questions or need support, contact our mailing list:
https://lists.nongnu.org/mailman/listinfo/fluid-dev

## Prerequisites

#### This guide...

* assumes that you are on a Linux machine.
* requires an active internet connection (for downloading dependency libraries via vcpkg).
* assumes that you have a solid understanding of how to compile C/C++ programs from source under Linux.
* assumes that you know about CMake, Ninja, vcpkg, Clang, Shell.
* recommends that you are a C/C++ programmer (so that you are able to understand and fix compilation errors).
* uses the CMake toolchain file shipped with the Android NDK (API 24 or newer).
* uses [vcpkg](https://github.com/microsoft/vcpkg) to cross-compile fluidsynth's dependencies (`oboe` and `libsndfile`).
* uses the same build script as our Android CI (`.github/scripts/android-build.sh`), currently tested with Android NDK `27.3.13750724` and vcpkg `2026.10.16`.

## Getting started

* Read the preface above!
* [Seriously, read the preface](#preface)!!
* Make sure `git`, `cmake`, `ninja`, `pkg-config`, and standard host build tools (needed to bootstrap vcpkg) are installed
* Download the Android NDK (e.g. `27.3.13750724` via Android SDK Manager)
* Check out fluidsynth including its git submodules:
```shell
git clone --recursive https://github.com/FluidSynth/fluidsynth.git
cd fluidsynth
```
* Check out [vcpkg](https://github.com/microsoft/vcpkg) (e.g. the tag used in `.github/workflows/android.yml`):
```shell
git clone --depth 1 --branch 2026.10.16 https://github.com/microsoft/vcpkg.git /path/to/vcpkg
```
* Export the environment variables for your target ABI (`armeabi-v7a`, `arm64-v8a`, `x86`, or `x86_64`):
```shell
export ANDROID_NDK_HOME=/path/to/android-sdk/ndk/27.3.13750724
export VCPKG_ROOT=/path/to/vcpkg
export ABI=arm64-v8a
# Optional overrides (shown with their defaults):
export ANDROID_API=24
export BUILD_TYPE=RelWithDebInfo
```
* From the fluidsynth repository root, run the three build steps:
```shell
bash .github/scripts/android-build.sh build-dependencies
bash .github/scripts/android-build.sh build-and-install
bash .github/scripts/android-build.sh package
```

That's it. All dependencies (`oboe` and `libsndfile` with FLAC/Ogg/Vorbis/Opus support) are downloaded and compiled via vcpkg, followed by fluidsynth and `libfluidsynth-assetloader.so`. The `package` step also checks 16 KB ELF page alignment (required for Android 15+).
Once done you should end up with a directory `build/android/${ABI}-api${ANDROID_API}-${BUILD_TYPE}/package` (or `$ANDROID_BUILD_DIR/package` if `ANDROID_BUILD_DIR` is set) containing all binaries, headers, and CMake/pkg-config files needed to run fluidsynth on Android that you can integrate into your favorite environment or IDE
(cf. [Using prebuilt libraries on Android](Using-prebuilt-libraries-on-Android.md)). Note that `libc++_shared.so` is not copied into `package` and must be provided by your app from the NDK.

## If compilation of dependencies fails

Study the output of vcpkg and the build logs under `$VCPKG_ROOT/buildtrees/`. You might try to ask for help at our mailing list. However, preferably you should contact the respective project or vcpkg directly.

## If compilation of fluidsynth fails

Ask for help at our mailing list. Provide as much information as possible! (Commands, log files such as `CMakeConfigureLog.yaml`, etc.) If you have already identified a bug in fluidsynth's build system or elsewhere, feel free to open a ticket directly here at GitHub.
