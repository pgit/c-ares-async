#
# The shortest program that resolves a name, which is also the one the README shows. There is one
# for each runtime, as that is what the two spellings of the API are there to be looked at.
#
add_executable(c_ares_async_example_minimal ${c_ares_async_runtime}/minimal.cpp)
set_target_properties(c_ares_async_example_minimal PROPERTIES OUTPUT_NAME minimal)
target_link_libraries(c_ares_async_example_minimal PRIVATE ${c_ares_async_target})

#
# And the same resolver as on Corosio, in a program that is Asio's: the bridge of ext/asio.
#
if (c_ares_async_runtime STREQUAL "corosio" AND TARGET Boost::headers)
    add_executable(c_ares_async_example_minimal_asio_backend asio_backend/minimal.cpp)
    set_target_properties(c_ares_async_example_minimal_asio_backend
                          PROPERTIES OUTPUT_NAME minimal_asio_backend)
    target_compile_definitions(c_ares_async_example_minimal_asio_backend
                               PRIVATE BOOST_ASIO_NO_DEPRECATED)
    target_link_libraries(c_ares_async_example_minimal_asio_backend
                          PRIVATE ${c_ares_async_target} Boost::headers)
endif()

#
# The command line builds on either runtime: what it needs of its event loop is in a header of
# its own, one per runtime.
#
add_subdirectory(resolve)
