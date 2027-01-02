# Cernere の C++ 版 (Node/TypeScript サーバの移植先)。移植の正本の対応表は PORTING.md。
#
# 依存は LUDIARS の C++ 移植 (job cpp-node-20261030) と同じ閉じた許可リスト:
#   C++23 標準ライブラリ / OS API / Boost 1.87.0 のヘッダ (Asio・Beast) / nlohmann_json 3.11.3 /
#   OpenSSL 3 / libpq / Lorica / Portus (SES)。共通部品は Lapilli native (Lapilli::core / crypto) から取る。
# これ以外 (hiredis・uWebSockets・ORM 等) は足さない。Redis の RESP は io/redis で自前に持つ。
cmake_minimum_required(VERSION 3.24)
project(CernereNative VERSION 0.1.0 LANGUAGES CXX)
# 標準 (C++23)・警告・サニタイザは LUDIARS 共通の設定に従う (RULE_CODE_CPP §C4。同期コピーなので中身は書き換えない)。
include(cmake/LudiarsCxxBaseline.cmake)
include(FetchContent)
include(CTest)
if(PROJECT_IS_TOP_LEVEL)
  set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

find_package(Threads REQUIRED)
find_package(OpenSSL 3 REQUIRED)
# bcrypt は libxcrypt (crypt_rn) で計算する。
find_library(CR_LIBCRYPT NAMES crypt REQUIRED)
find_path(CR_CRYPT_INCLUDE crypt.h REQUIRED)
# libpq だけを使う (PostgreSQL のサーバのヘッダは要らない)。
find_package(PostgreSQL REQUIRED)

# Resolve Portus's find_package(Lorica) and Lapilli's boundary target to the same revision.
set(LORICA_BUILD_PROTECTION OFF CACHE BOOL "" FORCE)
set(LORICA_BUILD_TESTS OFF CACHE BOOL "" FORCE)
if(LORICA_SOURCE_DIR)
  set(FETCHCONTENT_SOURCE_DIR_LORICA "${LORICA_SOURCE_DIR}")
endif()
FetchContent_Declare(lorica GIT_REPOSITORY https://github.com/LUDIARS/Lorica.git
  GIT_TAG bf6e494bb709b9c567e1f73c40968e35553dffe1 OVERRIDE_FIND_PACKAGE)
