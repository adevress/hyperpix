# imagekit: the internal single-threaded image codec toolkit.
#
# It turns JPEG / PNG / WebP / HEIC inputs into lossy-WebP thumbnails and
# previews. Decoding is memory-safe (Wuffs for JPEG/PNG, libwebp for WebP, a
# hand-written ISO-BMFF container parser plus libde265 for HEIC). It performs no
# application I/O of its own and owns no threads: the caller feeds it a memory
# span (or a streamed DecodeSession fed in bounded chunks) and gets the derived
# WebP payloads back.
#
# The full decoded frame is staged in a TMPDIR-backed scratch file (mmap), so
# the process never keeps a full-resolution bitmap in RAM.
add_library(imagekit SHARED
  src/derive.cpp
  src/detect.cpp
  src/disk_buffer.cpp
  src/downscale.cpp
  src/encode_webp.cpp
  src/decode_wuffs.cpp
  src/decode_webp.cpp
  src/decode_heic.cpp
  src/stream.cpp
  src/demo.cpp
  src/exif.cpp
)
add_library(imagekit::imagekit ALIAS imagekit)

target_include_directories(imagekit
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(imagekit
  PUBLIC
    hyperpix_ext::wuffs
    hyperpix_ext::libwebp
    hyperpix_ext::libde265
)
target_compile_options(imagekit PRIVATE ${HYPERPIX_FLAGS})
set_target_properties(imagekit PROPERTIES
  VERSION ${PROJECT_VERSION}
  SOVERSION ${PROJECT_VERSION_MAJOR}
)
install(TARGETS imagekit LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
