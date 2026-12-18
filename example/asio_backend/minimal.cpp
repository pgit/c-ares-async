// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The shortest program that resolves a name with the Capy resolver from a program that is Asio's:
// its context, its coroutine, and one event loop. ../corosio/minimal.cpp is the same on Corosio.
//
//    minimal [host]
//
// make_asio_backend() has the resolver wait on Asio's event loop, and capy_spawn() makes an
// operation of Asio's out of each of its coroutines, which takes any completion token.
//
#include <c_ares_async.hpp>
#include <c_ares_async/corosio/formatter.hpp>
#include <c_ares_async/ext/asio/capy_spawn.hpp>
#include <c_ares_async/ext/asio/io_backend.hpp>

#include <boost/asio/awaitable.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/this_coro.hpp>

#include <format>
#include <iostream>
#include <string>

namespace asio = boost::asio;
using c_ares_async::capy_spawn;

static asio::awaitable<void> lookup(std::string host)
{
   const auto executor = co_await asio::this_coro::executor;

   c_ares_async::resolver resolver(c_ares_async::make_asio_backend(executor));
   resolver.launch();

   const auto [ec, endpoints] = co_await capy_spawn(executor)(resolver.resolve(host, "443"));

   if (ec)
      std::cerr << host << ": " << ec.message() << '\n';

   for (const auto& endpoint : endpoints)
      std::cout << std::format("{}: {}\n", host, endpoint);

   co_await capy_spawn(executor)(resolver.join());
}

int main(int argc, char* argv[])
{
   asio::io_context context;
   asio::co_spawn(context, lookup(argc > 1 ? argv[1] : "example.com"), asio::detached);
   context.run();
}
