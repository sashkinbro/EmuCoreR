# librashader delivers RetroArch (.slangp) shader chains for the frontend
# post-process path.
#
# librashader is a RUST project, so it is fetched at configure time at a pinned
# commit and cargo-built for the Android ABI being built. Nothing lands in git.
# Its C-ABI crate is a leaf crate, so it must be built from its own manifest.
#
# RUST IS OPTIONAL: without cargo the target is not created and the frontend
# falls back to its built-in effect approximation.

set(LIBRASHADER_PIN "87e8a97b50516d997defeaa168173dcd185d4022"
    CACHE STRING "Pinned librashader commit.")

find_program(CARGO_EXECUTABLE cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{HOME}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
if(NOT CARGO_EXECUTABLE)
    message(STATUS "librashader: cargo not found -> RetroArch shader chains DISABLED.")
    set(EMUCORER_HAVE_LIBRASHADER OFF PARENT_SCOPE)
    return()
endif()

if(ANDROID_ABI STREQUAL "arm64-v8a")
    set(_lrs_rust_target "aarch64-linux-android")
elseif(ANDROID_ABI STREQUAL "armeabi-v7a")
    set(_lrs_rust_target "armv7-linux-androideabi")
elseif(ANDROID_ABI STREQUAL "x86_64")
    set(_lrs_rust_target "x86_64-linux-android")
elseif(ANDROID_ABI STREQUAL "x86")
    set(_lrs_rust_target "i686-linux-android")
else()
    message(STATUS "librashader: unmapped ANDROID_ABI '${ANDROID_ABI}' -> DISABLED.")
    set(EMUCORER_HAVE_LIBRASHADER OFF PARENT_SCOPE)
    return()
endif()

if(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
    set(_lrs_host_tag "darwin-x86_64")
elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Linux")
    set(_lrs_host_tag "linux-x86_64")
else()
    set(_lrs_host_tag "windows-x86_64")
endif()
set(_lrs_ndk "${CMAKE_ANDROID_NDK}")
if(NOT _lrs_ndk)
    set(_lrs_ndk "$ENV{ANDROID_NDK_HOME}")
endif()
set(_lrs_tc "${_lrs_ndk}/toolchains/llvm/prebuilt/${_lrs_host_tag}")

set(_lrs_api "${ANDROID_PLATFORM}")
string(REGEX REPLACE "^android-" "" _lrs_api "${_lrs_api}")
if(NOT _lrs_api)
    set(_lrs_api 26)
endif()

set(_lrs_cc "${_lrs_tc}/bin/${_lrs_rust_target}${_lrs_api}-clang")
if(_lrs_rust_target STREQUAL "armv7-linux-androideabi")
    set(_lrs_cc "${_lrs_tc}/bin/armv7a-linux-androideabi${_lrs_api}-clang")
endif()
set(_lrs_cxx "${_lrs_cc}++")

if(CMAKE_HOST_WIN32)
    if(EXISTS "${_lrs_cc}.cmd")
        set(_lrs_cc "${_lrs_cc}.cmd")
    endif()
    if(EXISTS "${_lrs_cxx}.cmd")
        set(_lrs_cxx "${_lrs_cxx}.cmd")
    endif()
endif()

if(NOT EXISTS "${_lrs_cc}")
    message(STATUS "librashader: no NDK clang at ${_lrs_cc} -> DISABLED.")
    set(EMUCORER_HAVE_LIBRASHADER OFF PARENT_SCOPE)
    return()
endif()

string(TOUPPER "${_lrs_rust_target}" _lrs_target_upper)
string(REPLACE "-" "_" _lrs_target_upper "${_lrs_target_upper}")
string(REPLACE "-" "_" _lrs_target_under "${_lrs_rust_target}")

# Cargo also compiles build scripts and proc-macros for the Windows host. The
# MSVC host toolchain needs Visual Studio's link.exe, which is missing on
# machines without the C++ workload. The GNU host toolchain needs MinGW's
# dlltool and linker, which Android Studio does not normally put on PATH.
set(_lrs_cargo_command "${CARGO_EXECUTABLE}")
set(_lrs_cargo_env_args)
if(CMAKE_HOST_WIN32)
    find_program(RUSTUP_EXECUTABLE rustup HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{HOME}/.cargo/bin" "$ENV{CARGO_HOME}/bin")
    if(RUSTUP_EXECUTABLE)
        execute_process(
            COMMAND "${RUSTUP_EXECUTABLE}" toolchain list
            OUTPUT_VARIABLE _lrs_toolchains
            ERROR_QUIET
        )
        string(REGEX MATCH "[A-Za-z0-9._-]+-x86_64-pc-windows-gnu" _lrs_gnu_toolchain "${_lrs_toolchains}")
        if(_lrs_gnu_toolchain)
            execute_process(
                COMMAND "${RUSTUP_EXECUTABLE}" target list --installed --toolchain "${_lrs_gnu_toolchain}"
                OUTPUT_VARIABLE _lrs_gnu_targets
                ERROR_QUIET
            )
            string(FIND "${_lrs_gnu_targets}" "${_lrs_rust_target}" _lrs_gnu_target_index)
            if(NOT _lrs_gnu_target_index EQUAL -1)
                find_program(_lrs_dlltool NAMES dlltool HINTS
                    "$ENV{MINGW_PREFIX}/bin" "$ENV{MSYSTEM_PREFIX}/bin"
                    "C:/msys64/ucrt64/bin" "C:/msys64/mingw64/bin")
                if(_lrs_dlltool)
                    get_filename_component(_lrs_mingw_bin "${_lrs_dlltool}" DIRECTORY)
                    find_program(_lrs_mingw_linker NAMES gcc x86_64-w64-mingw32-gcc
                        PATHS "${_lrs_mingw_bin}" NO_DEFAULT_PATH)
                    if(_lrs_mingw_linker)
                        set(_lrs_cargo_command "${RUSTUP_EXECUTABLE}" run "${_lrs_gnu_toolchain}" cargo)
                        set(_lrs_cargo_env_args --modify "PATH=path_list_prepend:${_lrs_mingw_bin}")
                        message(STATUS "librashader: cargo host toolchain -> ${_lrs_gnu_toolchain} (${_lrs_mingw_bin})")
                    endif()
                endif()
            endif()
        endif()
    endif()
endif()

include(FetchContent)
FetchContent_Declare(librashader_src
    GIT_REPOSITORY https://github.com/SnowflakePowered/librashader.git
    GIT_TAG        ${LIBRASHADER_PIN}
    SOURCE_SUBDIR  cmake-does-not-exist
)
FetchContent_MakeAvailable(librashader_src)

# The pinned librashader GL backend always binds mipmapped samplers, so any
# texture with a single mip level is mipmap incomplete and strict GLES drivers
# (Adreno) sample it as black - the whole chain then outputs nothing. Replace
# the two GL runtime files with the patched copies in ./patched that bind a
# non-mipmapped sampler for level-less textures. Keep them in sync with the pin.
set(_lrs_gl_src "${librashader_src_SOURCE_DIR}/librashader-runtime-gl/src")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/patched/samplers.rs"
    "${CMAKE_CURRENT_SOURCE_DIR}/patched/gl3_texture_bind.rs"
    "${CMAKE_CURRENT_SOURCE_DIR}/patched/gl3_framebuffer_copy.rs")
execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/patched/samplers.rs" "${_lrs_gl_src}/samplers.rs")
execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/patched/gl3_texture_bind.rs"
    "${_lrs_gl_src}/gl/gl3/texture_bind.rs")
execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different
    "${CMAKE_CURRENT_SOURCE_DIR}/patched/gl3_framebuffer_copy.rs"
    "${_lrs_gl_src}/gl/gl3/framebuffer_copy.rs")
