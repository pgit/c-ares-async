// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The event loop of a test, for it to drive: what the resolver runs on, and what the fake DNS
// server does.
//
// There are two loops: the resolver's, which is Corosio's, and the server's, which is Asio's
// either way (it serves UDP, TCP and TLS, and porting a test server to a second event loop would
// only put a second thing to keep right next to the first). Both are stepped from the one thread
// the test runs on, so the tests are deterministic -- a server on a thread of its own would race
// whoever looks at what it was asked. The server's DNS over QUIC and DNS over HTTPS are the
// exception: those are anyhttp's, on the resolver's loop.
//
// With C_ARES_ASYNC_TEST_ASIO_BACKEND=1, the resolver is on Asio's event loop as well, through
// make_asio_backend(), and so are anyhttp's client and server, through anyhttp's backend for Asio.
// There is one loop then, which is the server's, and nothing of Corosio runs: the tests are the
// same, and so are the resolver and the coroutines they are made of.
//
#pragma once

#include <c_ares_async/types.hpp>

#if C_ARES_ASYNC_TEST_ASIO_BACKEND
#include "asio/run.hpp"

#include <c_ares_async/ext/asio/io_backend.hpp>
#if C_ARES_ASYNC_ANYHTTP
#include <anyhttp/ext/asio/executor.hpp>
#endif
#endif

#if C_ARES_ASYNC_ANYHTTP
#include <anyhttp/runtime.hpp>
#endif

#include <boost/capy/ex/run_async.hpp>
#include <boost/corosio/io_context.hpp>
#include <boost/corosio/ip_address.hpp>

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/io_context.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <exception>
#include <memory>
#include <optional>
#include <ostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

//
// What a failed expectation shows of an endpoint. Corosio has no output operator for one, and
// without this GoogleTest prints the bytes it is made of.
//
namespace boost::corosio
{

inline void PrintTo(const endpoint& ep, std::ostream* os)
{
   *os << ep.address() << ':' << ep.port();
}

} // namespace boost::corosio

class event_loop_fixture : public testing::Test
{
protected:
   //
   // executor() is what the resolver under test is made with, task_executor() what the coroutines
   // of the test run on, and server_executor() what the fake DNS server does. anyhttp_executor() is
   // what the fake server's DoQ and DoH run on: the resolver's loop, as anyhttp has it.
   //
#if C_ARES_ASYNC_TEST_ASIO_BACKEND
   std::unique_ptr<c_ares_async::io_backend> executor()
   {
      return c_ares_async::make_asio_backend(context.get_executor());
   }

   c_ares_async::Executor task_executor()
   {
      return c_ares_async::asio_executor(context.get_executor());
   }

   boost::asio::any_io_executor server_executor() { return context.get_executor(); }

#if C_ARES_ASYNC_ANYHTTP
   anyhttp::Executor anyhttp_executor() { return anyhttp::asio_executor(context.get_executor()); }
#endif
#else
   c_ares_async::Executor executor() { return c_ares_async::Executor(context.get_executor()); }

   c_ares_async::Executor task_executor() { return executor(); }

   boost::asio::any_io_executor server_executor() { return server_context.get_executor(); }

#if C_ARES_ASYNC_ANYHTTP
   anyhttp::Executor anyhttp_executor() { return executor(); }
#endif
#endif

   //
   // Runs the loop until 'task' is through, and returns what it returned.
   //
   template <typename T>
   T run(c_ares_async::Task<T> task)
   {
      std::optional<T> result;
      std::exception_ptr failed;

      boost::capy::run_async(
         task_executor(), [&](T value) noexcept { result.emplace(std::move(value)); },
         [&](std::exception_ptr error) noexcept { failed = error; })(std::move(task));

      if (!run_until([&] { return result.has_value() || failed != nullptr; }))
         throw std::runtime_error("the coroutine did not complete in time");

      if (failed)
         std::rethrow_exception(failed);

      return std::move(*result);
   }

