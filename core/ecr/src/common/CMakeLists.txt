add_library(common
  types.h

  cd_image/cd_image.cpp
  cd_image/cd_image.h
  cd_image/cd_image_bin.cpp
  cd_image/cd_image_chd.cpp
  cd_image/cd_image_cue.cpp
  cd_image/cd_image_ecm.cpp
  cd_image/cd_image_m3u.cpp
  cd_image/cd_image_mds.cpp
  cd_image/cd_image_memory.cpp
  cd_image/cd_image_pbp.cpp
  cd_image/cd_image_ppf.cpp
  cd_image/cd_subchannel_replacement.cpp
  cd_image/cd_subchannel_replacement.h
  cd_image/cd_xa.cpp
  cd_image/cd_xa.h
  cd_image/cue_parser.cpp
  cd_image/cue_parser.h
  cd_image/iso_reader.cpp
  cd_image/iso_reader.h
  cd_image/pbp_types.h

  gl/program.cpp
  gl/program.h
  gl/shader_cache.cpp
  gl/shader_cache.h
  gl/stream_buffer.cpp
  gl/stream_buffer.h
  gl/texture.cpp
  gl/texture.h

  io/byte_stream.cpp
  io/byte_stream.h
  io/file_system.cpp
  io/file_system.h
  io/state_wrapper.cpp
  io/state_wrapper.h

  memory/jit_code_buffer.cpp
  memory/jit_code_buffer.h
  memory/memory_arena.cpp
  memory/memory_arena.h
  memory/page_fault_handler.cpp
  memory/page_fault_handler.h

  thread/event.cpp
  thread/event.h
  thread/thread_priority.h

  util/align.h
  util/bitfield.h
  util/bitutils.h
  util/dimensional_array.h
  util/error.cpp
  util/error.h
  util/fifo_queue.h
  util/hash_combine.h
  util/heap_array.h
  util/image.cpp
  util/image.h
  util/log.cpp
  util/log.h
  util/make_array.h
  util/md5_digest.cpp
  util/md5_digest.h
  util/progress_callback.cpp
  util/progress_callback.h
  util/rectangle.h
  util/string.cpp
  util/string.h
  util/string_util.cpp
  util/string_util.h
  util/timer.cpp
  util/timer.h
  util/window_info.h

  vulkan/builders.cpp
  vulkan/builders.h
  vulkan/context.cpp
  vulkan/context.h
  vulkan/embedded_shaders.cpp
  vulkan/embedded_shaders.h
  vulkan/shader_cache.cpp
  vulkan/shader_cache.h
  vulkan/staging_buffer.cpp
  vulkan/staging_buffer.h
  vulkan/staging_texture.cpp
  vulkan/staging_texture.h
  vulkan/stream_buffer.cpp
  vulkan/stream_buffer.h
  vulkan/texture.cpp
  vulkan/texture.h
  vulkan/util.cpp
  vulkan/util.h
)

target_include_directories(common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_include_directories(common PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/../../dep/libecr-common/include")
target_link_libraries(common PRIVATE glad stb Threads::Threads chdr-static vulkan-loader miniz xxhash log)
