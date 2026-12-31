cmake_minimum_required(VERSION 3.24)
project(bzip2_cpp LANGUAGES C CXX)

include(FetchContent)
FetchContent_Declare(bzip2
    GIT_REPOSITORY https://sourceware.org/git/bzip2.git
    GIT_TAG        bzip2-1.0.8 # .github/upstream-check.sh reads and bumps this line
    GIT_SHALLOW    TRUE
)
FetchContent_MakeAvailable(bzip2) # upstream has only a Makefile: this just downloads the sources

# C++17 stand-ins for std::expected and std::span (header-only; the header picks std:: when it can).
# SOURCE_SUBDIR points nowhere on purpose: we only need their headers, not their CMake projects.
FetchContent_Declare(tl_expected
    GIT_REPOSITORY https://github.com/TartanLlama/expected.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_Declare(span_lite
    GIT_REPOSITORY https://github.com/martinmoene/span-lite.git
    GIT_TAG        v0.11.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_MakeAvailable(tl_expected span_lite)

include(GNUInstallDirs)

# The library objects from upstream's Makefile (OBJS), built statically.
add_library(bz2 STATIC)
target_sources(bz2 PRIVATE
    ${bzip2_SOURCE_DIR}/blocksort.c ${bzip2_SOURCE_DIR}/huffman.c ${bzip2_SOURCE_DIR}/crctable.c
    ${bzip2_SOURCE_DIR}/randtable.c ${bzip2_SOURCE_DIR}/compress.c ${bzip2_SOURCE_DIR}/decompress.c
    ${bzip2_SOURCE_DIR}/bzlib.c)
target_include_directories(bz2 PUBLIC
    $<BUILD_INTERFACE:${bzip2_SOURCE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/bzip2_cpp>)

add_library(bzip2_cpp INTERFACE)
add_library(bzip2_cpp::bzip2_cpp ALIAS bzip2_cpp) # same name as after find_package
target_include_directories(bzip2_cpp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${tl_expected_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${span_lite_SOURCE_DIR}/include>
    # bzip2_cpp/ first: our bzlib.h and stand-ins win over other copies in the same prefix
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/bzip2_cpp>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(bzip2_cpp INTERFACE bz2)
target_compile_features(bzip2_cpp INTERFACE cxx_std_17)

# cmake --install, then find_package(bzip2_cpp CONFIG) + bzip2_cpp::bzip2_cpp.
install(FILES include/bzlib.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# bzlib.h, libbz2 and the stand-ins in subdirectories, so they never overwrite another package's
# copy of the same files (a system bzip2 installs bzlib.h and libbz2 too).
install(FILES ${bzip2_SOURCE_DIR}/bzlib.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/bzip2_cpp)
install(FILES ${tl_expected_SOURCE_DIR}/include/tl/expected.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/bzip2_cpp/tl)
install(FILES ${span_lite_SOURCE_DIR}/include/nonstd/span.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/bzip2_cpp/nonstd)
install(TARGETS bzip2_cpp bz2 EXPORT bzip2_cpp-targets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/bzip2_cpp)
install(EXPORT bzip2_cpp-targets NAMESPACE bzip2_cpp:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/bzip2_cpp)
install(FILES cmake/bzip2_cpp-config.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/bzip2_cpp)

enable_testing()
add_executable(bzip2_test test/bzip2_test.cpp)
target_link_libraries(bzip2_test PRIVATE bzip2_cpp)
add_test(NAME bzip2_test COMMAND bzip2_test)
