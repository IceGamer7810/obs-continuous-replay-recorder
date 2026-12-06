cmake_minimum_required(VERSION 3.20)

project(obs-continuous-replay-recorder VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)

find_package(PkgConfig REQUIRED)

pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
	libavformat
	libavcodec
	libavutil)

# libobs is supplied by the OBS SDK on Windows/macOS.  On Linux, libobs and
# headers are commonly available through distro packages.
find_path(LIBOBS_INCLUDE_DIR
	NAMES obs/obs-module.h obs-module.h
	HINTS
		"$ENV{OBS_SDK_DIR}/include"
		"$ENV{OBS_INCLUDE_DIR}"
		"$ENV{QTDIR}/include"
	PATH_SUFFIXES obs)

find_library(LIBOBS_LIBRARY
	NAMES obs libobs
	HINTS
		"$ENV{OBS_SDK_DIR}/lib"
		"$ENV{OBS_SDK_DIR}/bin/64bit"
		"$ENV{OBS_LIB_DIR}")

if(NOT LIBOBS_INCLUDE_DIR)
	message(FATAL_ERROR
		"OBS development headers not found. Install OBS Studio development files "
		"or set OBS_SDK_DIR to the OBS SDK root.")
endif()

if(NOT LIBOBS_LIBRARY)
	# Linux distros expose libobs through pkg-config.
	pkg_check_modules(LIBOBS QUIET obs libobs)
	if(NOT LIBOBS_FOUND)
		message(FATAL_ERROR
			"libobs not found. Install the OBS development package or set "
			"OBS_SDK_DIR/OBS_LIB_DIR.")
	endif()
endif()

add_library(obs-continuous-replay-recorder MODULE
	src/plugin-main.cpp
	src/capture-pipeline.cpp
	src/muxer.cpp
	src/recorder-state.cpp
	src/settings.cpp)

set_target_properties(obs-continuous-replay-recorder PROPERTIES
	PREFIX ""
	OUTPUT_NAME "obs-continuous-replay-recorder")

target_include_directories(obs-continuous-replay-recorder PRIVATE
	src
	"${LIBOBS_INCLUDE_DIR}"
	"${LIBOBS_INCLUDE_DIR}/obs")

if(LIBOBS_LIBRARY)
	target_link_libraries(obs-continuous-replay-recorder PRIVATE
		"${LIBOBS_LIBRARY}"
		PkgConfig::FFMPEG)
else()
	target_link_libraries(obs-continuous-replay-recorder PRIVATE
		PkgConfig::LIBOBS
		PkgConfig::FFMPEG)
endif()

if(WIN32)
	target_compile_definitions(obs-continuous-replay-recorder PRIVATE UNICODE _UNICODE)
elseif(APPLE)
	target_compile_definitions(obs-continuous-replay-recorder PRIVATE __APPLE__)
else()
	target_compile_definitions(obs-continuous-replay-recorder PRIVATE __linux__)
endif()

if(BUILD_TESTING)
	enable_testing()
	add_executable(crr-state-tests
		tests/state-tests.cpp
		src/recorder-state.cpp)
	target_include_directories(crr-state-tests PRIVATE src)
	add_test(NAME crr-state-tests COMMAND crr-state-tests)

	find_program(FFPROBE_EXECUTABLE ffprobe)
	add_executable(crr-mux-tests
		tests/mux-tests.cpp
		src/muxer.cpp)
	target_include_directories(crr-mux-tests PRIVATE src)
	target_link_libraries(crr-mux-tests PRIVATE PkgConfig::FFMPEG)
	if(FFPROBE_EXECUTABLE)
		target_compile_definitions(crr-mux-tests PRIVATE
			FFPROBE_PATH="${FFPROBE_EXECUTABLE}")
	endif()
	add_test(NAME crr-mux-tests COMMAND crr-mux-tests)
endif()
