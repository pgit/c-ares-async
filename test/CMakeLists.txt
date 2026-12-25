#
# GoogleTest comes from wherever it is installed, and from its release archive where it is not.
# Nothing of it is installed along with the library either way.
#
include(FetchContent)

FetchContent_Declare(
    googletest
    URL https://github.com/google/googletest/releases/download/v1.18.0/googletest-1.18.0.tar.gz
    URL_HASH SHA256=6e3191c1455468b3fc35a417fb565c1c5071aee1b7e7f85e30cf48a98d37d8b5
    FIND_PACKAGE_ARGS NAMES GTest)

set(INSTALL_GTEST OFF)
FetchContent_MakeAvailable(googletest)

# --------------------------------------------------------------------------------------------------
#
# The tests ask a DNS server of their own on the loopback interface, see fake_dns_server.hpp, so
# they need no network and say the same wherever they run. The fake DNS server is Asio's, so the
# tests need Boost, which the library does not.
#
find_package(Boost ${C_ARES_ASYNC_BOOST_VERSION} REQUIRED)

if (NOT TARGET c_ares_async::asio)
    message(FATAL_ERROR "The tests of c_ares_async need Boost, for c_ares_async::asio")
endif()

#
# What both test programs have: the fake server, which speaks TLS as well, with the same library
# the resolver links, and DNS over QUIC and DNS over HTTPS where the library has them, with
# anyhttp's server. Some of the tests are about what is in src/.
#
add_library(c_ares_async_test_support STATIC fake_dns_server.cpp fake_dns_server.hpp
                                             test_certificate.cpp test_certificate.hpp)
target_compile_definitions(c_ares_async_test_support PUBLIC BOOST_ASIO_NO_DEPRECATED)
target_include_directories(c_ares_async_test_support PUBLIC ../src)
target_link_libraries(
    c_ares_async_test_support PUBLIC c_ares_async::asio GTest::gmock ${c_ares_async_tls_libraries}
                                     Threads::Threads)
if (C_ARES_ASYNC_ANYHTTP)
    target_compile_definitions(c_ares_async_test_support PUBLIC C_ARES_ASYNC_ANYHTTP=1)
    target_link_libraries(c_ares_async_test_support PUBLIC anyhttp::anyhttp)
endif()

#
# The tests that have the resolver on an event loop, which is Corosio's or Asio's as
# C_ARES_ASYNC_TEST_EVENT_LOOP says when they run, see event_loop_fixture.hpp. ctest runs each of
# them on both, the second time with "asio/" in front of its name.
#
add_executable(
    c_ares_async_tests
    event_loop_fixture.hpp
    https_test.cpp
    keylog.hpp
    resolver_fixture.hpp
    resolver_test.cpp
    threads_test.cpp
    tls_test.cpp)
if (C_ARES_ASYNC_ANYHTTP)
    target_sources(c_ares_async_tests PRIVATE doh_test.cpp quic_test.cpp)
endif()
target_link_libraries(c_ares_async_tests PRIVATE c_ares_async_test_support GTest::gtest_main)

#
# The tests that are the same whatever the loop, or about one of them in particular, which they
# say themselves -- those in corosio/ and asio/ -- or about both at once. ctest runs them once.
#
add_executable(
    c_ares_async_tests_once
    asio/capy_spawn_test.cpp
    asio/run.hpp
    both_loops_test.cpp
    corosio/stop_test.cpp
    error_test.cpp
    server_list_test.cpp
    shared_library.hpp
    shared_library_test.cpp)
target_link_libraries(c_ares_async_tests_once PRIVATE c_ares_async_test_support GTest::gtest_main)

#
# The library linked into a shared library, which shows nothing but what it has to. What comes out
# of it has to be the same as what the tests make themselves, see shared_library_test.cpp.
#
add_library(c_ares_async_test_shared_library SHARED shared_library.cpp shared_library.hpp)
target_link_libraries(c_ares_async_test_shared_library PRIVATE c_ares_async::c_ares_async)
set_target_properties(c_ares_async_test_shared_library PROPERTIES CXX_VISIBILITY_PRESET hidden
                                                                  VISIBILITY_INLINES_HIDDEN ON)
target_link_libraries(c_ares_async_tests_once PRIVATE c_ares_async_test_shared_library)

