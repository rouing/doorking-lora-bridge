cmake_minimum_required(VERSION 3.22)
project(dks_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")

if(NOT DEFINED UNITY_DIR OR "${UNITY_DIR}" STREQUAL "")
    if(NOT DEFINED ENV{IDF_PATH} OR "$ENV{IDF_PATH}" STREQUAL "")
        message(FATAL_ERROR "IDF_PATH or -DUNITY_DIR=... must be set (run inside the pinned ESP-IDF Docker image)")
    endif()
    set(UNITY_DIR "$ENV{IDF_PATH}/components/unity/unity/src")
endif()

if(NOT DEFINED CJSON_DIR OR "${CJSON_DIR}" STREQUAL "")
    set(CJSON_DIR "${REPO_ROOT}/managed_components/espressif__cjson/cJSON")
endif()

if(NOT EXISTS "${UNITY_DIR}/unity.c")
    message(FATAL_ERROR "Unity source not found at ${UNITY_DIR}/unity.c")
endif()
if(NOT EXISTS "${CJSON_DIR}/cJSON.c")
    message(FATAL_ERROR "cJSON source not found at ${CJSON_DIR}/cJSON.c; run tools/build.sh first")
endif()

if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    # LLVM LSR at -O1 synthesizes invalid pointer pairs under detect_invalid_pointer_pairs=2.
    set(DKS_SAN_OPT -O0)
else()
    set(DKS_SAN_OPT -O1)
endif()
set(DKS_SAN_FLAGS ${DKS_SAN_OPT} -fsanitize=address,undefined -fsanitize-address-use-after-scope -fsanitize=pointer-compare,pointer-subtract -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
set(DKS_WARN_FLAGS -Wall -Wextra -Werror -Wpedantic -Wshadow -Wundef -Wstrict-prototypes)

add_library(unity STATIC "${UNITY_DIR}/unity.c")
target_include_directories(unity PUBLIC "${UNITY_DIR}")
target_compile_options(unity PRIVATE ${DKS_SAN_FLAGS})

add_library(cjson STATIC "${CJSON_DIR}/cJSON.c")
target_include_directories(cjson PUBLIC "${CJSON_DIR}")
target_compile_definitions(cjson PUBLIC CJSON_NESTING_LIMIT=16 CJSON_CIRCULAR_LIMIT=10000)
target_compile_options(cjson PRIVATE ${DKS_SAN_FLAGS} -fno-sanitize=pointer-compare)

add_library(dks_core STATIC
    "${REPO_ROOT}/components/dks_core/src/trigger_scan.c"
    "${REPO_ROOT}/components/dks_core/src/url_host.c"
    "${REPO_ROOT}/components/dks_core/src/backoff.c"
    "${REPO_ROOT}/components/dks_core/src/cfg_validate.c"
    "${REPO_ROOT}/components/dks_core/src/nvs_policy.c"
    "${REPO_ROOT}/components/dks_core/src/proto_msg.c"
    "${REPO_ROOT}/components/dks_core/src/conn_guard.c"
    "${REPO_ROOT}/components/dks_core/src/credit_pacer.c"
    "${REPO_ROOT}/components/dks_core/src/text_pacer.c"
    "${REPO_ROOT}/components/dks_core/src/close_drain.c"
    "${REPO_ROOT}/components/dks_core/src/crc32.c"
    "${REPO_ROOT}/components/dks_core/src/claim_code.c"
    "${REPO_ROOT}/components/dks_core/src/http_check.c"
    "${REPO_ROOT}/components/dks_core/src/backoff_persist.c"
    "${REPO_ROOT}/components/dks_core/src/restart_policy.c"
    "${REPO_ROOT}/components/dks_core/src/carrier_fields.c"
    "${REPO_ROOT}/components/dks_core/src/info_json.c"
    "${REPO_ROOT}/components/dks_core/src/session_seq.c"
    "${REPO_ROOT}/components/dks_core/src/at_profile.c"
    "${REPO_ROOT}/components/dks_core/src/at_grammar.c"
    "${REPO_ROOT}/components/dks_core/src/at_txn.c"
    "${REPO_ROOT}/components/dks_core/src/radio_state.c"
    "${REPO_ROOT}/components/dks_core/src/console_menu.c"
    "${REPO_ROOT}/components/dks_core/src/clock_floor.c"
    "${REPO_ROOT}/components/dks_core/src/admin_req.c"
    "${REPO_ROOT}/components/dks_core/src/trial.c"
    "${REPO_ROOT}/components/dks_core/src/log_page.c"
    "${REPO_ROOT}/components/dks_core/src/sec2_session.c"
    "${REPO_ROOT}/components/dks_core/src/bt_policy.c"
    "${REPO_ROOT}/components/dks_core/src/ota_policy.c"
    "${REPO_ROOT}/components/dks_core/src/usb_serial.c"
    "${REPO_ROOT}/components/dks_core/src/syslog_fmt.c"
    "${REPO_ROOT}/components/dks_core/src/e220.c"
)
target_include_directories(dks_core PUBLIC "${REPO_ROOT}/components/dks_core/include")
target_link_libraries(dks_core PUBLIC cjson)
target_compile_options(dks_core PRIVATE ${DKS_WARN_FLAGS} ${DKS_SAN_FLAGS})

add_executable(dks_host_tests
    test_main.c
    test_trigger_scan.c
    test_url_host.c
    test_backoff.c
    test_cfg_validate.c
    test_nvs_policy.c
    test_proto_msg.c
    test_conn_guard.c
    test_credit_pacer.c
    test_text_pacer.c
    test_close_drain.c
    test_claim_code.c
    test_http_check.c
    test_backoff_persist.c
    test_restart_policy.c
    test_carrier_fields.c
    test_info_json.c
    test_session_seq.c
    test_at_grammar.c
    test_at_txn.c
    test_radio_state.c
    test_console_menu.c
    test_clock_floor.c
    test_admin_req.c
    test_trial.c
    test_log_page.c
    test_sec2_session.c
    test_bt_policy.c
    test_ota_policy.c
    test_usb_serial.c
    test_syslog_fmt.c
    test_e220.c
    test_vectors.c
)
target_compile_definitions(dks_host_tests PRIVATE
    DKS_VECTORS_DIR="${CMAKE_SOURCE_DIR}/../../tools/sim/vectors"
)
target_link_libraries(dks_host_tests PRIVATE dks_core unity cjson)
target_compile_options(dks_host_tests PRIVATE ${DKS_WARN_FLAGS} ${DKS_SAN_FLAGS})
target_link_options(dks_host_tests PRIVATE ${DKS_SAN_FLAGS})

add_executable(dks_selftest_asan selftest_asan.c)
target_compile_options(dks_selftest_asan PRIVATE ${DKS_SAN_FLAGS} -O0)
target_link_options(dks_selftest_asan PRIVATE ${DKS_SAN_FLAGS})

add_executable(dks_selftest_ubsan selftest_ubsan.c)
target_compile_options(dks_selftest_ubsan PRIVATE ${DKS_SAN_FLAGS} -O0)
target_link_options(dks_selftest_ubsan PRIVATE ${DKS_SAN_FLAGS})

enable_testing()
add_test(NAME dks_host_tests COMMAND dks_host_tests)
