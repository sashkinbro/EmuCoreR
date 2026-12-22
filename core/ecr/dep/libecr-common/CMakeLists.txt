set(SRCS
	${CMAKE_CURRENT_SOURCE_DIR}/compat/compat_strl.c
	${CMAKE_CURRENT_SOURCE_DIR}/file/file_path.c
	${CMAKE_CURRENT_SOURCE_DIR}/file/file_path_io.c
	${CMAKE_CURRENT_SOURCE_DIR}/file/retro_dirent.c
	${CMAKE_CURRENT_SOURCE_DIR}/encodings/encoding_utf.c
	${CMAKE_CURRENT_SOURCE_DIR}/formats/data_transfer.c
	${CMAKE_CURRENT_SOURCE_DIR}/memmap/memmap.c
	${CMAKE_CURRENT_SOURCE_DIR}/streams/file_stream.c
	${CMAKE_CURRENT_SOURCE_DIR}/time/rtime.c
	${CMAKE_CURRENT_SOURCE_DIR}/vfs/vfs_implementation.c
	${CMAKE_CURRENT_SOURCE_DIR}/vfs/vfs_hybrid.c
)

add_library(libecr-common ${SRCS})

# File mapping backs RETRO_VFS_FILE_ACCESS_HINT_FREQUENT_ACCESS (and
# filestream_get_mapped_ptr).
target_compile_definitions(libecr-common PRIVATE HAVE_MMAP)

target_include_directories(libecr-common PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include/")
target_include_directories(libecr-common INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include/")
