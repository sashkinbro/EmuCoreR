cmake_minimum_required(VERSION 3.10)
project(ecr C CXX)

# The core is built for Android arm64-v8a only.
if(NOT ANDROID OR NOT CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
  message(FATAL_ERROR "ECR builds for Android arm64-v8a only (got ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_PROCESSOR})")
endif()

# Force PIC when compiling an ECR core.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Set _DEBUG macro for Debug builds.
set(CMAKE_C_FLAGS_DEBUG "${CMAKE_C_FLAGS_DEBUG} -D_DEBUG")
set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -D_DEBUG")

option(ECR_ENABLE_LTO "Enable ThinLTO for ECR core targets" ON)
if(ECR_ENABLE_LTO)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -flto=thin")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -flto=thin")
  set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -flto=thin")
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -flto=thin")
endif()

# Release builds are optimized for what games do. tools/pgo/README.md tells how the profile is made. Debug builds, and other
# versions of the compiler that couldn't read it, do without.
set(ECR_PROFILE "${CMAKE_CURRENT_SOURCE_DIR}/tools/pgo/ecr.profdata")
option(ECR_PROFILE_GENERATE "Build a core that writes a profile" OFF)
if(ECR_PROFILE_GENERATE)
  add_compile_options(-fprofile-generate -fprofile-update=atomic "SHELL:-mllvm -static-func-full-module-prefix=false")
  add_link_options(-fprofile-generate)
elseif(NOT CMAKE_BUILD_TYPE STREQUAL "Debug" AND EXISTS "${ECR_PROFILE}" AND
       CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 21)
  add_compile_options("-fprofile-use=${ECR_PROFILE}" "SHELL:-mllvm -static-func-full-module-prefix=false"
                      -Wno-profile-instr-out-of-date -Wno-profile-instr-unprofiled -Wno-backend-plugin)
  # Another profile means another core, but a compiler option names only the file.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${ECR_PROFILE}")
  file(MD5 "${ECR_PROFILE}" ECR_PROFILE_HASH)
  add_compile_definitions("ECR_PROFILE_HASH=${ECR_PROFILE_HASH}")
endif()

# Default symbol visibility to hidden, that way we don't go through the PLT for intra-library calls.
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wno-switch")
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wno-switch")

# __FILE__ without the folders of the computer that built the core.
add_compile_options("-fmacro-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}/=")

# Enable threads everywhere.
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)

# Recursively include the source tree.
add_subdirectory(dep)
add_subdirectory(src)
