cmake_minimum_required(VERSION 3.25...4.4)

#
# The version is the one in include/c_ares_async/version.hpp, which is there for a consumer of the
# headers that has no CMake package to ask -- so that is where it is said, and read from here.
#
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/include/c_ares_async/version.hpp" c_ares_async_version_h
     REGEX "^#define C_ARES_ASYNC_VERSION_(MAJOR|MINOR|PATCH|STRING) ")
foreach (part IN ITEMS MAJOR MINOR PATCH)
    if (NOT c_ares_async_version_h MATCHES "C_ARES_ASYNC_VERSION_${part} ([0-9]+)")
        message(FATAL_ERROR "include/c_ares_async/version.hpp has no C_ARES_ASYNC_VERSION_${part}")
    endif()
    list(APPEND c_ares_async_version ${CMAKE_MATCH_1})
endforeach()
list(JOIN c_ares_async_version "." c_ares_async_version)
if (NOT c_ares_async_version_h MATCHES "C_ARES_ASYNC_VERSION_STRING \"${c_ares_async_version}\"")
    message(FATAL_ERROR "include/c_ares_async/version.hpp: C_ARES_ASYNC_VERSION_STRING is not "
                        "\"${c_ares_async_version}\", which its numbers say")
endif()

project(
    c_ares_async
    VERSION ${c_ares_async_version}
    DESCRIPTION "c-ares name resolution in coroutines, on Corosio or Asio"
    HOMEPAGE_URL "https://github.com/pgit/c-ares-async"
    LANGUAGES CXX)

if (WIN32)
    message(FATAL_ERROR "c_ares_async waits on its sockets as POSIX descriptors, which Windows "
                        "does not have.")
endif()

# there are no C++ modules in here, so there is nothing for CMake to scan the sources for
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)

# --------------------------------------------------------------------------------------------------
#
# Options. Tests, examples and documentation are the business of whoever works on the library
# itself, so they are only on by default where this is the top-level project -- not where it came
# in through add_subdirectory() or FetchContent.
#
# Nothing in here sets a compiler, a standard library or warning flags: that is up to the one who
# builds, and CMakePresets.json has what this repository is developed with.
#

if (PROJECT_IS_TOP_LEVEL AND (NOT DEFINED BUILD_TESTING OR BUILD_TESTING))
    set(c_ares_async_tests_default ON)
else()
    set(c_ares_async_tests_default OFF)
endif()

option(C_ARES_ASYNC_BUILD_TESTS "Build the tests of c_ares_async" ${c_ares_async_tests_default})
option(C_ARES_ASYNC_BUILD_EXAMPLES "Build the examples of c_ares_async" ${PROJECT_IS_TOP_LEVEL})
option(C_ARES_ASYNC_BUILD_DOCS
       "Build the code of the guide, and add the 'docs' target where Doxygen and Python are there"
       ${PROJECT_IS_TOP_LEVEL})
#
# The library is the same on either event loop, as that is up to the backend a resolver is made
# with. The tests are run on one of them at a time.
#
set(C_ARES_ASYNC_TEST_EVENT_LOOP "COROSIO" CACHE STRING
    "Event loop that the tests of c_ares_async have the resolver on: COROSIO or ASIO")
set_property(CACHE C_ARES_ASYNC_TEST_EVENT_LOOP PROPERTY STRINGS COROSIO ASIO)

option(C_ARES_ASYNC_INSTALL "Generate the install rules of c_ares_async" ${PROJECT_IS_TOP_LEVEL})

#
# c-ares has no DNS over TLS of its own -- see src/tls_transport.hpp. Either library will do:
# the transport sticks to the OpenSSL API that AWS-LC implements as well, and tells the two apart
# by the headers it sees. What is chosen here is what the targets link.
#
set(C_ARES_ASYNC_TLS "OpenSSL" CACHE STRING "TLS library to link: OpenSSL or AWS-LC")
set_property(CACHE C_ARES_ASYNC_TLS PROPERTY STRINGS OpenSSL AWS-LC)

#
# c-ares has no DNS over QUIC or DNS over HTTPS either -- see src/anyhttp_transport.hpp. Those
# take a QUIC stack and an HTTP client, which are anyhttp's: it is fetched and built as part of this
# build, for Corosio, and is part of the library then, which nobody sees from the outside. It takes
# OpenSSL only, and they are there on Corosio's event loop only, not on Asio's.
#
option(C_ARES_ASYNC_ANYHTTP
       "Build DNS over QUIC (RFC 9250) and DNS over HTTPS (RFC 8484) in, with anyhttp"
       OFF)

