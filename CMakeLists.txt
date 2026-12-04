cmake_minimum_required(VERSION 3.22)
project(hyperpix VERSION 0.1.0 LANGUAGES CXX)

include(CTest)
include(FetchContent)

option(HYPERPIX_LTO_OPT "Enable LTO" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(ROCKSDB REQUIRED rocksdb)
pkg_check_modules(EXIF REQUIRED libexif)
pkg_check_modules(WEBP REQUIRED libwebp)

# kiwaii (and transitively dojio) from the sibling checkout when present;
# otherwise the pinned upstream repositories are fetched.
if(EXISTS "${PROJECT_SOURCE_DIR}/../kiwaii/CMakeLists.txt")
  set(FETCHCONTENT_SOURCE_DIR_KIWAII "${PROJECT_SOURCE_DIR}/../kiwaii" CACHE PATH "kiwaii source tree" FORCE)
  set(FETCHCONTENT_SOURCE_DIR_DOJIO "${PROJECT_SOURCE_DIR}/../dojio" CACHE PATH "dojio source tree" FORCE)
endif()

# cxxopts for the CLI. dojio/kiwaii already fetch it, so reuse that target when
# present and fall back to a fetch (with an offline source override).
if(NOT TARGET cxxopts::cxxopts)
  set(CXXOPTS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(CXXOPTS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(CXXOPTS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  if(EXISTS "${PROJECT_SOURCE_DIR}/../dojio/build-agent/_deps/cxxopts-src/CMakeLists.txt")
    set(FETCHCONTENT_SOURCE_DIR_CXXOPTS "${PROJECT_SOURCE_DIR}/../dojio/build-agent/_deps/cxxopts-src" CACHE PATH "cxxopts source tree" FORCE)
  endif()
  FetchContent_Declare(cxxopts
    GIT_REPOSITORY https://github.com/jarro2783/cxxopts.git
    GIT_TAG v3.2.1
    GIT_SHALLOW TRUE
  )
  FetchContent_MakeAvailable(cxxopts)
endif()

set(KIWAII_LTO_OPT OFF CACHE BOOL "disable LTO for kiwaii" FORCE)
FetchContent_Declare(kiwaii
  GIT_REPOSITORY "https://github.com/adevress/kiwaii.git"
  GIT_TAG main
)
FetchContent_MakeAvailable(kiwaii)

option(HYPERPIX_SANITIZER "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)

list(APPEND HYPERPIX_FLAGS
  -Wall -Wextra -Wno-missing-field-initializers -Wformat-security -Wshadow
  -fno-omit-frame-pointer -fwrapv
)

if(HYPERPIX_SANITIZER)
  list(APPEND HYPERPIX_FLAGS -fsanitize=address,undefined -fno-sanitize-recover=all)
  list(APPEND HYPERPIX_LINK_FLAGS -fsanitize=address,undefined)
endif()

add_library(hyperpix_core STATIC
  src/config.cpp
  src/cli.cpp
  src/file_io.cpp
  src/util.cpp
  src/crypto.cpp
  src/models.cpp
  src/db.cpp
  src/library.cpp
  src/imaging.cpp
  src/render.cpp
  src/runtime.cpp
  src/app.cpp
)
target_include_directories(hyperpix_core PUBLIC src vendor)
target_link_libraries(hyperpix_core PUBLIC kiwaii fmt::fmt OpenSSL::SSL OpenSSL::Crypto ZLIB::ZLIB
  ${ROCKSDB_LIBRARIES} ${EXIF_LIBRARIES} ${WEBP_LIBRARIES} Threads::Threads
  PRIVATE cxxopts::cxxopts)
target_include_directories(hyperpix_core PUBLIC ${ROCKSDB_INCLUDE_DIRS} ${EXIF_INCLUDE_DIRS} ${WEBP_INCLUDE_DIRS})
target_link_directories(hyperpix_core PUBLIC ${ROCKSDB_LIBRARY_DIRS} ${EXIF_LIBRARY_DIRS} ${WEBP_LIBRARY_DIRS})
target_compile_options(hyperpix_core PRIVATE ${HYPERPIX_FLAGS})
target_link_options(hyperpix_core PUBLIC ${HYPERPIX_LINK_FLAGS})

# Embedded frontend assets (pulled into render.cpp with #embed). Tracked as
# sources so editing a css/js/svg file triggers a rebuild.
set(HYPERPIX_EMBED_ASSETS
  ${PROJECT_SOURCE_DIR}/embed/app.css
  ${PROJECT_SOURCE_DIR}/embed/app.js
  ${PROJECT_SOURCE_DIR}/embed/htmx.min.js
  ${PROJECT_SOURCE_DIR}/embed/leaflet.js
  ${PROJECT_SOURCE_DIR}/embed/leaflet.css
  ${PROJECT_SOURCE_DIR}/embed/leaflet.markercluster.js
  ${PROJECT_SOURCE_DIR}/embed/MarkerCluster.css
  ${PROJECT_SOURCE_DIR}/embed/MarkerCluster.Default.css
  ${PROJECT_SOURCE_DIR}/embed/map.js
  ${PROJECT_SOURCE_DIR}/embed/icon.svg
)
set_source_files_properties(${HYPERPIX_EMBED_ASSETS} PROPERTIES HEADER_FILE_ONLY TRUE)
target_sources(hyperpix_core PRIVATE ${HYPERPIX_EMBED_ASSETS})

add_executable(hyperpix src/main.cpp)
target_link_libraries(hyperpix PRIVATE hyperpix_core)
target_compile_options(hyperpix PRIVATE ${HYPERPIX_FLAGS})
target_link_options(hyperpix PRIVATE ${HYPERPIX_LINK_FLAGS})

function(hyperpix_add_test target_name label)
  add_executable(${target_name} ${ARGN})
  target_link_libraries(${target_name} PRIVATE hyperpix_core doctest)
  target_compile_options(${target_name} PRIVATE ${HYPERPIX_FLAGS})
  target_link_options(${target_name} PRIVATE ${HYPERPIX_LINK_FLAGS})
  add_test(NAME ${target_name}_exe COMMAND ${target_name})
  set_tests_properties(${target_name}_exe PROPERTIES LABELS "hyperpix;${label}")
endfunction()

hyperpix_add_test(hyperpix_tests unit tests/test_core.cpp)
hyperpix_add_test(hyperpix_user_tests unit tests/test_user.cpp)
hyperpix_add_test(hyperpix_db_tests unit tests/test_db.cpp)
hyperpix_add_test(hyperpix_http_tests integration tests/test_http.cpp)
hyperpix_add_test(hyperpix_runtime_tests integration tests/test_runtime.cpp)
hyperpix_add_test(hyperpix_ui_tests ui tests/test_ui.cpp)

# End-to-end GUI/HTMX interaction test (boots the real server binary).
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
  add_test(NAME hyperpix_gui_tests
           COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/test_gui.py $<TARGET_FILE:hyperpix>)
  set_tests_properties(hyperpix_gui_tests PROPERTIES LABELS "hyperpix;gui")

  # Headless mobile layout test (skips when firefox/geckodriver are absent).
  add_test(NAME hyperpix_mobile_gui_tests
           COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/test_mobile_gui.py $<TARGET_FILE:hyperpix>)
  set_tests_properties(hyperpix_mobile_gui_tests PROPERTIES LABELS "hyperpix;gui")
endif()

install(TARGETS hyperpix RUNTIME DESTINATION bin)
