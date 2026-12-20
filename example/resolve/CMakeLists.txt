#
# The command line needs two libraries that c_ares_async itself has no use for. Where they are
# missing it is this example that is left out, not the build that fails.
#
find_package(Boost ${C_ARES_ASYNC_BOOST_VERSION} QUIET COMPONENTS program_options)
find_package(spdlog QUIET)

if (NOT TARGET Boost::program_options OR NOT TARGET spdlog::spdlog_header_only)
    message(STATUS "c_ares_async: leaving out the 'resolve' examples, which need "
                   "Boost.ProgramOptions and spdlog")
    return()
endif()

#
# The command line and the output, which know no event loop.
#
add_library(c_ares_async_example_resolve_common STATIC config.cpp config.hpp report.cpp report.hpp
                                                       utils.hpp)
target_compile_features(c_ares_async_example_resolve_common PUBLIC cxx_std_23)
target_include_directories(c_ares_async_example_resolve_common PUBLIC ..)

# spdlog formats with <format>, there is no fmtlib in here
target_compile_definitions(c_ares_async_example_resolve_common PUBLIC SPDLOG_USE_STD_FORMAT)

target_link_libraries(
    c_ares_async_example_resolve_common
    PUBLIC c_ares_async::c_ares_async spdlog::spdlog_header_only Threads::Threads
    PRIVATE Boost::program_options)

#
# The program, which is on Corosio, and its port to Asio. They are next to the minimal ones.
#
add_executable(resolve ../corosio/resolve.cpp)
target_link_libraries(resolve PRIVATE c_ares_async_example_resolve_common)

if (TARGET c_ares_async::asio)
    add_executable(resolve_asio ../asio/resolve.cpp)
    target_compile_definitions(resolve_asio PRIVATE BOOST_ASIO_NO_DEPRECATED)
    target_link_libraries(resolve_asio PRIVATE c_ares_async_example_resolve_common
                                               c_ares_async::asio)
endif()