#
# Leaves the targets a fetched dependency has made, in its directory and below, out of
# compile_commands.json. clangd would index their sources along with this project's, and would give
# a header of this project the flags of one of theirs with a similar name: resolver.hpp got
# those of Corosio's resolver.cpp, without this project's include directory. It is the property of
# each target, as the variable CMAKE_EXPORT_COMPILE_COMMANDS is no help: anyhttp sets it itself.
#
function(c_ares_async_skip_compile_commands directory)
    get_property(targets DIRECTORY "${directory}" PROPERTY BUILDSYSTEM_TARGETS)
    if (targets)
        set_target_properties(${targets} PROPERTIES EXPORT_COMPILE_COMMANDS OFF)
    endif()
    get_property(subdirectories DIRECTORY "${directory}" PROPERTY SUBDIRECTORIES)
    foreach (subdirectory IN LISTS subdirectories)
        c_ares_async_skip_compile_commands("${subdirectory}")
    endforeach()
endfunction()

# --------------------------------------------------------------------------------------------------
#
# Dependencies. The versions are kept in variables because the package configuration file asks
# for the same ones again, on behalf of whoever uses the installed headers.
#
set(C_ARES_ASYNC_BOOST_VERSION 1.88)
set(C_ARES_ASYNC_CARES_VERSION 1.34) # ares_process_fds() was added in 1.34
set(C_ARES_ASYNC_OPENSSL_VERSION 3.2) # SSL_get0_group_name() was added in 3.2

find_package(Threads REQUIRED)
find_package(c-ares ${C_ARES_ASYNC_CARES_VERSION} CONFIG REQUIRED)

#
# Pinned: both are pre-release and change their API on 'develop' without notice, so moving a pin is
# a commit of its own. They are built as part of this build, from their sources, unless whoever
# brought this in has done so already, and are not installed along with the library -- a consumer of
# the installed package brings its own, see cmake/c_ares_async-config.cmake.in.
#
# The pins are anyhttp's, at the commit pinned below: with C_ARES_ASYNC_ANYHTTP, anyhttp is built on
# these two, as they are declared first, and its own declarations of them are not used.
#
set(C_ARES_ASYNC_CAPY_COMMIT 41298876bbe8f520ede7f9f7170ff239a92d8b72)
set(C_ARES_ASYNC_COROSIO_COMMIT c54007a0e6f075d73bdd65772ffe2b9aba614ff4)

