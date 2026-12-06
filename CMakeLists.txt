cmake_minimum_required(VERSION 3.20)

project(obs-continuous-replay-recorder VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)
find_package(Qt6 REQUIRED COMPONENTS Widgets)

add_library(crr-ffmpeg INTERFACE)

if(WIN32)
	find_path(FFMPEG_INCLUDE_DIR
		NAMES libavformat/avformat.h
		HINTS
			"${FFMPEG_ROOT}"
			"$ENV{FFMPEG_ROOT}"
			${CMAKE_PREFIX_PATH}
		PATH_SUFFIXES include)
	foreach(component IN ITEMS avformat avcodec avutil)
		string(TOUPPER "${component}" component_upper)
		find_library(FFMPEG_${component_upper}_LIBRARY
			NAMES "${component}"
			HINTS
				"${FFMPEG_ROOT}"
				"$ENV{FFMPEG_ROOT}"
				${CMAKE_PREFIX_PATH}
			PATH_SUFFIXES lib)
		if(NOT FFMPEG_${component_upper}_LIBRARY)
			message(FATAL_ERROR
				"FFmpeg library ${component} was not found. Set FFMPEG_ROOT or "
				"CMAKE_PREFIX_PATH to an FFmpeg development package.")
		endif()
		target_link_libraries(crr-ffmpeg INTERFACE
			"${FFMPEG_${component_upper}_LIBRARY}")
	endforeach()
	if(NOT FFMPEG_INCLUDE_DIR)
		message(FATAL_ERROR
			"FFmpeg headers were not found. Set FFMPEG_ROOT or CMAKE_PREFIX_PATH "
			"to an FFmpeg development package.")
	endif()
	target_include_directories(crr-ffmpeg INTERFACE "${FFMPEG_INCLUDE_DIR}")
else()
	find_package(PkgConfig REQUIRED)
	pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
		libavformat
		libavcodec
		libavutil)
	target_link_libraries(crr-ffmpeg INTERFACE PkgConfig::FFMPEG)
endif()

# libobs is supplied by the OBS SDK on Windows/macOS.  On Linux, libobs and
# headers are commonly available through distro packages.
find_path(LIBOBS_INCLUDE_DIR
	NAMES obs/obs-module.h obs-module.h
	HINTS
		"$ENV{OBS_SDK_DIR}/include"
		"$ENV{OBS_INCLUDE_DIR}"
		"${OBS_SDK_DIR}/include"
		"${OBS_SDK_DIR}/libobs"
		"$ENV{QTDIR}/include"
	PATH_SUFFIXES obs)

find_library(LIBOBS_LIBRARY
	NAMES obs libobs
	HINTS
		"$ENV{OBS_SDK_DIR}/lib"
		"$ENV{OBS_SDK_DIR}/bin/64bit"
		"$ENV{OBS_LIB_DIR}")

find_path(OBS_FRONTEND_API_INCLUDE_DIR
	NAMES obs-frontend-api.h
	HINTS
		"$ENV{OBS_FRONTEND_API_INCLUDE_DIR}"
		"${OBS_SDK_DIR}/frontend/api"
		"${LIBOBS_INCLUDE_DIR}/obs")

find_library(OBS_FRONTEND_API_LIBRARY
	NAMES obs-frontend-api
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
	if(WIN32)
		message(FATAL_ERROR
			"libobs import library not found. Set LIBOBS_LIBRARY to obs.lib.")
	else()
		# Linux distros expose libobs through pkg-config.
		pkg_check_modules(LIBOBS QUIET IMPORTED_TARGET obs libobs)
		if(NOT LIBOBS_FOUND)
			message(FATAL_ERROR
				"libobs not found. Install the OBS development package or set "
				"OBS_SDK_DIR/OBS_LIB_DIR.")
		endif()
	endif()
endif()

if(NOT OBS_FRONTEND_API_INCLUDE_DIR OR NOT OBS_FRONTEND_API_LIBRARY)
	message(FATAL_ERROR
		"OBS frontend API headers/library not found. Set "
		"OBS_FRONTEND_API_INCLUDE_DIR and OBS_FRONTEND_API_LIBRARY.")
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
	"${LIBOBS_INCLUDE_DIR}/obs"
	"${OBS_GENERATED_INCLUDE_DIR}"
	"${OBS_FRONTEND_API_INCLUDE_DIR}")
target_link_libraries(obs-continuous-replay-recorder PRIVATE Qt6::Widgets)

if(LIBOBS_LIBRARY)
	target_link_libraries(obs-continuous-replay-recorder PRIVATE
		"${LIBOBS_LIBRARY}"
		crr-ffmpeg)
else()
	target_link_libraries(obs-continuous-replay-recorder PRIVATE
		PkgConfig::LIBOBS
		crr-ffmpeg)
endif()

target_link_libraries(obs-continuous-replay-recorder PRIVATE
	"${OBS_FRONTEND_API_LIBRARY}")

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
	if(MSVC)
		target_compile_options(crr-state-tests PRIVATE /UNDEBUG)
	else()
		target_compile_options(crr-state-tests PRIVATE -UNDEBUG)
	endif()
	add_test(NAME crr-state-tests COMMAND crr-state-tests)

	find_program(FFPROBE_EXECUTABLE ffprobe)
	add_executable(crr-mux-tests
		tests/mux-tests.cpp
		src/muxer.cpp)
	target_include_directories(crr-mux-tests PRIVATE src)
	if(MSVC)
		target_compile_options(crr-mux-tests PRIVATE /UNDEBUG)
	else()
		target_compile_options(crr-mux-tests PRIVATE -UNDEBUG)
	endif()
	target_link_libraries(crr-mux-tests PRIVATE crr-ffmpeg)
	if(FFPROBE_EXECUTABLE)
		target_compile_definitions(crr-mux-tests PRIVATE
			FFPROBE_PATH="${FFPROBE_EXECUTABLE}")
	endif()
	add_test(NAME crr-mux-tests COMMAND crr-mux-tests)
endif()
