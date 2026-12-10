cmake_minimum_required(VERSION 3.22)

# The version is declared once in the VERSION file and propagated to CMake, to
# the binaries (HYPERPIX_VERSION) and to the Nix packages (see package.nix).
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" HYPERPIX_VERSION LIMIT_COUNT 1)
if(NOT HYPERPIX_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
  message(FATAL_ERROR "VERSION must contain a single x.y.z string")
endif()

project(hyperpix VERSION ${HYPERPIX_VERSION} LANGUAGES CXX)

include(CTest)
include(GNUInstallDirs)

option(HYPERPIX_LTO_OPT "Enable LTO" OFF)
option(HYPERPIX_SANITIZER "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(HYPERPIX_SANITIZER_ADDRESS "Build with AddressSanitizer" OFF)
option(HYPERPIX_SANITIZER_UNDEFINED "Build with UndefinedBehaviorSanitizer" OFF)

# HYPERPIX_SANITIZER is the umbrella switch documented in the README; the two
# per-sanitizer options let a packaging recipe enable exactly one runtime.
if(HYPERPIX_SANITIZER)
  set(HYPERPIX_SANITIZER_ADDRESS ON)
  set(HYPERPIX_SANITIZER_UNDEFINED ON)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

##
## External dependencies (see misc/PACKAGING_GUIDELINES.md).
##
## Resolution order: pkg-config first (when the dependency ships a .pc file),
## then a CMake package config, then a plain header/library lookup. Every
## dependency is exposed as the imported-style target hyperpix_ext::<name>, which
## carries the include directories and the libraries the dependency needs.
##
find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)

function(hyperpix_find_external name)
  cmake_parse_arguments(
    _dep
    "HEADER_ONLY"
    "PKG_CONFIG;CMAKE_PACKAGE;HEADER"
    "CMAKE_TARGETS;LIBRARIES"
    ${ARGN}
  )

  add_library(hyperpix_ext_${name} INTERFACE)
  add_library(hyperpix_ext::${name} ALIAS hyperpix_ext_${name})

  # 1. pkg-config
  if(_dep_PKG_CONFIG)
    pkg_check_modules(HYPERPIX_PC_${name} QUIET IMPORTED_TARGET GLOBAL ${_dep_PKG_CONFIG})
    if(HYPERPIX_PC_${name}_FOUND)
      target_link_libraries(hyperpix_ext_${name} INTERFACE PkgConfig::HYPERPIX_PC_${name})
      return()
    endif()
  endif()

  # 2. CMake package config
  if(_dep_CMAKE_PACKAGE)
    find_package(${_dep_CMAKE_PACKAGE} QUIET)
    set(_targets_found ON)
    foreach(_target IN LISTS _dep_CMAKE_TARGETS)
      if(NOT TARGET ${_target})
        set(_targets_found OFF)
      endif()
    endforeach()
    if(_dep_CMAKE_TARGETS AND _targets_found)
      target_link_libraries(hyperpix_ext_${name} INTERFACE ${_dep_CMAKE_TARGETS})
      return()
    endif()
  endif()

  # 3. headers and libraries
  find_path(HYPERPIX_${name}_INCLUDE_DIR ${_dep_HEADER})
  if(NOT HYPERPIX_${name}_INCLUDE_DIR)
    message(
      FATAL_ERROR
      "hyperpix: cannot locate the ${name} dependency (missing header ${_dep_HEADER})"
    )
  endif()
  target_include_directories(hyperpix_ext_${name} INTERFACE ${HYPERPIX_${name}_INCLUDE_DIR})

  if(NOT _dep_HEADER_ONLY)
    foreach(_lib IN LISTS _dep_LIBRARIES)
      find_library(HYPERPIX_${name}_${_lib}_LIBRARY ${_lib})
      if(NOT HYPERPIX_${name}_${_lib}_LIBRARY)
        message(
          FATAL_ERROR
          "hyperpix: cannot locate the ${name} dependency (missing library ${_lib})"
        )
      endif()
      target_link_libraries(hyperpix_ext_${name} INTERFACE ${HYPERPIX_${name}_${_lib}_LIBRARY})
    endforeach()
  endif()
endfunction()

hyperpix_find_external(kiwaii
  PKG_CONFIG kiwaii
  HEADER kiwaii/http/server.hpp
  LIBRARIES kiwaii
)
hyperpix_find_external(dojio
  PKG_CONFIG dojio
  HEADER dojio/dojio.hpp
  LIBRARIES dojio
)
hyperpix_find_external(fmt
  PKG_CONFIG fmt
  CMAKE_PACKAGE fmt CMAKE_TARGETS fmt::fmt
  HEADER fmt/format.h
  LIBRARIES fmt
)
hyperpix_find_external(tl_expected
  HEADER_ONLY
  CMAKE_PACKAGE tl-expected CMAKE_TARGETS tl::expected
  HEADER tl/expected.hpp
)
hyperpix_find_external(rocksdb
  PKG_CONFIG rocksdb
  CMAKE_PACKAGE RocksDB CMAKE_TARGETS RocksDB::rocksdb
  HEADER rocksdb/db.h
  LIBRARIES rocksdb
)
hyperpix_find_external(libexif
  PKG_CONFIG libexif
  HEADER libexif/exif-data.h
  LIBRARIES exif
)
hyperpix_find_external(libwebp
  PKG_CONFIG libwebp
  CMAKE_PACKAGE WebP CMAKE_TARGETS WebP::webp
  HEADER webp/decode.h
  LIBRARIES webp
)
# Memory-safe image decoders for JPEG and PNG (the single-file C release).
hyperpix_find_external(wuffs
  PKG_CONFIG wuffs
  HEADER wuffs/wuffs-v0.4.c
  LIBRARIES wuffs
)
# HEVC decoder used by imagekit's own HEIC/HEIF container parser.
hyperpix_find_external(libde265
  PKG_CONFIG libde265
  HEADER libde265/de265.h
  LIBRARIES de265
)
# zlib is unused by hyperpix directly, but the static kiwaii archive needs it
# for its HTTP compression support, so it stays a link dependency.
hyperpix_find_external(zlib
  PKG_CONFIG zlib
  CMAKE_PACKAGE ZLIB CMAKE_TARGETS ZLIB::ZLIB
  HEADER zlib.h
  LIBRARIES z
)
hyperpix_find_external(openssl
  PKG_CONFIG openssl
  CMAKE_PACKAGE OpenSSL CMAKE_TARGETS OpenSSL::SSL OpenSSL::Crypto
  HEADER openssl/ssl.h
  LIBRARIES ssl crypto
)

# Embedded dependencies: cxxopts (CLI) and doctest (tests); see external/CMakeLists.txt
add_subdirectory(external)

# imagekit: the internal image codec toolkit (Wuffs + libwebp + libde265).
add_subdirectory(imagekit)

##
## Compiler flags
##
list(APPEND HYPERPIX_FLAGS
  -Wall -Wextra -Wno-missing-field-initializers -Wformat-security -Wshadow
  -fno-omit-frame-pointer -fwrapv
)

set(HYPERPIX_ANY_SANITIZER OFF)
if(HYPERPIX_SANITIZER_ADDRESS OR HYPERPIX_SANITIZER_UNDEFINED)
  set(HYPERPIX_ANY_SANITIZER ON)
endif()

# a sanitizer report is much easier to read on a non-LTO build, and the two do
# not need to be combined on a debug/testing binary
if(HYPERPIX_LTO_OPT AND HYPERPIX_ANY_SANITIZER)
  message(STATUS "LTO disabled because a sanitizer is enabled")
elseif(HYPERPIX_LTO_OPT)
  list(APPEND HYPERPIX_FLAGS -flto)
endif()

if(HYPERPIX_SANITIZER_ADDRESS)
  list(APPEND HYPERPIX_FLAGS -fsanitize=address -fsanitize-address-use-after-scope)
  list(APPEND HYPERPIX_LINK_FLAGS -fsanitize=address)
endif()

if(HYPERPIX_SANITIZER_UNDEFINED)
  list(APPEND HYPERPIX_FLAGS -fsanitize=undefined -fno-sanitize-recover=all)
  list(APPEND HYPERPIX_LINK_FLAGS -fsanitize=undefined)
endif()

##
## hyperpix core: the server, the library and the database access
##
add_library(hyperpix_core STATIC
  src/config.cpp
  src/cli.cpp
  src/file_io.cpp
  src/util.cpp
  src/crypto.cpp
  src/models.cpp
  src/db.cpp
  src/library.cpp
  src/progress.cpp
  src/imaging.cpp
  src/metadata.cpp
  src/render.cpp
  src/runtime.cpp
  src/app.cpp
)
target_include_directories(hyperpix_core PUBLIC src)
target_link_libraries(hyperpix_core
  PUBLIC
    hyperpix_ext::kiwaii
    hyperpix_ext::dojio
    hyperpix_ext::tl_expected
    hyperpix_ext::fmt
    hyperpix_ext::rocksdb
    hyperpix_ext::libexif
    hyperpix_ext::openssl
    hyperpix_ext::zlib
    Threads::Threads
    imagekit
  PRIVATE
    cxxopts::cxxopts
)
# the server reports the version declared in VERSION (see /api/server-info)
target_compile_definitions(hyperpix_core PRIVATE
  HYPERPIX_VERSION="${PROJECT_VERSION}"
  HYPERPIX_VERSION_MAJOR=${PROJECT_VERSION_MAJOR}
  HYPERPIX_VERSION_MINOR=${PROJECT_VERSION_MINOR}
  HYPERPIX_VERSION_PATCH=${PROJECT_VERSION_PATCH}
)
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
  ${PROJECT_SOURCE_DIR}/embed/hyperpix.svg
)
set_source_files_properties(${HYPERPIX_EMBED_ASSETS} PROPERTIES HEADER_FILE_ONLY TRUE)
target_sources(hyperpix_core PRIVATE ${HYPERPIX_EMBED_ASSETS})

