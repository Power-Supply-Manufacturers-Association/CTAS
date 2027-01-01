cmake_minimum_required(VERSION 3.15)
project(CTAS LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if (NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# --- nlohmann/json (header-only). Idempotent by name when a parent already declared `json`. ---
include(FetchContent)
FetchContent_Declare(json
    GIT_REPOSITORY https://github.com/nlohmann/json.git
    GIT_TAG tags/v3.11.3)
FetchContent_MakeAvailable(json)

# --- Core library: ctas_to_cias (the CTAS family's CIAS lowering). ---
# CTAS is otherwise a schema-only repo; this lightweight converter lowers a controller's ideal
# `behavioral` control law (e.g. the synchronous-rectifier scheme) to a CIAS network of AAS comparators.
add_library(CTAS STATIC src/CtasConverter.cpp)
target_include_directories(CTAS PUBLIC
    src
    "${CMAKE_CURRENT_SOURCE_DIR}/../PEAS/src")    # Fidelity.hpp
target_link_libraries(CTAS PUBLIC nlohmann_json::nlohmann_json)

# --- Catch2 unit tests (house standard: run ./build/ctas_tests directly, never ctest). ---
option(CTAS_BUILD_TESTS "Build CTAS unit tests" ON)
if (CTAS_BUILD_TESTS AND NOT EMSCRIPTEN)
    FetchContent_Declare(Catch2
        GIT_REPOSITORY https://github.com/catchorg/Catch2.git GIT_TAG v3.8.1)
    FetchContent_MakeAvailable(Catch2)
    # The sibling CIAS emitter library: the tests round-trip every lowered brick through
    # CiasCircuitConverter (netlist emission + ngspice smoke), so the lowering is validated
    # against the REAL consumer, not just its JSON shape. Library + Python module builds of
    # CIAS are disabled — only the static CIAS lib is needed here.
    if (NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../CIAS/CMakeLists.txt")
        message(FATAL_ERROR "CIAS sibling repo not found next to CTAS — the PSMA workspace layout is required for the round-trip tests")
    endif()
    set(CIAS_BUILD_PYBIND OFF CACHE BOOL "" FORCE)
    set(CIAS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../CIAS" cias)
    add_executable(ctas_tests tests/test_ctas.cpp tests/test_ctas_datasheet.cpp tests/test_ctas_synchronous.cpp
                   tests/test_ctas_ruling216.cpp tests/test_ctas_ruling218.cpp
                   tests/test_ctas_ruling230.cpp tests/test_ctas_ruling235.cpp
                   tests/test_ctas_bands.cpp)
    target_link_libraries(ctas_tests PRIVATE CTAS CIAS Catch2::Catch2WithMain)
    # Real catalogue records (TAS/data/controllers.ndjson, exact-MPN copies) used as test inputs.
    target_compile_definitions(ctas_tests PRIVATE
        CTAS_TEST_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")

    # In-process ngspice checks of lowered leaves (never the system `ngspice` binary): built only
    # when CTAS_NGSPICE_RUNNER_DIR names a Kirchhoff checkout's src/ (Kirchhoff's NgspiceRunner,
    # the one in-process libngspice runner) and libngspice is installed. Run ./ctas_ngspice_tests.
    set(CTAS_NGSPICE_RUNNER_DIR "" CACHE PATH "Kirchhoff src/ holding NgspiceRunner.{hpp,cpp}")
    if (CTAS_NGSPICE_RUNNER_DIR)
        find_library(CTAS_NGSPICE_LIB ngspice)
        find_path(CTAS_NGSPICE_INCLUDE_DIR ngspice/sharedspice.h)
        if (NOT EXISTS "${CTAS_NGSPICE_RUNNER_DIR}/NgspiceRunner.cpp" OR NOT CTAS_NGSPICE_LIB
            OR NOT CTAS_NGSPICE_INCLUDE_DIR)
            message(FATAL_ERROR "CTAS_NGSPICE_RUNNER_DIR is set but NgspiceRunner.cpp or libngspice is missing")
        endif()
        add_executable(ctas_ngspice_tests tests/test_ctas_shunt_ngspice.cpp tests/test_ctas_pcm_ngspice.cpp
                       tests/test_ctas_erroramp_ngspice.cpp tests/test_ctas_synchronous_ngspice.cpp
                       tests/test_ctas_ruling230_ngspice.cpp tests/test_ctas_ruling235_ngspice.cpp
                       "${CTAS_NGSPICE_RUNNER_DIR}/NgspiceRunner.cpp")
        target_include_directories(ctas_ngspice_tests PRIVATE "${CTAS_NGSPICE_RUNNER_DIR}"
                                   "${CTAS_NGSPICE_INCLUDE_DIR}")
        target_compile_definitions(ctas_ngspice_tests PRIVATE ENABLE_NGSPICE
            CTAS_TEST_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        target_link_libraries(ctas_ngspice_tests PRIVATE CTAS CIAS Catch2::Catch2WithMain
                              "${CTAS_NGSPICE_LIB}")
    else()
        message(STATUS "CTAS: CTAS_NGSPICE_RUNNER_DIR not set, ctas_ngspice_tests not built")
    endif()
endif()
