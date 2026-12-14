cmake_minimum_required(VERSION 3.22.0)

if(DEFINED ENV{DKS_VARIANT} AND NOT "$ENV{DKS_VARIANT}" STREQUAL "")
    set(DKS_VARIANT "$ENV{DKS_VARIANT}" CACHE STRING "DKS board variant (p4-eth or p4-wifi6)" FORCE)
elseif(NOT DEFINED DKS_VARIANT OR "${DKS_VARIANT}" STREQUAL "")
    set(DKS_VARIANT "p4-eth" CACHE STRING "DKS board variant (p4-eth or p4-wifi6)")
endif()

if(NOT DKS_VARIANT STREQUAL "p4-eth" AND NOT DKS_VARIANT STREQUAL "p4-wifi6")
    message(FATAL_ERROR "Invalid DKS_VARIANT='${DKS_VARIANT}' (expected 'p4-eth' or 'p4-wifi6')")
endif()

set(SDKCONFIG "${CMAKE_BINARY_DIR}/sdkconfig")
set(SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults")

if(DKS_VARIANT STREQUAL "p4-wifi6")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_SOURCE_DIR}/sdkconfig.defaults.wifi6")
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_SOURCE_DIR}/variants/p4-wifi6/dks_wireless")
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

set(DEPENDENCIES_LOCK "dependencies.lock.${DKS_VARIANT}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(DEPENDENCIES_LOCK "dependencies.lock.${DKS_VARIANT}")

project(dks-bridge-${DKS_VARIANT})