##
## hyperpix: the single binary (server plus CLI)
##
add_executable(hyperpix src/main.cpp)
target_link_libraries(hyperpix PRIVATE hyperpix_core)
target_compile_options(hyperpix PRIVATE ${HYPERPIX_FLAGS})
target_link_options(hyperpix PRIVATE ${HYPERPIX_LINK_FLAGS})
# imagekit is a private shared library shipped in the same prefix (lib/); the
# installed binary must resolve it relative to its own location, not through a
# build-tree path that disappears after install.
set_target_properties(hyperpix PROPERTIES
  INSTALL_RPATH "$ORIGIN/../lib"
)

##
## Tests
##
if(BUILD_TESTING)
  function(hyperpix_add_test target_name label)
    add_executable(${target_name} ${ARGN})
    target_link_libraries(${target_name} PRIVATE hyperpix_core doctest::doctest)
    target_compile_options(${target_name} PRIVATE ${HYPERPIX_FLAGS})
    target_link_options(${target_name} PRIVATE ${HYPERPIX_LINK_FLAGS})
    # Unit tests read the reference pictures from test_data/ through this path.
    target_compile_definitions(${target_name} PRIVATE HYPERPIX_TEST_DATA_DIR="${PROJECT_SOURCE_DIR}/test_data")
    add_test(NAME ${target_name}_exe COMMAND ${target_name})
    set_tests_properties(${target_name}_exe PROPERTIES LABELS "hyperpix;${label}")
  endfunction()

  # Prints the metadata of a picture as JSON; used by the exiftool comparison.
  add_executable(hyperpix_metadata_dump tests/metadata_dump.cpp)
  target_link_libraries(hyperpix_metadata_dump PRIVATE hyperpix_core)
  target_compile_options(hyperpix_metadata_dump PRIVATE ${HYPERPIX_FLAGS})
  target_link_options(hyperpix_metadata_dump PRIVATE ${HYPERPIX_LINK_FLAGS})

  hyperpix_add_test(hyperpix_tests unit tests/test_core.cpp)
  hyperpix_add_test(hyperpix_user_tests unit tests/test_user.cpp)
  # End-to-end scan tests over the real reference pictures (test_data/).
  hyperpix_add_test(hyperpix_scan_tests unit tests/test_scan.cpp)
  hyperpix_add_test(hyperpix_db_tests unit tests/test_db.cpp)
  hyperpix_add_test(hyperpix_metadata_tests unit tests/test_metadata.cpp)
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
    # It owns the gui-mobile label so a packaging recipe can skip it.
    add_test(NAME hyperpix_mobile_gui_tests
             COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/test_mobile_gui.py $<TARGET_FILE:hyperpix>)
    set_tests_properties(hyperpix_mobile_gui_tests PROPERTIES LABELS "hyperpix;gui;gui-mobile")

    # End-to-end infinite-scroll test: scrolls the inner content pane in a real
    # browser (skips when firefox/geckodriver are absent).
    add_test(NAME hyperpix_infinite_scroll_tests
             COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/test_infinite_scroll.py $<TARGET_FILE:hyperpix>)
    set_tests_properties(hyperpix_infinite_scroll_tests PROPERTIES LABELS "hyperpix;gui;gui-scroll")

    # Validates the metadata extractor against the reference `exiftool` (the
    # test skips itself when exiftool is not installed).
    add_test(NAME hyperpix_metadata_exiftool_tests
             COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tests/test_metadata_exiftool.py
                     $<TARGET_FILE:hyperpix_metadata_dump> ${PROJECT_SOURCE_DIR}/test_data)
    set_tests_properties(hyperpix_metadata_exiftool_tests PROPERTIES LABELS "hyperpix;metadata;exiftool")
  endif()
endif()

##
## install
##
install(TARGETS hyperpix RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
