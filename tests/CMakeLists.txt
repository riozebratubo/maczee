# Maczee's tests: a desktop CMake project of its own, never part of the app
# (DIL's docs/TESTING.md). Each dil_add_test() is one executable, a complete
# runner; ctest runs them all under the label "dil".
#
# From Maczee's folder, on a Mac (the DIL checkout found as the app's is:
# -DDIL_ROOT, DIL_ROOT, dil-root.txt):
#
#   cmake -S tests -B build/tests -G Ninja -DCMAKE_BUILD_TYPE=Release
#   cmake --build build/tests
#   ctest --test-dir build/tests -L dil --output-on-failure
#
# What is tested so far is what Winzee's tests check of the code the two
# share: the saved order of buttons, and the apps menu's name matching. See
# tests/README.md for what to add next.
cmake_minimum_required(VERSION 3.22)

# Only the checkout: a test suite includes DIL's dil/CMakeLists.txt itself
# and always builds against that working tree (find-dil.cmake).
set(FIND_DIL_NO_USE ON)
include(${CMAKE_CURRENT_SOURCE_DIR}/../find-dil.cmake)
project(maczee_tests LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# dilc and dil_add_test(), as any app has them.
include("${DIL_ROOT}/dil/CMakeLists.txt")

get_filename_component(MACZEE "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# A saved order brought up to what is shown (src/saved_order.h).
dil_add_test(saved_order_test
    SOURCES  saved_order_test.cpp
    INCLUDES "${MACZEE}")

# The Size setting's value: percent by 5, its old tens (src/ui_scale.h).
dil_add_test(ui_scale_test
    SOURCES  ui_scale_test.cpp
    INCLUDES "${MACZEE}")

# A pin's parameters split as a shell does (src/split_args.h).
dil_add_test(split_args_test
    SOURCES  split_args_test.cpp
    INCLUDES "${MACZEE}")

# The apps menu's search: folding and scoring (src/engine/fuzzy.cpp).
dil_add_test(fuzzy_test
    SOURCES  fuzzy_test.cpp "${MACZEE}/src/engine/fuzzy.cpp"
    INCLUDES "${MACZEE}"
    LIBS     "-framework CoreFoundation")
