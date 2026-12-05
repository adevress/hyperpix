# Embedded dependencies of hyperpix (see misc/PACKAGING_GUIDELINES.md).
#
# cxxopts parses the CLI arguments (a small header-only library used by a CLI)
# and doctest backs the unit tests (a test-only dependency). Both are resolved
# here with FetchContent; the Nix build passes their nixpkgs source trees via
# FETCHCONTENT_SOURCE_DIR_<NAME> so that builds run completely offline.

include(FetchContent)

# Honour FETCHCONTENT_SOURCE_DIR_<NAME> from the environment (exported by
# nix-shell / nix develop) so a plain `cmake -B build .` configures offline.
foreach(_dep CXXOPTS DOCTEST)
  if(NOT DEFINED FETCHCONTENT_SOURCE_DIR_${_dep} AND DEFINED ENV{FETCHCONTENT_SOURCE_DIR_${_dep}})
    set(FETCHCONTENT_SOURCE_DIR_${_dep} "$ENV{FETCHCONTENT_SOURCE_DIR_${_dep}}" CACHE PATH "${_dep} source tree")
  endif()
endforeach()

set(CXXOPTS_BUILD_EXAMPLES OFF CACHE BOOL "do not build cxxopts examples" FORCE)
set(CXXOPTS_BUILD_TESTS OFF CACHE BOOL "do not build cxxopts tests" FORCE)
set(CXXOPTS_ENABLE_INSTALL OFF CACHE BOOL "do not install cxxopts with hyperpix" FORCE)
FetchContent_Declare(
  cxxopts
  GIT_REPOSITORY https://github.com/jarro2783/cxxopts.git
  GIT_TAG v3.3.1
  GIT_SHALLOW TRUE
)

set(_hyperpix_embedded_deps cxxopts)

if(BUILD_TESTING)
  set(DOCTEST_NO_INSTALL ON CACHE BOOL "do not install doctest with hyperpix" FORCE)
  FetchContent_Declare(
    doctest
    GIT_REPOSITORY https://github.com/doctest/doctest.git
    GIT_TAG v2.4.12
    GIT_SHALLOW TRUE
  )
  list(APPEND _hyperpix_embedded_deps doctest)
endif()

FetchContent_MakeAvailable(${_hyperpix_embedded_deps})
