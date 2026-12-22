set(SRCS
	include/vulkan_entry_points.h
	include/vulkan_loader.h
	include/vulkan/vulkan_android.h
	include/vulkan/vulkan.h
	include/vulkan/vulkan_core.h
	include/vulkan/vk_platform.h
	src/vulkan_loader.cpp
)

add_library(vulkan-loader ${SRCS})
target_include_directories(vulkan-loader PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(vulkan-loader PRIVATE ${CMAKE_DL_LIBS})
