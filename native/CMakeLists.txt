# Cernere の C++ 版 (Node/TypeScript サーバの移植先)。移植の正本の対応表は PORTING.md。
#
# 依存は LUDIARS の C++ 移植 (job cpp-node-20261030) と同じ閉じた許可リスト:
#   C++23 標準ライブラリ / OS API / Boost 1.87.0 のヘッダ (Asio・Beast) / nlohmann_json 3.11.3 /
#   OpenSSL 3 / libpq / Lorica / Portus (SES)。共通部品は Lapilli native (Lapilli::core / crypto) から取る。
# これ以外 (hiredis・uWebSockets・ORM 等) は足さない。Redis の RESP は io/redis で自前に持つ。
cmake_minimum_required(VERSION 3.24)
project(CernereNative VERSION 0.1.0 LANGUAGES CXX)
# 標準は RULE_CODE_CPP §C4.1 に従い最上位の LUDIARS_CXX_STANDARD で決める (許可値 20 / 23)。
# Cernere は C++23 を選ぶ。C++23 の言語・ライブラリ機能を使うかは §C1.7 の採否表に従う (現状は未確認 = 使わない)。
set(LUDIARS_CXX_STANDARD 23 CACHE STRING "C++ standard for LUDIARS targets (20 or 23)")
set_property(CACHE LUDIARS_CXX_STANDARD PROPERTY STRINGS 20 23)
if(NOT LUDIARS_CXX_STANDARD MATCHES "^(20|23)$")
  message(FATAL_ERROR "LUDIARS_CXX_STANDARD must be 20 or 23 (got '${LUDIARS_CXX_STANDARD}')")
endif()
set(CMAKE_CXX_STANDARD ${LUDIARS_CXX_STANDARD})
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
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
  GIT_TAG 8ca65b83061d828f2b4cb044c50e0ba20214e64e OVERRIDE_FIND_PACKAGE)
FetchContent_MakeAvailable(lorica)
set(PORTUS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(PORTUS_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PORTUS_WITH_POSTGRES OFF CACHE STRING "" FORCE)
FetchContent_Declare(portus GIT_REPOSITORY https://github.com/LUDIARS/Portus.git
  GIT_TAG 4db217d0001663c44a9a75243d57fb59940292a8 SOURCE_SUBDIR cpp)
FetchContent_MakeAvailable(portus)

# Lapilli native。Lorica / nlohmann_json / Boost ヘッダは Lapilli の依存宣言 (固定の版・SHA256) を通して入る。
# ローカルの checkout は -DLAPILLI_SOURCE_DIR=<Lapilli>、無ければ固定コミットを取得する。
# Lorica は Lapilli が固定する版 (8ca65b8) がそのまま入る。Lapilli ddb3a35 以降は Lorica の main
# (input_budget の代入の削除) に追随したので、Cernere 側で別の版を指定しない。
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

if(MSVC)
  set(CR_WARNINGS /W4 /permissive- /utf-8)
else()
  set(CR_WARNINGS -Wall -Wextra -Wpedantic)
endif()

set(CR_SANITIZE "" CACHE STRING "Sanitizers for test builds (address,undefined | thread | empty)")

# cr_target(<target>): 警告・Lorica のハードニング・サニタイザを 1 か所で入れる。
function(cr_target target)
  target_compile_options(${target} PRIVATE ${CR_WARNINGS})
  target_link_libraries(${target} PRIVATE Lorica::boundary)
  lorica_harden_target(${target})
  if(CR_SANITIZE)
    target_compile_options(${target} PRIVATE -fsanitize=${CR_SANITIZE} -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE -fsanitize=${CR_SANITIZE})
  endif()
endfunction()

# Keep the static Portus library small in Release (including the generated Augur runtime).
target_compile_options(portus PRIVATE $<$<AND:$<CONFIG:Release>,$<CXX_COMPILER_ID:GNU>>:-Os>)
if(CR_SANITIZE)
  target_compile_options(portus PRIVATE -fsanitize=${CR_SANITIZE} -fno-omit-frame-pointer)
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
  src/core/ws_protocol.cpp
  src/core/guest_slots.cpp
  src/core/client_ip.cpp
  src/core/time.cpp)
target_include_directories(cr_core PUBLIC src PRIVATE ${CR_CRYPT_INCLUDE})
target_link_libraries(cr_core PUBLIC Lapilli::core Lapilli::crypto nlohmann_json::nlohmann_json OpenSSL::Crypto ${CR_LIBCRYPT})
cr_target(cr_core)

# 外部 I/O (Redis・Postgres・migration)。
add_library(cr_io STATIC
  src/io/redis.cpp
  src/io/pg.cpp
  src/io/migrate.cpp)