#
# What happens to work that is started on what capy::this_coro::executor yields and not waited for,
# and what to do instead, with Capy and Corosio alone -- and the same on Asio, with Asio alone. The
# Corosio one ends with a case that reads freed memory, on purpose. So they are built with the tests
# to keep them compiling, and run by hand. See the sources.
#
add_executable(c_ares_async_test_this_coro_executor corosio/this_coro_executor.cpp)
target_link_libraries(c_ares_async_test_this_coro_executor PRIVATE Boost::corosio Boost::capy)
set_target_properties(c_ares_async_test_this_coro_executor PROPERTIES OUTPUT_NAME
                                                                      this_coro_executor)

add_executable(c_ares_async_test_this_coro_executor_asio asio/this_coro_executor.cpp)
target_link_libraries(c_ares_async_test_this_coro_executor_asio PRIVATE Boost::headers
                                                                        Threads::Threads)
target_compile_features(c_ares_async_test_this_coro_executor_asio PRIVATE cxx_std_20)
# every frame freed as it goes, for AddressSanitizer to see
target_compile_definitions(
    c_ares_async_test_this_coro_executor_asio
    PRIVATE BOOST_ASIO_NO_DEPRECATED BOOST_ASIO_DISABLE_AWAITABLE_FRAME_RECYCLING)
set_target_properties(c_ares_async_test_this_coro_executor_asio PROPERTIES OUTPUT_NAME
                                                                           this_coro_executor_asio)

include(GoogleTest)
gtest_discover_tests(
    c_ares_async_tests DISCOVERY_TIMEOUT 60
    PROPERTIES TIMEOUT 120 ENVIRONMENT C_ARES_ASYNC_TEST_EVENT_LOOP=COROSIO LABELS corosio)
gtest_discover_tests(
    c_ares_async_tests TEST_PREFIX "asio/" DISCOVERY_TIMEOUT 60
    PROPERTIES TIMEOUT 120 ENVIRONMENT C_ARES_ASYNC_TEST_EVENT_LOOP=ASIO LABELS asio)
gtest_discover_tests(c_ares_async_tests_once DISCOVERY_TIMEOUT 60 PROPERTIES TIMEOUT 120)

# --------------------------------------------------------------------------------------------------

#
# Every public header has to compile when it is the only one included: each of them in a
# translation unit of its own, made here. A pool of four keeps the compilers that run at the same
# time to what the memory takes, while the other tests run as well.
#
# None of them may bring Asio along, but for those of the bridge: a program that names nothing of
# Asio is to compile nothing of it.
#
get_target_property(c_ares_async_header_set c_ares_async HEADER_SET)
set(c_ares_async_header_sources)
foreach (header IN LISTS c_ares_async_header_set)
    file(RELATIVE_PATH include "${PROJECT_SOURCE_DIR}/include" "${header}")

    set(content "#include <${include}>\n")
    if (NOT include MATCHES "^c_ares_async/ext/asio/")
        string(APPEND content "\n#if defined(BOOST_ASIO_VERSION)\n"
                              "#error \"<${include}> brings Asio along\"\n#endif\n")
    endif()

    string(MAKE_C_IDENTIFIER "${include}" name)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/headers/${name}.cpp")
    file(CONFIGURE OUTPUT "${source}" CONTENT "${content}")
    list(APPEND c_ares_async_header_sources "${source}")
endforeach()

add_library(c_ares_async_header_test OBJECT EXCLUDE_FROM_ALL ${c_ares_async_header_sources})
target_link_libraries(c_ares_async_header_test PRIVATE c_ares_async::asio)
target_compile_definitions(c_ares_async_header_test PRIVATE BOOST_ASIO_NO_DEPRECATED)

set_property(GLOBAL APPEND PROPERTY JOB_POOLS c_ares_async_header_test=4)
set_target_properties(c_ares_async_header_test PROPERTIES JOB_POOL_COMPILE c_ares_async_header_test)

add_test(NAME headers.self_contained
         COMMAND "${CMAKE_COMMAND}" --build "${PROJECT_BINARY_DIR}" --config $<CONFIG> --target
                 c_ares_async_header_test)

if (C_ARES_ASYNC_INSTALL AND NOT C_ARES_ASYNC_ANYHTTP)
    include(cmake_test.cmake)
endif()