# Replace only the history-copy method in the pinned runtime. Preserve its
# allocation and framebuffer lifetime code, and keep repeated configure safe.
set(_lrs_framebuffer "${_lrs_gl_src}/gl/gl3/framebuffer.rs")
file(READ "${_lrs_framebuffer}" _lrs_framebuffer_source)
string(FIND "${_lrs_framebuffer_source}" "    fn copy_from(" _lrs_copy_begin)
string(FIND "${_lrs_framebuffer_source}" "    fn init(" _lrs_copy_end)
if(_lrs_copy_begin LESS 0 OR _lrs_copy_end LESS _lrs_copy_begin)
    message(FATAL_ERROR "librashader: history-copy patch does not match the pinned runtime")
endif()
string(SUBSTRING "${_lrs_framebuffer_source}" 0 ${_lrs_copy_begin} _lrs_framebuffer_prefix)
string(SUBSTRING "${_lrs_framebuffer_source}" ${_lrs_copy_end} -1 _lrs_framebuffer_suffix)
set(_lrs_framebuffer_source "${_lrs_framebuffer_prefix}    fn copy_from(fb: &mut GLFramebuffer, image: &GLImage) -> Result<()> {\n        copy_history_framebuffer(fb, image)\n    }\n${_lrs_framebuffer_suffix}")
string(FIND "${_lrs_framebuffer_source}" "include!(\"framebuffer_copy.rs\");" _lrs_copy_include)
if(_lrs_copy_include LESS 0)
    string(APPEND _lrs_framebuffer_source "\ninclude!(\"framebuffer_copy.rs\");\n")