if (NOT TARGET Boost::corosio OR NOT TARGET Boost::capy)
    include(FetchContent)
    foreach (option TESTS EXAMPLES BENCH)
        set(BOOST_CAPY_BUILD_${option} OFF CACHE BOOL "" FORCE)
        set(BOOST_COROSIO_BUILD_${option} OFF CACHE BOOL "" FORCE)
    endforeach()
    FetchContent_Declare(
        capy
        GIT_REPOSITORY https://github.com/cppalliance/capy.git
        GIT_TAG ${C_ARES_ASYNC_CAPY_COMMIT}
        EXCLUDE_FROM_ALL)
    FetchContent_Declare(
        corosio
        GIT_REPOSITORY https://github.com/cppalliance/corosio.git
        GIT_TAG ${C_ARES_ASYNC_COROSIO_COMMIT}
        EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(capy corosio)
    c_ares_async_skip_compile_commands("${capy_SOURCE_DIR}")
    c_ares_async_skip_compile_commands("${corosio_SOURCE_DIR}")

    #
    # The library may well be linked into a shared library -- the tests make one -- and Capy and
    # Corosio go in there with it, so they have to be position-independent code, which a static
    # library is not by default.
    #
    set_target_properties(boost_capy boost_corosio PROPERTIES POSITION_INDEPENDENT_CODE ON)
endif()

#
# Asio is what the bridge is for, c_ares_async::asio, which is there wherever Boost is. The library
# itself does without.
#
find_package(Boost ${C_ARES_ASYNC_BOOST_VERSION} QUIET)

#
# https://github.com/c-ares/c-ares/security/advisories/GHSA-6wfj-rwm7-3542 is a use-after-free in
# the completion of a query, which an application calling ares_cancel() can trigger -- and
# cancelling an operation of the resolver does exactly that.
#
if (c-ares_VERSION VERSION_LESS 1.34.7)
    message(WARNING "c-ares ${c-ares_VERSION} is affected by GHSA-6wfj-rwm7-3542, a use-after-free "
                    "that cancelling a lookup can trigger. It is fixed in c-ares 1.34.7.")
endif()

if (C_ARES_ASYNC_TLS STREQUAL "OpenSSL")
    find_package(OpenSSL ${C_ARES_ASYNC_OPENSSL_VERSION} REQUIRED)
    set(c_ares_async_tls_libraries OpenSSL::SSL OpenSSL::Crypto)
    message(STATUS "c_ares_async: using TLS library OpenSSL ${OPENSSL_VERSION}")
elseif (C_ARES_ASYNC_TLS STREQUAL "AWS-LC")
    # ssl_ROOT says where it is installed, and finds 'crypto' for ssl-config.cmake as well
    find_package(ssl CONFIG REQUIRED)
    set(c_ares_async_tls_libraries AWS::ssl)
    message(STATUS "c_ares_async: using TLS library AWS-LC (${ssl_DIR})")
else()
    message(FATAL_ERROR "C_ARES_ASYNC_TLS is '${C_ARES_ASYNC_TLS}', expected OpenSSL or AWS-LC")
endif()

#
# anyhttp, for its QUIC and its HTTP client. Pinned, as Capy and Corosio are: at the merge of
# https://github.com/pgit/anyhttp/pull/77, which moved its Capy and Corosio to their develop tips of
# 2026-12-17, the ones pinned above. https://github.com/pgit/anyhttp/pull/76 before that has an
# HTTP/1.1 connection whose peer answers the close_notify with a FIN alone end without a warning,
# and https://github.com/pgit/anyhttp/pull/74 has Server, Session and quic::Connection join what they
# run in the background (https://github.com/pgit/anyhttp/issues/73). Before that, the merge of
# https://github.com/pgit/anyhttp/pull/67 moved its Capy and Corosio to the pins of 2026-12-04.
# https://github.com/pgit/anyhttp/pull/66 before that has a submit() over HTTP/3 wait for the server
# to allow another stream where nothing of the session is held any more -- DNS over HTTPS on HTTP/3
# at the server's limit. https://github.com/pgit/anyhttp/pull/62 before that has server::Config say
# what to offer over TLS, for the tests of DNS over HTTPS on HTTP/1.1, and
# https://github.com/pgit/anyhttp/pull/61 before that
# has client::Config and quic::Config take the local address as a string and the port apart from
# it, and https://github.com/pgit/anyhttp/pull/59 has client::Config take a local address and be
# told not to verify the certificate, as DNS over HTTPS needs. Before that,
# https://github.com/pgit/anyhttp/pull/56 has quic::Config take a local address and a device to
# send from. https://github.com/pgit/anyhttp/pull/55 before that has open_stream() wait
# for the server to allow another stream, https://github.com/pgit/anyhttp/pull/51 moved its Capy
# and Corosio to the pins above, and https://github.com/pgit/anyhttp/pull/50 is what DNS over QUIC
# needs of quic::connect() -- connecting to an address while verifying the certificate for a name
# given apart from it, and not verifying at all. It fetches Capy and Boost.HTTP in turn, which its
# HTTP/1.1 is built on, and on Corosio Corosio, at pins of its own where nobody has declared them
# before. As a subproject it is the library and nothing else -- no tests, no programs, no install
# rules.
#
# anyhttp is built for one runtime, which has to be Corosio. Where whoever brought this in has made
# anyhttp::anyhttp already, it is theirs, and src/anyhttp_transport.hpp checks that as well.
#
if (C_ARES_ASYNC_ANYHTTP)
    #
    # Corosio's openssl_stream, which anyhttp has, uses the zero-copy BIO pair API (BIO_nwrite0),
    # which AWS-LC lacks.
    #
    if (NOT C_ARES_ASYNC_TLS STREQUAL "OpenSSL")
        message(FATAL_ERROR "C_ARES_ASYNC_ANYHTTP needs C_ARES_ASYNC_TLS=OpenSSL, as anyhttp does "
                            "not take AWS-LC on Corosio")
    endif()

    if (NOT TARGET anyhttp::anyhttp)
        include(FetchContent)
        set(ANYHTTP_API "COROSIO" CACHE STRING "" FORCE)
        # the very same TLS library, which ngtcp2's crypto backend has to agree with
        set(TLS_LIBRARY "${C_ARES_ASYNC_TLS}" CACHE STRING "" FORCE)
        FetchContent_Declare(
            anyhttp
            GIT_REPOSITORY https://github.com/pgit/anyhttp.git
            GIT_TAG c03220c4ccd4d4a9e3446eb9f9ff78d839046698
            EXCLUDE_FROM_ALL)
        FetchContent_MakeAvailable(anyhttp)
        c_ares_async_skip_compile_commands("${anyhttp_SOURCE_DIR}")
    elseif (DEFINED ANYHTTP_API AND NOT ANYHTTP_API STREQUAL "COROSIO")
        message(FATAL_ERROR "anyhttp::anyhttp is built for ANYHTTP_API=${ANYHTTP_API}, and "
                            "C_ARES_ASYNC_ANYHTTP needs it for COROSIO")
    endif()
endif()

# --------------------------------------------------------------------------------------------------
#
# The library: c_ares_async::c_ares_async, which is what a program links. Static, or shared with
# BUILD_SHARED_LIBS. Its interface is Capy's and Corosio's, and the status codes of c-ares; the TLS
# library and anyhttp are its own business.
#
add_library(
    c_ares_async
    src/address.hpp
    src/background.hpp
    src/completion.hpp
    src/corosio_backend.cpp
    src/error.cpp
    src/keylog.hpp
    src/log.hpp
    src/resolver.cpp
    src/server_list.cpp
    src/server_list.hpp
    src/socket_functions.cpp
    src/socket_functions.hpp
    src/tls_transport.cpp
    src/tls_transport.hpp)
add_library(c_ares_async::c_ares_async ALIAS c_ares_async)

target_sources(
    c_ares_async
    PUBLIC FILE_SET HEADERS
           BASE_DIRS include
           FILES include/c_ares_async.hpp
                 include/c_ares_async/error.hpp
                 include/c_ares_async/ext/asio/capy_spawn.hpp
                 include/c_ares_async/ext/asio/executor.hpp
                 include/c_ares_async/ext/asio/io_backend.hpp
                 include/c_ares_async/ext/asio/use_capy.hpp
                 include/c_ares_async/ext/corosio/io_backend.hpp
                 include/c_ares_async/formatter.hpp
                 include/c_ares_async/https_record.hpp
                 include/c_ares_async/io_backend.hpp
                 include/c_ares_async/logging.hpp
                 include/c_ares_async/resolver.hpp
                 include/c_ares_async/tls_options.hpp
                 include/c_ares_async/types.hpp
                 include/c_ares_async/version.hpp)

target_compile_features(c_ares_async PUBLIC cxx_std_20)

#
# Capy and Corosio are not installed along with the library, so what is exported cannot name them:
# the package configuration file adds them back.
#
target_link_libraries(
    c_ares_async
    PUBLIC c-ares::cares $<BUILD_INTERFACE:Boost::corosio> $<BUILD_INTERFACE:Boost::capy>
           Threads::Threads
    PRIVATE ${c_ares_async_tls_libraries})

# it may end up in a shared library, as Capy and Corosio may
set_target_properties(
    c_ares_async PROPERTIES POSITION_INDEPENDENT_CODE ON VERSION ${PROJECT_VERSION}
                            SOVERSION ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR})

