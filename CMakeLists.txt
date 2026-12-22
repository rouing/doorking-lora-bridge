cmake_minimum_required(VERSION 3.22.0)

if(DEFINED ENV{DKS_VARIANT} AND NOT "$ENV{DKS_VARIANT}" STREQUAL "")
    set(DKS_VARIANT "$ENV{DKS_VARIANT}" CACHE STRING "DKS board variant (p4-eth, p4-wifi6, or p4-nano)" FORCE)
elseif(NOT DEFINED DKS_VARIANT OR "${DKS_VARIANT}" STREQUAL "")
    set(DKS_VARIANT "p4-eth" CACHE STRING "DKS board variant (p4-eth, p4-wifi6, or p4-nano)")
endif()

if(NOT DKS_VARIANT STREQUAL "p4-eth" AND NOT DKS_VARIANT STREQUAL "p4-wifi6" AND NOT DKS_VARIANT STREQUAL "p4-nano")
    message(FATAL_ERROR "Invalid DKS_VARIANT='${DKS_VARIANT}' (expected 'p4-eth', 'p4-wifi6', or 'p4-nano')")
endif()

set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
set(SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")

if(NOT DKS_VARIANT STREQUAL "p4-eth")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults.wireless")
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_SOURCE_DIR}/variants/p4-wifi6/dks_wireless")
endif()

if(DKS_VARIANT STREQUAL "p4-wifi6")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults.wifi6")
elseif(DKS_VARIANT STREQUAL "p4-nano")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults.nano")
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults.local")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults.local")
endif()

if(DEFINED ENV{DKS_BENCH} AND "$ENV{DKS_BENCH}" STREQUAL "1")
    if(NOT EXISTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults.bench")
        message(FATAL_ERROR "DKS_BENCH=1 requires untracked sdkconfig.defaults.bench (see sdkconfig.defaults.bench.example)")
    endif()
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults.bench")
endif()

if(DKS_VARIANT STREQUAL "p4-nano")
    set(DKS_LOCK_VARIANT "p4-wifi6")
else()
    set(DKS_LOCK_VARIANT "${DKS_VARIANT}")
endif()
set(DEPENDENCIES_LOCK "dependencies.lock.${DKS_LOCK_VARIANT}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(DEPENDENCIES_LOCK "dependencies.lock.${DKS_LOCK_VARIANT}")

if(DEFINED ENV{DKS_BUILD_EPOCH} AND NOT "$ENV{DKS_BUILD_EPOCH}" STREQUAL "")
    set(DKS_BUILD_EPOCH "$ENV{DKS_BUILD_EPOCH}")
    if(NOT DKS_BUILD_EPOCH MATCHES "^[0-9]+$")
        message(FATAL_ERROR "Invalid DKS_BUILD_EPOCH env var: '${DKS_BUILD_EPOCH}' (expected integer epoch)")
    endif()
else()
    execute_process(
        COMMAND git log -1 --format=%ct
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE DKS_BUILD_EPOCH
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE DKS_GIT_EPOCH_RES
    )
    if(NOT DKS_GIT_EPOCH_RES EQUAL 0 OR NOT DKS_BUILD_EPOCH MATCHES "^[0-9]+$")
        message(FATAL_ERROR "Failed to determine DKS_BUILD_EPOCH from git HEAD (res=${DKS_GIT_EPOCH_RES}, out='${DKS_BUILD_EPOCH}')")
    endif()
    if(EXISTS "${CMAKE_SOURCE_DIR}/.git/HEAD" AND NOT IS_DIRECTORY "${CMAKE_SOURCE_DIR}/.git/HEAD")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/.git/HEAD")
    endif()
endif()
add_compile_definitions(DKS_BUILD_EPOCH=${DKS_BUILD_EPOCH}LL)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)

project(dks-bridge-${DKS_VARIANT})
