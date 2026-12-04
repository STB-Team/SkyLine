# SkyLine for STB, Skyrim SE 1.5.97, with the same CommonLibSSE revision as STB.
cmake_minimum_required(VERSION 3.21)
project(SkyLine VERSION 1.5.3 LANGUAGES CXX)
configure_file(cmake/Version.h.in ${CMAKE_CURRENT_BINARY_DIR}/include/Version.h @ONLY)
set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
find_package(spdlog CONFIG REQUIRED)
set(COMMONLIB_STB_ROOT "" CACHE PATH "Checkout of STB CommonLibSSE")
set(COMMONLIB_STB_LIB "" CACHE FILEPATH "Optional Release library built from the same checkout")
if(COMMONLIB_STB_ROOT AND COMMONLIB_STB_LIB)
    find_package(binary_io CONFIG REQUIRED)
    find_package(Boost CONFIG REQUIRED)
    add_library(CommonLibSSE::CommonLibSSE STATIC IMPORTED)
    set_target_properties(CommonLibSSE::CommonLibSSE PROPERTIES
        IMPORTED_LOCATION "${COMMONLIB_STB_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${COMMONLIB_STB_ROOT}/include"
        INTERFACE_COMPILE_DEFINITIONS "BOOST_STL_INTERFACES_DISABLE_CONCEPTS;WINVER=0x0601;_WIN32_WINNT=0x0601;SKSE_SUPPORT_XBYAK=1"
        INTERFACE_LINK_LIBRARIES "binary_io::binary_io;Boost::headers;spdlog::spdlog;Version.lib")
else()
    include(FetchContent)
    set(SKYRIM_SUPPORT_AE OFF CACHE BOOL "Build Skyrim SE" FORCE)
    FetchContent_Declare(CommonLibSSE
        GIT_REPOSITORY https://github.com/STB-Team/commonlib-sse.git
        GIT_TAG 39f60909676931dc86691189efc0d794a16a657f)
    FetchContent_MakeAvailable(CommonLibSSE)
endif()
add_library(${PROJECT_NAME} SHARED src/main.cpp src/overlay.cpp src/sampler.cpp src/frame.cpp src/loadscreen.cpp)
target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_compile_definitions(${PROJECT_NAME} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(${PROJECT_NAME} PRIVATE /utf-8)
target_compile_options(${PROJECT_NAME} PRIVATE $<$<CONFIG:Release>:/Zi>)
target_link_options(${PROJECT_NAME} PRIVATE $<$<CONFIG:Release>:/DEBUG:FULL> $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
target_include_directories(${PROJECT_NAME} PRIVATE src ${CMAKE_CURRENT_BINARY_DIR}/include)
target_precompile_headers(${PROJECT_NAME} PRIVATE src/PCH.h)
target_link_libraries(${PROJECT_NAME} PRIVATE CommonLibSSE::CommonLibSSE spdlog::spdlog user32 gdi32 msimg32 ole32 windowscodecs)

option(SKYLINE_BUILD_TESTS "Build the startup estimate tests" OFF)
if(SKYLINE_BUILD_TESTS)
    enable_testing()
    add_executable(SkyLineEstimateTest tests/startup_estimate_test.cpp)
    target_compile_features(SkyLineEstimateTest PRIVATE cxx_std_20)
    target_include_directories(SkyLineEstimateTest PRIVATE src)
    target_compile_options(SkyLineEstimateTest PRIVATE /utf-8 /UNDEBUG)
    add_test(NAME SkyLineEstimate COMMAND SkyLineEstimateTest)
endif()