endif()
file(WRITE "${_lrs_framebuffer}" "${_lrs_framebuffer_source}")
# The profile "optimized" of the library is its release with LTO over all crates.
set(_lrs_out_dir "${CMAKE_CURRENT_BINARY_DIR}/cargo")
set(_lrs_lib "${_lrs_out_dir}/${_lrs_rust_target}/optimized/liblibrashader_capi.so")

# The messages of the library name source files. Without this they carry the folders of the computer that built it.
# The encoded form of the flags is split at the unit separator, so a folder may have spaces.
if(DEFINED ENV{CARGO_HOME})
    file(TO_NATIVE_PATH "$ENV{CARGO_HOME}" _lrs_cargo_home)
elseif(CMAKE_HOST_WIN32)
    file(TO_NATIVE_PATH "$ENV{USERPROFILE}/.cargo" _lrs_cargo_home)
else()
    set(_lrs_cargo_home "$ENV{HOME}/.cargo")
endif()
file(TO_NATIVE_PATH "${librashader_src_SOURCE_DIR}" _lrs_native_src)
string(ASCII 31 _lrs_sep)
string(JOIN "${_lrs_sep}" _lrs_rustflags
    "-C" "link-arg=-Wl,-soname,liblibrashader_capi.so"
    "--remap-path-prefix=${_lrs_cargo_home}=cargo"
    "--remap-path-prefix=${_lrs_native_src}=librashader")

add_custom_command(
    OUTPUT "${_lrs_lib}"
    COMMAND ${CMAKE_COMMAND} -E env
        ${_lrs_cargo_env_args}
        "CARGO_TARGET_${_lrs_target_upper}_LINKER=${_lrs_cc}"
        "CC_${_lrs_target_under}=${_lrs_cc}"
        "CXX_${_lrs_target_under}=${_lrs_cxx}"
        "AR_${_lrs_target_under}=${_lrs_tc}/bin/llvm-ar"
        "RANLIB_${_lrs_target_under}=${_lrs_tc}/bin/llvm-ranlib"
        "CARGO_ENCODED_RUSTFLAGS=${_lrs_rustflags}"
        ${_lrs_cargo_command} build --profile optimized
            --manifest-path "${librashader_src_SOURCE_DIR}/librashader-capi/Cargo.toml"
            --target ${_lrs_rust_target}
            --target-dir "${_lrs_out_dir}"
            --no-default-features
            --features runtime-vulkan,runtime-opengl
    WORKING_DIRECTORY "${librashader_src_SOURCE_DIR}"
    COMMENT "librashader: cargo build (${_lrs_rust_target}, vulkan+opengl)"
    DEPENDS
        "${CMAKE_CURRENT_LIST_FILE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/patched/samplers.rs"
        "${CMAKE_CURRENT_SOURCE_DIR}/patched/gl3_texture_bind.rs"
        "${CMAKE_CURRENT_SOURCE_DIR}/patched/gl3_framebuffer_copy.rs"
    VERBATIM
)
add_custom_target(librashader_cargo DEPENDS "${_lrs_lib}")

# AGP only packages .so files CMake emits into the per-ABI library output dir.
if(CMAKE_LIBRARY_OUTPUT_DIRECTORY)
    add_custom_command(TARGET librashader_cargo POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_lrs_lib}" "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/"
        COMMENT "librashader: staging liblibrashader_capi.so for packaging"
        VERBATIM
    )
endif()

add_library(librashader SHARED IMPORTED GLOBAL)
set_target_properties(librashader PROPERTIES IMPORTED_LOCATION "${_lrs_lib}")
target_include_directories(librashader INTERFACE "${librashader_src_SOURCE_DIR}/include")
target_compile_definitions(librashader INTERFACE LIBRA_RUNTIME_VULKAN=1 LIBRA_RUNTIME_OPENGL=1)
add_dependencies(librashader librashader_cargo)

set(EMUCORER_HAVE_LIBRASHADER ON PARENT_SCOPE)
message(STATUS "librashader: ENABLED (${_lrs_rust_target}, api ${_lrs_api}, vulkan+opengl)")
