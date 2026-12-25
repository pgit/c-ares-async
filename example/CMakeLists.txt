#
# The shortest program that resolves a name, once on Corosio and once on Asio.
#
add_executable(c_ares_async_example_minimal corosio/minimal.cpp)
set_target_properties(c_ares_async_example_minimal PROPERTIES OUTPUT_NAME minimal)
target_link_libraries(c_ares_async_example_minimal PRIVATE c_ares_async::c_ares_async)

if (TARGET c_ares_async::asio)
    add_executable(c_ares_async_example_minimal_asio asio/minimal.cpp)
    set_target_properties(c_ares_async_example_minimal_asio PROPERTIES OUTPUT_NAME minimal_asio)
    target_compile_definitions(c_ares_async_example_minimal_asio PRIVATE BOOST_ASIO_NO_DEPRECATED)
    target_link_libraries(c_ares_async_example_minimal_asio PRIVATE c_ares_async::asio)
endif()

#
# The command line, once on Corosio and once on Asio as well.
#
add_subdirectory(resolve)
