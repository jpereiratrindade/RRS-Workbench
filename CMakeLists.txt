cmake_minimum_required(VERSION 3.28)
project(rrsw VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(rrsw_warnings INTERFACE)
target_compile_options(rrsw_warnings INTERFACE
    -Wall
    -Wextra
    -Wpedantic
    -Wconversion
)

add_library(rrsw_core STATIC
    src/http.cpp
    src/upstream.cpp
    src/server.cpp
)
target_include_directories(rrsw_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(rrsw_core PUBLIC rrsw_warnings)

add_executable(rrsw
    src/main.cpp
)
target_link_libraries(rrsw PRIVATE rrsw_core)
target_compile_definitions(rrsw PRIVATE
    RRSW_DEFAULT_WEB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/web"
    RRSW_VERSION="${PROJECT_VERSION}"
)

add_executable(rrsw_tests
    tests/workbench_tests.cpp
)
target_link_libraries(rrsw_tests PRIVATE rrsw_core)
target_compile_definitions(rrsw_tests PRIVATE
    RRSW_WEB_DIR="${CMAKE_CURRENT_SOURCE_DIR}/web"
    RRSW_VERSION="${PROJECT_VERSION}"
)

enable_testing()
add_test(NAME rrsw_tests COMMAND rrsw_tests)

