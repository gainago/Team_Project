cmake_minimum_required(VERSION 3.25)
project(trassa VERSION 1.0.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
option(TRASSA_BUILD_TESTS "Build algorithm and integration tests" ON)
find_package(Drogon CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(PostgreSQL REQUIRED)
find_package(Threads REQUIRED)
find_package(h3 CONFIG REQUIRED)
find_package(Boost CONFIG QUIET)
find_package(nlohmann_json CONFIG QUIET)
find_package(xxHash CONFIG QUIET)

add_library(trassa_core
    core/common/types.cpp
    core/gis/graph.cpp
    core/gis/metro.cpp
    core/integration/mapping.cpp
    core/integration/linker.cpp
    core/integration/export.cpp
    core/sim/simulator.cpp
    core/sim/journey.cpp
    team-a/route-service/route.cpp
    team-a/route-service/manual.cpp
    team-a/route-service/evidence.cpp
    team-a/route-service/coverage.cpp
    team-b/flow-service/flow.cpp
    team-b/flow-service/quality.cpp)
target_include_directories(trassa_core PUBLIC core team-a/route-service team-b/flow-service)
target_link_libraries(trassa_core PUBLIC OpenSSL::Crypto h3::h3 Threads::Threads)
if(TARGET Boost::headers)
    target_link_libraries(trassa_core PUBLIC Boost::headers)
elseif(TARGET Boost::boost)
    target_link_libraries(trassa_core PUBLIC Boost::boost)
else()
    find_path(BOOST_HEADERS boost/graph/adjacency_list.hpp REQUIRED)
    target_include_directories(trassa_core SYSTEM PUBLIC ${BOOST_HEADERS})
endif()
if(TARGET nlohmann_json::nlohmann_json)
    target_link_libraries(trassa_core PUBLIC nlohmann_json::nlohmann_json)
else()
    find_path(JSON_HEADERS nlohmann/json.hpp REQUIRED)
    target_include_directories(trassa_core SYSTEM PUBLIC ${JSON_HEADERS})
endif()
if(TARGET xxHash::xxhash)
    target_link_libraries(trassa_core PRIVATE xxHash::xxhash)
else()
    find_path(XXHASH_HEADERS xxhash.h REQUIRED)
    target_include_directories(trassa_core SYSTEM PRIVATE ${XXHASH_HEADERS})
endif()
target_compile_options(trassa_core PRIVATE -Wall -Wextra -Wpedantic -Wno-misleading-indentation)
add_executable(trassa gateway/main.cpp gateway/postgres_store.cpp gateway/analytics_client.cpp)
target_link_libraries(trassa PRIVATE trassa_core Drogon::Drogon PostgreSQL::PostgreSQL)
if(TRASSA_BUILD_TESTS)
    enable_testing()
    if(DEFINED TRASSA_GTEST_SOURCE)
        add_subdirectory(${TRASSA_GTEST_SOURCE} ${CMAKE_BINARY_DIR}/googletest EXCLUDE_FROM_ALL)
    else()
        find_package(GTest CONFIG REQUIRED)
    endif()
    add_executable(trassa_tests tests/core_test.cpp tests/automatic_test.cpp tests/simulation_test.cpp)
    target_link_libraries(trassa_tests PRIVATE trassa_core GTest::gtest_main)
    target_compile_definitions(trassa_tests PRIVATE TRASSA_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    include(GoogleTest)
    gtest_discover_tests(trassa_tests WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
endif()
install(TARGETS trassa RUNTIME DESTINATION bin)