if (C_ARES_ASYNC_ANYHTTP)
    target_sources(
        c_ares_async PRIVATE src/anyhttp_bridge.hpp src/anyhttp_transport.cpp
                             src/anyhttp_transport.hpp src/doh_bridge.hpp src/doq_bridge.hpp)
    target_link_libraries(c_ares_async PRIVATE anyhttp::anyhttp)
    target_compile_definitions(c_ares_async PRIVATE C_ARES_ASYNC_ANYHTTP=1)
endif()

#
# And the bridge for a program that is Asio's, which is headers: the backend that has a resolver
# wait on Asio's event loop, and capy_spawn(). Those are in ext/asio.
#
if (TARGET Boost::headers)
    add_library(c_ares_async_asio INTERFACE)
    add_library(c_ares_async::asio ALIAS c_ares_async_asio)
    target_link_libraries(c_ares_async_asio INTERFACE c_ares_async Boost::headers)
else()
    message(STATUS "c_ares_async: no c_ares_async::asio, as that takes Boost")
endif()

# --------------------------------------------------------------------------------------------------

#
# anyhttp is not installed, and a static library does not have it in it. So there is no package of a
# build with it, only the library as part of somebody's build.
#
if (C_ARES_ASYNC_INSTALL AND C_ARES_ASYNC_ANYHTTP)
    message(STATUS "c_ares_async: no install rules, as C_ARES_ASYNC_ANYHTTP is on")
elseif (C_ARES_ASYNC_INSTALL)
    include(cmake/install.cmake)
endif()

if (C_ARES_ASYNC_BUILD_EXAMPLES)
    add_subdirectory(example)
endif()

if (C_ARES_ASYNC_BUILD_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()

if (C_ARES_ASYNC_BUILD_DOCS)
    add_subdirectory(doc)
endif()
