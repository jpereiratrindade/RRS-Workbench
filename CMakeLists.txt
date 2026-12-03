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
    src/sha256.cpp
    src/json.cpp
    src/identity.cpp
    src/process.cpp
    src/zip.cpp
    src/ingest.cpp
    src/research.cpp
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
    RRSW_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
    RRSW_VERSION="${PROJECT_VERSION}"
)

enable_testing()
add_test(NAME rrsw_tests COMMAND rrsw_tests)

find_program(NODE_BIN node HINTS "$ENV{HOME}/.local/opt/node-current/bin")
if(NODE_BIN)
    add_test(
        NAME rrsw_ui_tests
        COMMAND ${NODE_BIN} --test ${CMAKE_CURRENT_SOURCE_DIR}/tests/ui_tests.mjs
    )
endif()

set(RRSW_RRSK_BIN "" CACHE FILEPATH "Optional path to rrsk binary for real integration tests")
if(RRSW_RRSK_BIN)
    cmake_path(ABSOLUTE_PATH RRSW_RRSK_BIN BASE_DIRECTORY "${CMAKE_BINARY_DIR}" OUTPUT_VARIABLE RRSK_BIN)
else()
    find_program(RRSK_BIN rrsk HINTS "$ENV{HOME}/.local/bin")
endif()

find_program(PYTHON3_BIN python3)
if(RRSK_BIN AND EXISTS "${RRSK_BIN}" AND PYTHON3_BIN)
    add_test(
        NAME rrsw_integration_rrsk
        COMMAND ${PYTHON3_BIN} ${CMAKE_CURRENT_SOURCE_DIR}/tests/integration_rrsk_test.py
            --rrsw $<TARGET_FILE:rrsw>
            --rrsk ${RRSK_BIN}
    )
endif()