   void run(c_ares_async::Task<void> task)
   {
      bool done = false;
      std::exception_ptr failed;

      boost::capy::run_async(
         task_executor(), [&]() noexcept { done = true; },
         [&](std::exception_ptr error) noexcept { failed = error; })(std::move(task));

      if (!run_until([&] { return done || failed != nullptr; }))
         throw std::runtime_error("the coroutine did not complete in time");

      if (failed)
         std::rethrow_exception(failed);
   }

   //
   // Starts 'task' and comes back: for the tests that want more than one thing in flight.
   //
   void start(c_ares_async::Task<void> task)
   {
      boost::capy::run_async(
         task_executor(), []() noexcept {}, [](std::exception_ptr) noexcept {})(std::move(task));
   }

   //
   // A resolver's run(), for as long as the object that this returns is there: launched here, and
   // joined when it goes, which steps the loops until join() is through. So it is declared after
   // the resolver, and goes before it. A test that awaits run() itself, under when_any, has no
   // need of it.
   //
   template <typename Resolver>
   class launched
   {
   public:
      launched(event_loop_fixture& fixture, Resolver& resolver)
         : m_fixture(fixture), m_resolver(resolver)
      {
         m_resolver.launch();
      }

      ~launched()
      {
         try
         {
            m_fixture.run(m_resolver.join());
         }
         catch (const std::exception& error)
         {
            ADD_FAILURE() << "joining the resolver: " << error.what();
         }
      }

      launched(const launched&) = delete;
      launched& operator=(const launched&) = delete;

   private:
      event_loop_fixture& m_fixture;
      Resolver& m_resolver;
   };

   template <typename Resolver>
   [[nodiscard]] launched<Resolver> launch(Resolver& resolver)
   {
      return {*this, resolver};
   }

   //
   // Runs the loop until 'done' says so. False if that takes longer than 'limit'.
   //
   // Neither loop may be waited on for long in here: whichever one has nothing to do may be the
   // one waiting for the other to answer it. So the server's is polled, and the resolver's is
   // stepped with a millisecond to wait at most -- Corosio's poll() drains what is ready
   // already but does not ask the reactor, so it would never see a socket become readable.
   //
   // A context with nothing outstanding stops itself, and has to be restarted before it runs
   // again. Where neither of them had anything to do, this gives the processor back for a
   // moment rather than spinning on it.
   //
   template <typename Predicate>
   [[nodiscard]] bool
   run_until(Predicate done, std::chrono::steady_clock::duration limit = std::chrono::seconds(20))
   {
#if C_ARES_ASYNC_TEST_ASIO_BACKEND
      return ::run_until(context, std::move(done), limit);
#else
      const auto deadline = std::chrono::steady_clock::now() + limit;

      while (!done())
      {
         if (std::chrono::steady_clock::now() >= deadline)
            return false;

         if (server_context.stopped())
            server_context.restart();

         if (context.stopped())
            context.restart();

         const auto served = server_context.poll();
         const auto stepped = context.run_one_for(std::chrono::milliseconds(1));

         if (served == 0 && stepped == 0)
            std::this_thread::sleep_for(std::chrono::microseconds(200));
      }

      return true;
#endif
   }

   static c_ares_async::IpAddress ip_address(std::string_view address)
   {
      auto [ec, parsed] = boost::corosio::make_ip_address(address);
      if (ec)
         throw std::system_error(ec, "make_ip_address");

      return parsed;
   }

   static c_ares_async::TcpEndpoint endpoint(std::string_view address, unsigned short port)
   {
      return {ip_address(address), port};
   }

   //
   // In this order: the server's loop outlives the server, and the resolver's the resolver.
   //
#if C_ARES_ASYNC_TEST_ASIO_BACKEND
   boost::asio::io_context context;
#else
   boost::asio::io_context server_context;
   boost::corosio::io_context context;
#endif
};
