# ⚙️ Using prebuilt libraries on Android

When linking against FluidSynth on Android builds, you have to package and link not only `libfluidsynth.so`, but also all the other shared libraries included in the release (`fluidsynth-<version>-android24.zip`), as well as `libc++_shared.so` from the Android NDK (the prebuilt binaries target API 24+, are aligned for 16 KB page sizes, use the `c++_shared` STL, and are built without OpenMP). If you fail to do so your project may compile, but will fail at runtime because of missing dependencies.

## CMake example

### Using `find_package(FluidSynth)`

The release archive includes FluidSynth's CMake config files under `lib/<abi>/cmake/fluidsynth` (and `pkg-config` files under `lib/<abi>/pkgconfig/fluidsynth.pc`, covering FluidSynth itself without dependency metadata or static pkg-config linking):

```cmake
set(FLUIDSYNTH_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../fluidsynth)

find_package(FluidSynth REQUIRED CONFIG
	PATHS ${FLUIDSYNTH_ROOT}/lib/${CMAKE_ANDROID_ARCH_ABI}/cmake/fluidsynth
	NO_DEFAULT_PATH
	NO_CMAKE_FIND_ROOT_PATH
)

target_link_libraries(your_project PRIVATE FluidSynth::libfluidsynth)
```

If you also use `libfluidsynth-assetloader.so`, import it as a `SHARED IMPORTED` library and link it as well. Make sure all `.so` files from `lib/<abi>/` are packaged into your APK's `jniLibs/<abi>/` directory, and enable `-DANDROID_STL=c++_shared` in your Gradle/NDK build so `libc++_shared.so` is packaged too.

### Importing the libraries manually

1. Add the fluidsynth library
```cmake
  add_library(libfluidsynth SHARED IMPORTED)
  set(SHARED_LIBRARY_SO ${CMAKE_CURRENT_SOURCE_DIR}/../fluidsynth/lib/${CMAKE_ANDROID_ARCH_ABI}/libfluidsynth.so)
  set_target_properties(libfluidsynth PROPERTIES IMPORTED_LOCATION ${SHARED_LIBRARY_SO})
```

2. Add the dependencies included in the release
```cmake
	add_library(libfluidsynth-assetloader SHARED IMPORTED)
	set_target_properties(libfluidsynth-assetloader PROPERTIES IMPORTED_LOCATION ${CMAKE_CURRENT_SOURCE_DIR}/../fluidsynth/lib/${CMAKE_ANDROID_ARCH_ABI}/libfluidsynth-assetloader.so)
```

Repeat the process with all the dependencies included (`libFLAC`, `liboboe`, `libogg`, `libopus`, `libsndfile`, `libvorbis`, `libvorbisenc`, `libvorbisfile`).

3. Make sure your app uses the shared C++ STL (`-DANDROID_STL=c++_shared` in Gradle's `externalNativeBuild.cmake.arguments`) so the NDK packages `libc++_shared.so` into your APK.

4. Put the pieces together under a single library
```cmake
	add_library(fluidsynth INTERFACE)
	target_include_directories(fluidsynth INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/../fluidsynth/include)
	target_link_libraries(fluidsynth INTERFACE
		libFLAC
		libfluidsynth-assetloader
		liboboe
		libogg
		libopus
		libsndfile
		libvorbis
		libvorbisenc
		libvorbisfile
		libfluidsynth
	)
```

5. And finally link the library to your project!
```cmake
target_link_libraries(your_project PRIVATE fluidsynth)
```