FetchContent_MakeAvailable(lorica)
set(PORTUS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(PORTUS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PORTUS_WITH_POSTGRES OFF CACHE STRING "" FORCE)
FetchContent_Declare(portus GIT_REPOSITORY https://github.com/LUDIARS/Portus.git
  GIT_TAG 32659970a4f9f148aab6de10033bbf2ea40adcc7 SOURCE_SUBDIR cpp)
FetchContent_MakeAvailable(portus)

# Lapilli native。Lorica / nlohmann_json / Boost ヘッダは Lapilli の依存宣言 (固定の版・SHA256) を通して入る。
# ローカルの checkout は -DLAPILLI_SOURCE_DIR=<Lapilli>、無ければ固定コミットを取得する。
# Lorica は上で宣言した版が入る (先の宣言が勝つ。Celeritas が契約つきの bf6e494 以降を求める)。
set(LAPILLI_SOURCE_DIR "" CACHE PATH "Local Lapilli checkout (empty = fetch the pinned commit)")
set(LAPILLI_NATIVE_ONE_SHOT OFF CACHE BOOL "" FORCE)
set(LAPILLI_NATIVE_TESTS OFF CACHE BOOL "" FORCE)
if(LAPILLI_SOURCE_DIR)
  add_subdirectory("${LAPILLI_SOURCE_DIR}/native" "${CMAKE_BINARY_DIR}/_deps/lapilli-build")
else()
  FetchContent_Declare(lapilli GIT_REPOSITORY https://github.com/LUDIARS/Lapilli.git
    GIT_TAG 33c28e78dea6d89ffecc83e1b7732b8b772da4bf SOURCE_SUBDIR native)
  FetchContent_MakeAvailable(lapilli)
endif()

# サービス間の接続。Lorica・Portus は上のものを使う。
set(CELERITAS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(celeritas GIT_REPOSITORY https://github.com/LUDIARS/Celeritas.git
  GIT_TAG daf253ec6e8f2784bb6515b18c4228c5aadd5172)
FetchContent_MakeAvailable(celeritas)

option(CR_FUZZ "Build the libFuzzer executables (clang)" OFF)
if(CR_FUZZ AND NOT (CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND LUDIARS_CXX_SANITIZE STREQUAL "asan-ubsan"))
  message(FATAL_ERROR "CR_FUZZ=ON needs clang and -DLUDIARS_CXX_SANITIZE=asan-ubsan")
endif()

# cr_target(<target>): 共通の設定 (標準・警告・サニタイザ) と Lorica のハードニングを 1 か所で入れる。
# 標準ライブラリの検査は Lorica が付けるので、LUDIARS_CXX_HARDENING は使わない (§C2.9)。
function(cr_target target)
  target_link_libraries(${target} PUBLIC ludiars_cxx_usage PRIVATE ludiars_cxx_warnings Lorica::boundary)
  lorica_harden_target(${target})
  ludiars_cxx_mark_warnings_compliant(${target})
  # GCC の -Wnull-dereference は、最適化で展開した Boost・nlohmann_json・libstdc++ の中を誤って指す。警告のまま残し、エラーにはしない。
  target_compile_options(${target} PRIVATE $<$<CXX_COMPILER_ID:GNU>:-Wno-error=null-dereference>)
  if(CR_FUZZ)
    target_compile_options(${target} PRIVATE -fsanitize=fuzzer-no-link) # 通った所を libFuzzer に伝える
  endif()
endfunction()
# cr_boundary_target(<target>): 外から来たバイト列を読む層。縮小と符号の変換を、警告と (clang のサニタイザでは) 実行時にも見つける (§C2.6)。
function(cr_boundary_target target)
  ludiars_cxx_enable_strict_warnings(${target})
  if(LUDIARS_CXX_SANITIZE STREQUAL "asan-ubsan" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    ludiars_cxx_enable_sanitizers(${target} IMPLICIT_CONVERSION)
  endif()
endfunction()
ludiars_cxx_check_targets(PREFIX cr_ MODE FATAL_ERROR)

# Keep the static Portus library small in Release (including the generated Augur runtime).
target_compile_options(portus PRIVATE $<$<AND:$<CONFIG:Release>,$<CXX_COMPILER_ID:GNU>>:-Os>)
if(LUDIARS_CXX_SANITIZE STREQUAL "asan-ubsan")
  ludiars_cxx_enable_sanitizers(portus)
elseif(LUDIARS_CXX_SANITIZE STREQUAL "tsan")
  ludiars_cxx_enable_sanitizers(portus THREAD)
endif()

# 純粋な部品 (ネットワーク・DB に触らない)。
add_library(cr_core STATIC
  src/core/env.cpp
  src/core/log.cpp
  src/core/jwt.cpp
  src/core/webauthn.cpp
  src/core/rsa.cpp
  src/core/rs256.cpp
  src/core/mcp_challenge.cpp
  src/core/paseto.cpp
  src/core/paseto_keys.cpp
  src/core/bcrypt.cpp
  src/core/secret_box.cpp
  src/core/sql_split.cpp
  src/core/steps.cpp
  src/core/ws_protocol.cpp
  src/core/guest_slots.cpp
  src/core/client_ip.cpp
  src/core/time.cpp)
target_include_directories(cr_core PUBLIC src PRIVATE ${CR_CRYPT_INCLUDE})
target_link_libraries(cr_core PUBLIC Lapilli::core Lapilli::crypto nlohmann_json::nlohmann_json OpenSSL::Crypto ${CR_LIBCRYPT})
cr_target(cr_core)
cr_boundary_target(cr_core)

# 外部 I/O (Redis・Postgres・migration)。
add_library(cr_io STATIC
  src/io/redis.cpp
  src/io/pg.cpp
  src/io/migrate.cpp)
target_link_libraries(cr_io PUBLIC cr_core PostgreSQL::PostgreSQL lapilli_boost OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
cr_target(cr_io)
cr_boundary_target(cr_io)

# サーバ本体 (セッション・WS・dispatch)。
add_library(cr_app STATIC
  src/app/chain_desk.cpp
  src/app/chain_lines.cpp
  src/app/chain_service.cpp
  src/app/chain_store.cpp
  src/app/config.cpp
  src/app/install_keys.cpp
  src/app/logging.cpp
  src/app/user_session.cpp
  src/app/session_store.cpp
  src/app/session_registry.cpp
  src/app/dispatch.cpp
  src/app/commands_self.cpp
  src/app/commands_project.cpp
  src/app/project_schema.cpp
  src/app/auth_code.cpp
  src/app/auth_http.cpp
  src/app/mfa.cpp
  src/app/passkey.cpp
  src/app/pairing.cpp
  src/app/device.cpp
  src/app/device_proof.cpp
  src/app/service.cpp
  src/app/service_keys.cpp
  src/app/federation_http.cpp
  src/app/identity.cpp
  src/app/onsite.cpp
  src/app/recovery.cpp
  src/app/self_recovery.cpp
  src/app/federation.cpp
  src/app/consent.cpp
  src/app/consent_flow.cpp
  src/app/action_policy.cpp
  src/app/enterprise_admin.cpp
  src/app/enterprise_policy.cpp
  src/app/enterprise_session.cpp
  src/app/service_connect.cpp
  src/app/signing_keys.cpp
  src/app/google_oidc.cpp
  src/app/oauth_link.cpp
  src/app/notify.cpp
  src/app/alert_start.cpp
  src/app/glab.cpp
  src/app/glab_chain.cpp
  src/app/glab_members.cpp
  src/app/glab_reflect.cpp
  src/app/operator_tools.cpp
  src/app/preflight.cpp
  src/app/site_data.cpp
  src/app/vob.cpp
  src/app/work_pool.cpp
  src/app/workload.cpp
  src/app/workload_listener.cpp
  src/app/vob_settings.cpp
  src/app/oidc_scopes.cpp
  src/app/oidc_keys.cpp
  src/app/oidc_clients.cpp
  src/app/oidc.cpp
  src/app/oidc_http.cpp
  src/app/mcp.cpp
  src/app/signup_fields.cpp
  src/app/project_profile.cpp
  src/app/project_data.cpp
  src/app/managed_relay.cpp
  src/app/project_survey.cpp
  src/app/project_registry.cpp
  src/app/project_dispatch.cpp
  src/app/http_reply.cpp
  src/app/http_routes.cpp
  src/app/browser.cpp
  src/app/browser_config.cpp
  src/app/screen_account.cpp
  src/app/screen_admin.cpp
  src/app/screen_consent.cpp
  src/app/screen_connect.cpp
  src/app/screen_desk.cpp
  src/app/screen_doors.cpp
  src/app/screen_glab.cpp
  src/app/screen_organizations.cpp
  src/app/screens.cpp
  src/app/http_upgrade.cpp
  src/app/ws_chain_link.cpp
  src/app/ws_channel.cpp
  src/app/ws_inbox.cpp
  src/app/ws_project_session.cpp
  src/app/ws_server.cpp
  src/app/ws_user_session.cpp)
target_link_libraries(cr_app PUBLIC cr_io Lapilli::net portus::portus)
# portus/markup.hpp は、値の無いひな形で「使わない変数」の警告を出す。こちらの警告の設定を当てない。
target_include_directories(cr_app SYSTEM PUBLIC $<TARGET_PROPERTY:portus,INTERFACE_INCLUDE_DIRECTORIES>)
cr_target(cr_app)

# 画面の CSS・JS・アイコン (native/web)。
include(cmake/EmbedScreens.cmake)
cr_embed_screens(cernere_screen_files)

add_library(cr_outbound STATIC src/app/outbound.cpp)
target_link_libraries(cr_outbound PUBLIC cr_app PRIVATE portus::portus)
cr_target(cr_outbound)

# サービス間の接続の受け口。
add_library(cr_wire STATIC
  src/wire/service_book.cpp
  src/wire/service_commands.cpp
  src/wire/service_link.cpp
  src/wire/subject_ledger.cpp)
target_link_libraries(cr_wire PUBLIC cr_app portus::portus PRIVATE Celeritas::celeritas)
cr_target(cr_wire)

add_executable(cernere-server src/app/server_main.cpp)
target_link_libraries(cernere-server PRIVATE cr_outbound cr_wire cernere_screen_files)
cr_target(cernere-server)
# Celeritas が使う Lorica の契約の実行時は共有ライブラリなので、実行ファイルの隣に置いて、そこから読む。
set_target_properties(cernere-server PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin
  BUILD_RPATH "$ORIGIN" BUILD_RPATH_USE_ORIGIN ON)
set_target_properties(lorica_contracts PROPERTIES LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

add_executable(cernere-migrate src/app/migrate_main.cpp)
target_link_libraries(cernere-migrate PRIVATE cr_app)
cr_target(cernere-migrate)
set_target_properties(cernere-migrate PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

add_library(cr_private_channel STATIC src/app/private_channel.cpp)
target_link_libraries(cr_private_channel PUBLIC cr_core OpenSSL::SSL)
cr_target(cr_private_channel)
cr_boundary_target(cr_private_channel)
add_executable(cernere-private-owner src/app/private_owner.cpp src/app/private_fido.cpp)
target_link_libraries(cernere-private-owner PRIVATE cr_private_channel)
cr_target(cernere-private-owner)
set_target_properties(cernere-private-owner PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
add_executable(cernere-admin src/app/admin_main.cpp src/app/private_issuer.cpp)
target_link_libraries(cernere-admin PRIVATE cr_outbound cr_private_channel)
cr_target(cernere-admin)
set_target_properties(cernere-admin PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(BUILD_TESTING AND PROJECT_IS_TOP_LEVEL)
  add_executable(private_owner_fixture src/app/private_owner.cpp tests/private_virtual.cpp)
  target_link_libraries(private_owner_fixture PRIVATE cr_private_channel)
  cr_target(private_owner_fixture)
  add_library(cr_fetch_mock OBJECT tests/fetch_mock.cpp)
  target_link_libraries(cr_fetch_mock PUBLIC cr_outbound portus::portus)
  cr_target(cr_fetch_mock)
  # 外部サービスに繋がないテスト。
  foreach(name app_browser app_consent app_oidc app_external app_glab app_logging app_notify_vob app_operator app_service_connect app_site_data app_workload core_webauthn core_jwt core_paseto core_bcrypt core_secret_box core_sql_split core_ws_protocol core_guest_slots core_client_ip core_env app_session_registry app_ws_inbox app_auth_http app_auth_code app_mfa app_commands app_chain wire_subject_ledger)
    add_executable(${name}_tests tests/${name}_tests.cpp)
    target_link_libraries(${name}_tests PRIVATE cr_app Lapilli::test_main)
    target_compile_definitions(${name}_tests PRIVATE CR_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    cr_target(${name}_tests)
    add_test(NAME cernere.${name}_tests COMMAND ${name}_tests)
  endforeach()
  # 実際の Redis / Postgres を使うテスト。CR_TEST_REDIS_URL / CR_TEST_DATABASE_URL が無ければ skip (77)。
  option(CR_DELEGATION_LAB "Isolated delegation contract and test endpoints" OFF)
  if(CR_DELEGATION_LAB)
    set_property(SOURCE src/app/passkey.cpp src/app/service_connect.cpp src/app/ws_project_session.cpp APPEND PROPERTY COMPILE_DEFINITIONS CR_DELEGATION_LAB=1)
    add_library(cr_delegation STATIC src/wire/delegation.cpp src/wire/delegation_owner.cpp src/wire/delegation_link.cpp src/wire/delegation_business.cpp)
    target_link_libraries(cr_delegation PUBLIC cr_wire Celeritas::celeritas)
    cr_target(cr_delegation)
    set(delegation_live live_delegation)
  endif()
  foreach(name ${delegation_live} live_redis live_pg live_ws live_http live_browser live_oidc live_external live_glab live_glab_chain live_notify_vob live_operator live_site_data live_parity live_workload live_service_link live_service_command live_service_subject live_service_connect)
    add_executable(${name}_tests tests/${name}_tests.cpp)
    target_link_libraries(${name}_tests PRIVATE cr_app Lapilli::test_main)
    target_compile_definitions(${name}_tests PRIVATE CR_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
    cr_target(${name}_tests)
    add_test(NAME cernere.${name}_tests COMMAND ${name}_tests)
    # どれも同じ DB の public schema を作り直すので、同時には走らせない。
    set_tests_properties(cernere.${name}_tests PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK cernere_live
      ENVIRONMENT "CR_MIGRATIONS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../migrations")
  endforeach()
  if(CR_DELEGATION_LAB)
    target_link_libraries(live_delegation_tests PRIVATE cr_delegation)
    add_test(NAME cernere.live_delegation_personal_tests COMMAND live_delegation_tests)
    set_tests_properties(cernere.live_delegation_personal_tests PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK cernere_live
      ENVIRONMENT "CR_MIGRATIONS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../migrations;CR_TEST_DELEGATION_PERSONAL=1")
  endif()
  target_link_libraries(live_browser_tests PRIVATE cernere_screen_files)
  target_link_libraries(live_service_connect_tests PRIVATE cernere_screen_files)
  foreach(name live_http live_ws app_external)
    target_link_libraries(${name}_tests PRIVATE cr_fetch_mock)
  endforeach()
  target_link_libraries(live_operator_tests PRIVATE cr_outbound)
  target_link_libraries(wire_subject_ledger_tests PRIVATE cr_wire)
  foreach(name live_service_link live_service_command live_service_subject)
    target_link_libraries(${name}_tests PRIVATE cr_wire Celeritas::celeritas)
  endforeach()
  # ブラウザで人の手順をなぞる試験。サーバの起動から後片付けまでは tests/journeys.sh がまとめて行う (ctest には載せない)。
  foreach(name login_journeys screen_journeys)
    add_executable(${name}_tests tests/${name}_tests.cpp)
    target_link_libraries(${name}_tests PRIVATE cr_app Lapilli::test_main)
    cr_target(${name}_tests)
  endforeach()
  # 利用者から届くものを読む所の fuzz (RULE_CODE_CPP §C3.8)。置いてある入力は、どの環境でも全件流す。
  # clang なら、CR_FUZZ=ON で libFuzzer の実行ファイルも作る: fuzz_<name> native/fuzz/<module>/corpus/<name>
  foreach(entry core/ws_protocol)
    cmake_path(GET entry PARENT_PATH module)
    cmake_path(GET entry FILENAME name)
    add_executable(fuzz_corpus_${name} tests/fuzz_corpus_tests.cpp fuzz/${module}/fuzz_${name}.cpp)
    target_link_libraries(fuzz_corpus_${name} PRIVATE cr_${module} Lapilli::test_main)
    target_compile_definitions(fuzz_corpus_${name} PRIVATE CR_FUZZ_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fuzz/${module}/corpus/${name}")
    cr_target(fuzz_corpus_${name})
    add_test(NAME fuzz_corpus_${name} COMMAND fuzz_corpus_${name})
    set_tests_properties(fuzz_corpus_${name} PROPERTIES LABELS sanitize)
    if(CR_FUZZ)
      add_executable(fuzz_${name} fuzz/${module}/fuzz_${name}.cpp)
      target_link_libraries(fuzz_${name} PRIVATE cr_${module})
      cr_target(fuzz_${name})
      target_compile_options(fuzz_${name} PRIVATE -fsanitize=fuzzer)
      target_link_options(fuzz_${name} PRIVATE -fsanitize=fuzzer)
    endif()
  endforeach()
  # LeakSanitizer: OpenSSL のスレッドごとの状態だけを抑止する (tests/lsan.supp)。
  if(LUDIARS_CXX_SANITIZE STREQUAL "asan-ubsan")
    get_property(cr_all_tests DIRECTORY PROPERTY TESTS)
    set_property(TEST ${cr_all_tests} APPEND PROPERTY
      ENVIRONMENT "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tests/lsan.supp:print_suppressions=0")
  endif()
endif()
