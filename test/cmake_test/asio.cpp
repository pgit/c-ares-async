// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// What corosio.cpp is, on Asio: enough of the library and of the bridge to need their headers and
// those of their dependencies, and nothing that needs a network -- an address is resolved without
// asking anybody.
//
#include <c_ares_async.hpp>
#include <c_ares_async/ext/asio/capy_spawn.hpp>
#include <c_ares_async/ext/asio/io_backend.hpp>

#include <boost/asio/io_context.hpp>

#include <cstdlib>
#include <exception>
#include <iostream>
#include <tuple>

int main()
{
   boost::asio::io_context context;
   const auto executor = context.get_executor();
   c_ares_async::resolver resolver(c_ares_async::make_asio_backend(executor));

   bool resolved = false;
   c_ares_async::capy_spawn(executor)(
      resolver.resolve("127.0.0.1", "443"),
      [&](std::exception_ptr,
          const c_ares_async::results<c_ares_async::resolver::results_type>& result) {
         const auto& [ec, endpoints] = result;
         resolved = !ec && endpoints.size() == 1 && endpoints.front().address().is_loopback() &&
                    endpoints.front().port() == 443;
      });
   context.run();

   std::cout << "c_ares_async " << C_ARES_ASYNC_VERSION_STRING
             << " on Asio: " << (resolved ? "resolved" : "FAILED") << '\n';

   return resolved ? EXIT_SUCCESS : EXIT_FAILURE;
}
