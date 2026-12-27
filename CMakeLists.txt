cmake_minimum_required(VERSION 3.21)
project(numkit_nk_lang VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    foreach(_ig_env "$ENV{USERPROFILE}" "$ENV{HOME}")
        if(NOT "${_ig_env}" STREQUAL "")
            file(TO_CMAKE_PATH "${_ig_env}/.numkit" _ig_pfx)
            list(APPEND CMAKE_IGNORE_PREFIX_PATH "${_ig_pfx}")
        endif()
    endforeach()
endif()

if(MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/MP> $<$<COMPILE_LANGUAGE:CXX>:/bigobj>)
else()
    add_compile_options(-Wall -Wextra -fPIC)
endif()

option(NUMKIT_WITH_SIMD             "Enable Highway SIMD acceleration" ON)
option(NUMKIT_NK_LANG_BUILD_CODEGEN "Build numkit_nk_lang_codegen AOT library" ON)
option(NUMKIT_BUILD_TESTS           "Build GoogleTest suites for numkit_nk_lang" ON)

include(FetchContent)

# ── Local sibling keelcpp checkouts (when built standalone) ───────────────
foreach(_keel_pair
    "KEEL:keel"
    "KEEL_REGEX:regex"
    "KEEL_VMATH:vmath"
    "KEEL_JSON:json"
    "KEEL_FFT:fft"
    "KEEL_RANDOM:random"
)
    string(REPLACE ":" ";" _keel_parts "${_keel_pair}")
    list(GET _keel_parts 0 _keel_var)
    list(GET _keel_parts 1 _keel_dir)
    if(NOT DEFINED FETCHCONTENT_SOURCE_DIR_${_keel_var})
        foreach(_cand
            "${CMAKE_CURRENT_SOURCE_DIR}/../../../../keelcpp/${_keel_dir}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../../keelcpp/${_keel_dir}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../keelcpp/${_keel_dir}"
        )
            if(EXISTS "${_cand}/CMakeLists.txt")
                set(FETCHCONTENT_SOURCE_DIR_${_keel_var} "${_cand}" CACHE PATH "")
                break()
            endif()
        endforeach()
    endif()
endforeach()

# ── L1 dependencies (numkit_engine, optionally numkit_codegen_core) ───────
if(NOT TARGET keel::keel)
    if(DEFINED FETCHCONTENT_SOURCE_DIR_KEEL)
        set(KEEL_BUILD_TESTS OFF CACHE BOOL "" FORCE)
        set(KEEL_BUILD_BENCHMARKS OFF CACHE BOOL "" FORCE)
        FetchContent_Declare(keel GIT_REPOSITORY https://github.com/keelcpp/keel.git GIT_TAG main)
        FetchContent_MakeAvailable(keel)
    else()
        find_package(keel QUIET CONFIG)
    endif()
endif()

if(NOT TARGET numkit_engine)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../engine/CMakeLists.txt")
        add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../engine" _deps/numkit_engine)
    else()
        FetchContent_Declare(numkit_engine GIT_REPOSITORY https://github.com/numkit/engine.git GIT_TAG main)
        FetchContent_MakeAvailable(numkit_engine)
    endif()
endif()

if(NOT TARGET keel::regex)
    find_package(keel_regex QUIET CONFIG)
    if(TARGET keel::keel_regex AND NOT TARGET keel::regex)
        add_library(keel::regex ALIAS keel::keel_regex)
    endif()
endif()
if(NOT TARGET keel::regex)
    FetchContent_Declare(keel_regex GIT_REPOSITORY https://github.com/keelcpp/regex.git GIT_TAG 2c31fc8c67af1dd79b712b08558242c82cde08d4)
    FetchContent_MakeAvailable(keel_regex)
endif()

# ── L2 Runtime Library: numkit_nk_lang ────────────────────────────────────
file(GLOB NUMKIT_NK_LANG_SOURCES CONFIGURE_DEPENDS
    "src/frontend/*.cpp"
    "src/compiler/*.cpp"
    "src/vm/*.cpp"
)

if(MSVC AND (CMAKE_SIZEOF_VOID_P EQUAL 8) AND (NOT CMAKE_GENERATOR_PLATFORM OR CMAKE_GENERATOR_PLATFORM STREQUAL "x64"))
    enable_language(ASM_MASM)
    list(APPEND NUMKIT_NK_LANG_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/nk_ffi_win64.asm")
endif()

add_library(numkit_nk_lang STATIC ${NUMKIT_NK_LANG_SOURCES})
add_library(numkit::nk_lang ALIAS numkit_nk_lang)

target_include_directories(numkit_nk_lang
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(numkit_nk_lang
    PUBLIC
        numkit_engine
    PRIVATE
        keel::keel
        keel::vmath
        keel::regex
)

if(DEFINED FETCHCONTENT_SOURCE_DIR_KEEL
   AND EXISTS "${FETCHCONTENT_SOURCE_DIR_KEEL}/cmake/KeelGuidelines.cmake"
   AND NOT COMMAND keel_enforce_guidelines)
    include("${FETCHCONTENT_SOURCE_DIR_KEEL}/cmake/KeelGuidelines.cmake")
endif()

if(COMMAND keel_enforce_guidelines AND NOT TARGET numkit_nk_lang_keel_guidelines)
    keel_enforce_guidelines(numkit_nk_lang
        SCOPE ALL
        BAN_STL ON
        BAN_RAW_INTS ALL
        BAN_RAW_FLOATS ALL
        ALLOW_STDEXCEPT OFF
        ALLOW_STDEXCEPT_IN_HEADERS OFF
        HEADERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include"
        ALLOWED_ANGLE_PREFIXES "numkit/" "stem/"
        WARNINGS OFF
    )
endif()

# ── L2 Codegen Library: numkit_nk_lang_codegen ────────────────────────────
if(NUMKIT_NK_LANG_BUILD_CODEGEN)
    if(NOT TARGET numkit_codegen_core)
        if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../codegen/CMakeLists.txt")
            add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/../codegen" _deps/numkit_codegen)
        else()
            FetchContent_Declare(numkit_codegen GIT_REPOSITORY https://github.com/numkit/codegen.git GIT_TAG main)
            FetchContent_MakeAvailable(numkit_codegen)
        endif()
    endif()

    file(GLOB NUMKIT_NK_LANG_CODEGEN_SOURCES CONFIGURE_DEPENDS
        "src/codegen/*.cpp"
    )

    add_library(numkit_nk_lang_codegen STATIC ${NUMKIT_NK_LANG_CODEGEN_SOURCES})
    add_library(numkit::nk_lang_codegen ALIAS numkit_nk_lang_codegen)

    target_include_directories(numkit_nk_lang_codegen
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(numkit_nk_lang_codegen
        PUBLIC
            numkit_nk_lang
            numkit_codegen_core
    )

    if(COMMAND keel_enforce_guidelines AND NOT TARGET numkit_nk_lang_codegen_keel_guidelines)
        keel_enforce_guidelines(numkit_nk_lang_codegen
            SCOPE ALL
            BAN_STL ON
            BAN_RAW_INTS ALL
            BAN_RAW_FLOATS ALL
            ALLOW_STDEXCEPT OFF
            ALLOW_STDEXCEPT_IN_HEADERS OFF
            HEADERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include"
            ALLOWED_ANGLE_PREFIXES "numkit/" "stem/"
            WARNINGS OFF
        )
    endif()
endif()

# ── Unit Tests ────────────────────────────────────────────────────────────
if(NUMKIT_BUILD_TESTS AND NOT EMSCRIPTEN)
    enable_testing()

    if(NOT TARGET GTest::gtest_main)
        FetchContent_Declare(googletest GIT_REPOSITORY https://github.com/google/googletest.git GIT_TAG v1.14.0)
        set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
        set(BUILD_GMOCK OFF CACHE BOOL "" FORCE)
        FetchContent_MakeAvailable(googletest)
    endif()

    if(NOT TARGET nk_ffi_testlib)
        add_library(nk_ffi_testlib SHARED tests/nk_ffi_testlib.cpp)
    endif()

    add_executable(numkit_nk_lang_test
        tests/nk_frontend_test.cpp
        tests/nk_resolver_test.cpp
        tests/nk_resolver_flow_test.cpp
        tests/nk_resolver_reference_test.cpp
        tests/nk_vm_core_test.cpp
        tests/nk_vm_borrow_defer_test.cpp
        tests/nk_stage2_json_bin_test.cpp
        tests/nk_task_ffi_test.cpp
    )
    add_dependencies(numkit_nk_lang_test nk_ffi_testlib)
    target_compile_definitions(numkit_nk_lang_test PRIVATE
        NK_FFI_TESTLIB_PATH="$<TARGET_FILE:nk_ffi_testlib>"
    )
    target_include_directories(numkit_nk_lang_test PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(numkit_nk_lang_test PRIVATE
        numkit_nk_lang
        GTest::gtest_main
    )
    if(MSVC)
        target_link_options(numkit_nk_lang_test PRIVATE /STACK:8388608)
    endif()
    add_test(NAME numkit_nk_lang_test COMMAND numkit_nk_lang_test)

    if(NUMKIT_NK_LANG_BUILD_CODEGEN)
        add_executable(numkit_nk_lang_codegen_test
            tests/codegen/nk_aot_e2e_test.cpp
            tests/codegen/nk_aot_zero_alloc_test.cpp
            tests/codegen/nk_aot_task_ffi_test.cpp
        )
        add_dependencies(numkit_nk_lang_codegen_test nk_ffi_testlib)
        target_compile_definitions(numkit_nk_lang_codegen_test PRIVATE
            NK_FFI_TESTLIB_PATH="$<TARGET_FILE:nk_ffi_testlib>"
        )
        target_include_directories(numkit_nk_lang_codegen_test PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/src
        )
        target_link_libraries(numkit_nk_lang_codegen_test PRIVATE
            numkit_nk_lang_codegen
            GTest::gtest_main
        )
        add_test(NAME numkit_nk_lang_codegen_test COMMAND numkit_nk_lang_codegen_test)
    endif()
endif()

# ── Standalone Install Rules ──────────────────────────────────────────────
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    include(GNUInstallDirs)
    install(TARGETS numkit_nk_lang
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    )
    if(TARGET numkit_nk_lang_codegen)
        install(TARGETS numkit_nk_lang_codegen
            ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
            RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
        )
    endif()
    install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include/"
        DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
    )
endif()
