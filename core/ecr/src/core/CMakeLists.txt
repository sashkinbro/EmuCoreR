add_library(core
  types.h

  cdrom/cdrom.cpp
  cdrom/cdrom.h
  cdrom/cdrom_async_reader.cpp
  cdrom/cdrom_async_reader.h
  cdrom/libcrypt_game_codes.cpp
  cdrom/libcrypt_game_codes.h
  cdrom/mdec.cpp
  cdrom/mdec.h
  cdrom/psf_loader.cpp
  cdrom/psf_loader.h

  cpu/cpu_code_cache.cpp
  cpu/cpu_code_cache.h
  cpu/cpu_core.cpp
  cpu/cpu_core.h
  cpu/cpu_core_private.h
  cpu/cpu_types.cpp
  cpu/cpu_types.h
  cpu/gte.cpp
  cpu/gte.h
  cpu/gte_types.h
  cpu/pgxp.cpp
  cpu/pgxp.h

  cpu/recompiler/cpu_recompiler_code_generator.cpp
  cpu/recompiler/cpu_recompiler_code_generator.h
  cpu/recompiler/cpu_recompiler_code_generator_aarch64.cpp
  cpu/recompiler/cpu_recompiler_code_generator_generic.cpp
  cpu/recompiler/cpu_recompiler_register_cache.cpp
  cpu/recompiler/cpu_recompiler_register_cache.h
  cpu/recompiler/cpu_recompiler_thunks.h
  cpu/recompiler/cpu_recompiler_types.h

  gpu/gpu.cpp
  gpu/gpu.h
  gpu/gpu_backend.cpp
  gpu/gpu_backend.h
  gpu/gpu_command_thread.cpp
  gpu/gpu_command_thread.h
  gpu/gpu_commands.cpp
  gpu/gpu_types.h
  gpu/texture_replacements.cpp
  gpu/texture_replacements.h

  gpu/hw/gpu_hw.cpp
  gpu/hw/gpu_hw.h
  gpu/hw/gpu_hw_opengl.cpp
  gpu/hw/gpu_hw_opengl.h
  gpu/hw/gpu_hw_shadergen.cpp
  gpu/hw/gpu_hw_shadergen.h
  gpu/hw/gpu_hw_texture_cache.cpp
  gpu/hw/gpu_hw_texture_cache.h
  gpu/hw/gpu_hw_texture_layers.h
  gpu/hw/gpu_hw_vulkan.cpp
  gpu/hw/gpu_hw_vulkan.h
  gpu/hw/gpu_threaded.cpp
  gpu/hw/gpu_threaded.h
  gpu/hw/shader_cache_version.h
  gpu/hw/shadergen.cpp
  gpu/hw/shadergen.h

  gpu/sw/gpu_sw.cpp
  gpu/sw/gpu_sw.h
  gpu/sw/gpu_sw_backend.cpp
  gpu/sw/gpu_sw_backend.h

  input/analog_controller.cpp
  input/analog_controller.h
  input/analog_joystick.cpp
  input/analog_joystick.h
  input/controller.cpp
  input/controller.h
  input/digital_controller.cpp
  input/digital_controller.h
  input/multitap.cpp
  input/multitap.h
  input/namco_guncon.cpp
  input/namco_guncon.h
  input/negcon.cpp
  input/negcon.h
  input/negcon_rumble.cpp
  input/negcon_rumble.h
  input/pad.cpp
  input/pad.h
  input/playstation_mouse.cpp
  input/playstation_mouse.h

  spu/spu.cpp
  spu/spu.h
  spu/spu_thread.cpp
  spu/spu_thread.h

  system/bios.cpp
  system/bios.h
  system/bus.cpp
  system/bus.h
  system/cheats.cpp
  system/cheats.h
  system/debug_stats.cpp
  system/debug_stats.h
  system/dma.cpp
  system/dma.h
  system/host_display.cpp
  system/host_display.h
  system/host_interface.cpp
  system/host_interface.h
  system/host_interface_progress_callback.cpp
  system/host_interface_progress_callback.h
  system/interrupt_controller.cpp
  system/interrupt_controller.h
  system/memory_card.cpp
  system/memory_card.h
  system/memory_card_image.cpp
  system/memory_card_image.h
  system/resources.cpp
  system/resources.h
  system/save_state_version.h
  system/settings.cpp
  system/settings.h
  system/sio.cpp
  system/sio.h
  system/system.cpp
  system/system.h
  system/timers.cpp
  system/timers.h
  system/timing_event.cpp
  system/timing_event.h
)

target_include_directories(core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/..")
target_link_libraries(core PUBLIC Threads::Threads common miniz libecr-common vulkan-loader vixl)
target_link_libraries(core PRIVATE glad openbios stb xxhash EGL)
