cmake_minimum_required(VERSION 3.20)
project(Jolt VERSION 5.6.0 LANGUAGES CXX)

file(GLOB_RECURSE JOLT_SOURCES CONFIGURE_DEPENDS "Jolt/*.cpp")
file(GLOB_RECURSE JOLT_HEADERS CONFIGURE_DEPENDS "Jolt/*.h")

add_library(Jolt STATIC ${JOLT_SOURCES} ${JOLT_HEADERS})

target_include_directories(Jolt PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:include>
)

target_compile_features(Jolt PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(Jolt PRIVATE /MP /fp:fast /wd4324)
endif()
