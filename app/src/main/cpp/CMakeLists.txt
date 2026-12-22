# SPDX-FileCopyrightText: 2026 SBRO
# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.22)
project(EmuCoreRAndroid LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# A third of the processor compiles, the rest stays for whoever works on the computer: a full
# build of both cores with everything at once has frozen it. Other counts: EMUCORER_NATIVE_JOBS.
cmake_host_system_information(RESULT EMUCORER_HOST_CORES QUERY NUMBER_OF_LOGICAL_CORES)
math(EXPR EMUCORER_DEFAULT_JOBS "(${EMUCORER_HOST_CORES} + 2) / 3")
set(EMUCORER_NATIVE_JOBS "${EMUCORER_DEFAULT_JOBS}" CACHE STRING "How many files are compiled at the same time")
set_property(GLOBAL PROPERTY JOB_POOLS emucorer_compile=${EMUCORER_NATIVE_JOBS} emucorer_link=1)
set(CMAKE_JOB_POOL_COMPILE emucorer_compile)
set(CMAKE_JOB_POOL_LINK emucorer_link)

# Android ships devices with 4 KiB and 16 KiB host pages. The host page size is baked
# into the ECR fastmem and code cache, so the whole core is compiled twice and
# the app loads the variant matching the runtime page size.
set(EMUCORER_HOST_PAGE_SIZE "4096" CACHE STRING "Android runtime page size expected by the emulator core")
set(EMUCORER_NATIVE_LIBRARY_NAME "emucorer_jni" CACHE STRING "Output name of the Android emulator core library")
if(NOT EMUCORER_HOST_PAGE_SIZE MATCHES "^(4096|16384)$")
    message(FATAL_ERROR "EMUCORER_HOST_PAGE_SIZE must be 4096 or 16384")
endif()
if(NOT EMUCORER_NATIVE_LIBRARY_NAME MATCHES "^[A-Za-z0-9_]+$")
    message(FATAL_ERROR "EMUCORER_NATIVE_LIBRARY_NAME contains unsupported characters")
endif()
add_compile_definitions(ECR_HOST_PAGE_SIZE=${EMUCORER_HOST_PAGE_SIZE})

# Google Play requires 16 KiB page size support: keep every ELF load segment aligned
# even when a toolchain default changes.
add_link_options("-Wl,-z,max-page-size=16384" "-Wl,-z,common-page-size=16384")

# Enable ThinLTO across the Android JNI bridge and core dependencies.
option(EMUCORER_ENABLE_LTO "Enable ThinLTO for Android native targets" ON)
if(EMUCORER_ENABLE_LTO AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    add_compile_options("-flto=thin")
    add_link_options("-flto=thin" "-Wl,--thinlto-jobs=${EMUCORER_NATIVE_JOBS}")
endif()

# Discord Social SDK is an optional local build input used by the isolated
# :discord helper process. When absent, emucorer_discord is not built and the
# integration reports unavailable.
if(NOT DISCORD_SDK_DIR AND DEFINED ENV{DISCORD_SDK_DIR})
    set(DISCORD_SDK_DIR "$ENV{DISCORD_SDK_DIR}")
endif()
set(DISCORD_SDK_SO "${DISCORD_SDK_DIR}/${ANDROID_ABI}/libdiscord_partner_sdk.so")
set(DISCORD_SDK_INCLUDE "${DISCORD_SDK_DIR}/include")
if(DISCORD_SDK_DIR AND EXISTS "${DISCORD_SDK_SO}" AND EXISTS "${DISCORD_SDK_INCLUDE}/discordpp.h")
    add_library(discord_partner_sdk SHARED IMPORTED)
    set_target_properties(discord_partner_sdk PROPERTIES
        IMPORTED_LOCATION "${DISCORD_SDK_SO}"
        INTERFACE_INCLUDE_DIRECTORIES "${DISCORD_SDK_INCLUDE}")
    add_library(emucorer_discord SHARED discord_bridge.cpp)
    target_link_libraries(emucorer_discord PRIVATE discord_partner_sdk log)
    set_target_properties(emucorer_discord PROPERTIES OUTPUT_NAME "emucorer_discord")
    message(STATUS "Discord Social SDK enabled: ${DISCORD_SDK_SO}")
else()
    message(STATUS "Discord Social SDK unavailable; Discord integration will report unavailable")
endif()

# -----------------------------------------------------------------------------
# ECR PlayStation 1 (libecr) core (derived from SwanStation, in-tree deps).
# -----------------------------------------------------------------------------
set(ECR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../core/ecr")
set(ECR_BIN_DIR "${CMAKE_BINARY_DIR}/ecr")
add_subdirectory("${ECR_DIR}" "${ECR_BIN_DIR}")

# The host page size is compiled into the core itself, so the 16 KiB build needs
# its own copy of the core library. Both copies are packaged together, which
# means they must have distinct SONAMEs.
if(EMUCORER_HOST_PAGE_SIZE STREQUAL "16384" AND TARGET libecr)
    set_target_properties(libecr PROPERTIES
        OUTPUT_NAME "libecr_android_16k")
endif()

# RetroAchievements client (rcheevos), driven by the Android frontend.
set(RCHEEVOS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party/rcheevos")
add_subdirectory("${RCHEEVOS_DIR}" "${CMAKE_BINARY_DIR}/rcheevos")
target_include_directories(rcheevos PRIVATE
    "${ECR_DIR}/dep/libecr-common/include"
)

# JNI bridge that drives the core through the libecr frontend API.
add_subdirectory(third_party/archive)
add_library(emucorer_jni SHARED
    native_bridge.cpp
    archive_disc.cpp
    achievements_bridge.cpp
    native_crash_handler.cpp
    shader_chain.cpp
    vulkan_frontend.cpp
    android_adpf.cpp
    audio_output.cpp
    window_frame_rate.cpp
)

target_include_directories(emucorer_jni PRIVATE
    "${ECR_DIR}/dep/libecr-common/include"
    "${ECR_DIR}/src"
    "${RCHEEVOS_DIR}/src"
)

find_library(VULKAN_LIBRARY vulkan)

set(EMUCORER_HAVE_LIBRASHADER OFF)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/librashader/CMakeLists.txt")
    add_subdirectory("third_party/librashader" "${CMAKE_BINARY_DIR}/librashader")
endif()

target_link_libraries(emucorer_jni PRIVATE
    libecr
    rcheevos
    android
    log
    aaudio
    EGL
    GLESv3
    archive_static
    ${VULKAN_LIBRARY}
)

if(TARGET librashader)
    target_link_libraries(emucorer_jni PRIVATE librashader)
    target_compile_definitions(emucorer_jni PRIVATE EMUCORER_HAVE_LIBRASHADER=1)
endif()

target_compile_options(emucorer_jni PRIVATE
    -Wall -Wextra
    $<$<NOT:$<CONFIG:Debug>>:-O3>
)

set_target_properties(emucorer_jni PROPERTIES
    CXX_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON
)

set_target_properties(emucorer_jni PROPERTIES OUTPUT_NAME "${EMUCORER_NATIVE_LIBRARY_NAME}")
