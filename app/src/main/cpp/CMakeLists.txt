cmake_minimum_required(VERSION 3.22)
project(flydroid C)

set(CMAKE_C_STANDARD 11)
set(NATIVE ${CMAKE_CURRENT_SOURCE_DIR}/../../../../native)
set(XZ ${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party/xz-embedded)
set(BZ ${CMAKE_CURRENT_SOURCE_DIR}/../../../../third_party/bzip2)

add_library(flydroid SHARED
    ${NATIVE}/jni.c
    ${NATIVE}/fd_archive.c
    ${NATIVE}/fd_erofs.c
    ${NATIVE}/fd_ext4.c
    ${NATIVE}/fd_lz4.c
    ${NATIVE}/fd_fs.c
    ${NATIVE}/fd_boot.c
    ${NATIVE}/fd_apex.c
    ${NATIVE}/fd_props.c
    ${NATIVE}/fd_display.c
    ${XZ}/linux/lib/xz/xz_crc32.c
    ${XZ}/linux/lib/xz/xz_dec_stream.c
    ${XZ}/linux/lib/xz/xz_dec_lzma2.c
    ${BZ}/bzlib.c
    ${BZ}/decompress.c
    ${BZ}/huffman.c
    ${BZ}/crctable.c
    ${BZ}/randtable.c
    ${BZ}/compress_stub.c
)
target_include_directories(flydroid PRIVATE
    ${NATIVE}
    ${XZ}/userspace
    ${XZ}/linux/include/linux
    ${XZ}/linux/lib/xz
    ${BZ}
)
target_link_libraries(flydroid z log)
target_compile_options(flydroid PRIVATE -O2 -Wall)

add_library(fd_hook SHARED
    ${NATIVE}/fd_hook.c
    ${NATIVE}/fd_binder.c
    ${NATIVE}/fd_props.c
)
target_include_directories(fd_hook PRIVATE ${NATIVE})
target_link_libraries(fd_hook dl)
target_compile_options(fd_hook PRIVATE -O2 -Wall)

add_executable(fd_rt
    ${NATIVE}/fd_rt.c
    ${NATIVE}/fd_binder.c
    ${NATIVE}/fd_props.c
    ${NATIVE}/fd_display.c
)
target_include_directories(fd_rt PRIVATE ${NATIVE})
target_link_libraries(fd_rt log)
target_compile_options(fd_rt PRIVATE -O2 -Wall)
target_link_options(fd_rt PRIVATE -rdynamic)
set_target_properties(fd_rt PROPERTIES
    OUTPUT_NAME fd_rt
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}
)
add_custom_command(TARGET fd_rt POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:fd_rt> ${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/libfd_rt.so
)
