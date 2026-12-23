option(MINIZ_ARCHIVE_APIS "Enable miniz's ZIP file API" OFF)
option(MINIZ_DEFLATE_APIS "Enable miniz's compression API" OFF)
option(MINIZ_STDIO "Enable miniz's usage of file IO APIs" OFF)
option(MINIZ_TIME "Enable miniz's usage of time APIs" OFF)

add_library(miniz STATIC
  miniz.c
  miniz.h
)

set_target_properties(miniz PROPERTIES POSITION_INDEPENDENT_CODE ON)

# EmuCoreR: miniz only knows x86 as a processor that reads unaligned words, and has its fast compressor for nothing else.
# Save states take a third of the time with it. The reads go through memcpy.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
  target_compile_definitions(miniz PUBLIC MINIZ_USE_UNALIGNED_LOADS_AND_STORES=1 MINIZ_UNALIGNED_USE_MEMCPY)
endif()

if(NOT MINIZ_ARCHIVE_APIS)
  target_compile_definitions(miniz PUBLIC MINIZ_NO_ARCHIVE_APIS)
endif()

if(NOT MINIZ_DEFLATE_APIS)
  target_compile_definitions(miniz PUBLIC MINIZ_NO_DEFLATE_APIS)
endif()

if(NOT MINIZ_STDIO)
  target_compile_definitions(miniz PUBLIC MINIZ_NO_STDIO)
endif()

if(NOT MINIZ_TIME)
  target_compile_definitions(miniz PUBLIC MINIZ_NO_TIME)
endif()
