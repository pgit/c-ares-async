// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The shortest program that resolves a name, on Corosio: the addresses of a host, awaited in a
// coroutine. ../asio/minimal.cpp is the same on Asio.
//
//    minimal [host]
//
// The resolver starts nothing of its own. What it waits for, it waits for in run(), which runs
// next to the lookup under when_any: the lookup wins once it is done, which stops run(), and
// when_any comes back only once both are through. That is before the resolver goes, and before
// lookup() does.
//
// So the resolver can take its executor from capy::this_coro::executor, which is a reference into
// the frame of run_async()'s trampoline: nothing of the resolver's outlives that frame. The frames
// come from new_delete_resource() rather than from the frame allocator, so that AddressSanitizer
// would see it if anything did.
//
#include <c_ares_async.hpp>
#include <c_ares_async/corosio/formatter.hpp>

#include <boost/capy/ex/run_async.hpp>
#include <boost/capy/when_any.hpp>
#include <boost/corosio/io_context.hpp>

#include <iostream>
#include <memory_resource>
#include <string>

namespace capy = boost::capy;
namespace corosio = boost::corosio;

static c_ares_async::Task<void> lookup(std::string host)
{
   c_ares_async::resolver resolver(co_await capy::this_coro::executor);

   //
   // when_any stops the other branch once one of them comes back without an error, and only then.
   // This one comes back without one whatever the lookup came to: what it says is that it is done.
   //
   auto work = [&]() -> c_ares_async::IoTask<> {
      const auto [ec, endpoints] = co_await resolver.resolve(host, "443");

      if (ec)
         std::cerr << host << ": " << ec.message() << '\n';

      for (const auto& endpoint : endpoints)
         std::cout << std::format("{}: {}\n", host, endpoint);

      co_return {};
   };

   co_await capy::when_any(resolver.run(), [&]() -> c_ares_async::IoTask<> {
      const auto [ec, endpoints] = co_await resolver.resolve(host, "443");

      if (ec)
         std::cerr << host << ": " << ec.message() << '\n';

      for (const auto& endpoint : endpoints)
         std::cout << std::format("{}: {}\n", host, endpoint);

      co_return {};
   }());
}

int main(int argc, char* argv[])
{
   corosio::io_context context;

   capy::run_async(
      context.get_executor(), std::pmr::new_delete_resource(), []() {},
      [](std::exception_ptr) noexcept {})(lookup(argc > 1 ? argv[1] : "example.com"));

   context.run();
}
