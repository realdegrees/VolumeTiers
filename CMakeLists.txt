cmake_minimum_required(VERSION 3.24)
project(VolumeTiers VERSION 1.0.0 LANGUAGES CXX)

set(VISE_SDK_INCLUDE_DIR "" CACHE PATH "Path to VISE sdk/include")
if(NOT EXISTS "${VISE_SDK_INCLUDE_DIR}/vise.hpp")
    message(FATAL_ERROR "Pass -DVISE_SDK_INCLUDE_DIR=<path to VISE sdk/include>.")
endif()

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_library(VolumeTiers MODULE src/plugin.cpp)
target_include_directories(VolumeTiers PRIVATE "${VISE_SDK_INCLUDE_DIR}")
target_compile_features(VolumeTiers PRIVATE cxx_std_20)
target_compile_options(VolumeTiers PRIVATE /W4 /permissive- /utf-8)
set_target_properties(VolumeTiers PROPERTIES
    CXX_EXTENSIONS OFF
    PREFIX ""
    SUFFIX ".asi"
)