target_link_libraries(cr_io PUBLIC cr_core PostgreSQL::PostgreSQL lapilli_boost OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
cr_target(cr_io)

# サーバ本体 (セッション・WS・dispatch)。
add_library(cr_app STATIC
  src/app/config.cpp
  src/app/logging.cpp
  src/app/user_session.cpp
  src/app/session_store.cpp
  src/app/session_registry.cpp
  src/app/dispatch.cpp
  src/app/commands_self.cpp
  src/app/commands_project.cpp
  src/app/project_schema.cpp
  src/app/auth_code.cpp
  src/app/composite.cpp
  src/app/auth_http.cpp
  src/app/mfa.cpp
  src/app/passkey.cpp
  src/app/pairing.cpp
  src/app/device.cpp
  src/app/device_proof.cpp
  src/app/service.cpp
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
  src/app/signing_keys.cpp
  src/app/google_oidc.cpp
  src/app/oauth_link.cpp
  src/app/notify.cpp
  src/app/glab.cpp
  src/app/operator_tools.cpp
  src/app/preflight.cpp
  src/app/site_data.cpp
  src/app/vob.cpp
  src/app/workload.cpp
  src/app/workload_listener.cpp
  src/app/vob_settings.cpp
  src/app/edge_bindings.cpp
  src/app/edge_login.cpp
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
  src/app/http_upgrade.cpp
  src/app/ws_channel.cpp
  src/app/ws_composite_session.cpp
  src/app/ws_inbox.cpp
  src/app/ws_project_session.cpp
  src/app/ws_server.cpp
  src/app/ws_user_session.cpp)
target_link_libraries(cr_app PUBLIC cr_io Lapilli::net PRIVATE portus::portus)
cr_target(cr_app)

add_library(cr_ses STATIC src/app/ses.cpp src/app/outbound.cpp)
target_link_libraries(cr_ses PUBLIC cr_app PRIVATE portus::portus)
cr_target(cr_ses)

add_executable(cernere-server src/app/server_main.cpp)
target_link_libraries(cernere-server PRIVATE cr_ses)
cr_target(cernere-server)
set_target_properties(cernere-server PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

add_executable(cernere-migrate src/app/migrate_main.cpp)
target_link_libraries(cernere-migrate PRIVATE cr_app)
cr_target(cernere-migrate)
set_target_properties(cernere-migrate PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

add_executable(cernere-admin src/app/admin_main.cpp)
target_link_libraries(cernere-admin PRIVATE cr_ses)
cr_target(cernere-admin)
set_target_properties(cernere-admin PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

if(BUILD_TESTING AND PROJECT_IS_TOP_LEVEL)
  add_library(cr_ses_mock OBJECT tests/ses_mock.cpp)
  target_link_libraries(cr_ses_mock PUBLIC cr_ses portus::portus)
  cr_target(cr_ses_mock)
  # 外部サービスに繋がないテスト。
  foreach(name app_consent app_oidc app_external app_glab app_logging app_notify_vob app_operator app_site_data app_workload core_webauthn core_jwt core_paseto core_bcrypt core_secret_box core_sql_split core_ws_protocol core_guest_slots core_client_ip core_env app_session_registry app_ws_inbox app_auth_http app_auth_code app_mfa app_commands)
    add_executable(${name}_tests tests/${name}_tests.cpp)
    target_link_libraries(${name}_tests PRIVATE cr_app Lapilli::test_main)
    cr_target(${name}_tests)
    add_test(NAME cernere.${name}_tests COMMAND ${name}_tests)
  endforeach()
  # 実際の Redis / Postgres を使うテスト。CR_TEST_REDIS_URL / CR_TEST_DATABASE_URL が無ければ skip (77)。
  foreach(name live_redis live_pg live_ws live_http live_oidc live_external live_glab live_notify_vob live_operator live_site_data live_parity live_workload)
    add_executable(${name}_tests tests/${name}_tests.cpp)
    target_link_libraries(${name}_tests PRIVATE cr_app Lapilli::test_main)
    cr_target(${name}_tests)
    add_test(NAME cernere.${name}_tests COMMAND ${name}_tests)
    # どれも同じ DB の public schema を作り直すので、同時には走らせない。
    set_tests_properties(cernere.${name}_tests PROPERTIES SKIP_RETURN_CODE 77 RESOURCE_LOCK cernere_live
      ENVIRONMENT "CR_MIGRATIONS_DIR=${CMAKE_CURRENT_SOURCE_DIR}/../migrations")
  endforeach()
  foreach(name live_http live_ws app_external)
    target_link_libraries(${name}_tests PRIVATE cr_ses_mock)
  endforeach()
  target_link_libraries(live_operator_tests PRIVATE cr_ses)
  # Portus caches credentials per process. Keep providers and failure cases independent.
  add_executable(app_ses_tests tests/app_ses_tests.cpp)
  target_link_libraries(app_ses_tests PRIVATE cr_ses_mock Lapilli::test_main)
  cr_target(app_ses_tests)
  foreach(provider ENV FILE IMDS NONE EXPIRED)
    add_test(NAME cernere.app_ses_tests.${provider} COMMAND app_ses_tests)
    set_tests_properties(cernere.app_ses_tests.${provider} PROPERTIES ENVIRONMENT "CR_SES_FIXTURE=${provider}")
  endforeach()
  # LeakSanitizer: OpenSSL のスレッドごとの状態だけを抑止する (tests/lsan.supp)。
  if(CR_SANITIZE MATCHES "address")
    get_property(cr_all_tests DIRECTORY PROPERTY TESTS)
    set_property(TEST ${cr_all_tests} APPEND PROPERTY
      ENVIRONMENT "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tests/lsan.supp:print_suppressions=0")
  endif()
endif()
