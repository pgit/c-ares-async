// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// Resolvers on both event loops in one program, one of them on Corosio's and one on Asio's. It is
// the same library for either, and which one a resolver is on is up to the backend it is made with.
//
// Addresses are taken as they are, without a query, so neither lookup needs a server.
//
#include <c_ares_async/ext/asio/capy_spawn.hpp>
#include <c_ares_async/ext/asio/io_backend.hpp>
#include <c_ares_async/resolver.hpp>

#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/capy/ex/run_async.hpp>
#include <boost/corosio/io_context.hpp>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <exception>
#include <string>
#include <vector>

using testing::ElementsAre;

namespace
{

using strings = std::vector<std::string>;

c_ares_async::Task<void> lookup(c_ares_async::resolver& resolver, std::string host,
                                std::string service, strings& found)
{
   auto [ec, endpoints] = co_await resolver.resolve(std::move(host), std::move(service));
   if (ec)
      found.push_back(ec.message());
   for (const auto& endpoint : endpoints)
      found.push_back(endpoint.address().to_string() + ':' + std::to_string(endpoint.port()));
}

strings resolve_on_corosio(const std::string& host, const std::string& service)
{
   boost::corosio::io_context context;
   const c_ares_async::Executor executor(context.get_executor());
   c_ares_async::resolver resolver(executor);

   strings found;
   boost::capy::run_async(
      executor, []() noexcept {},
      [](std::exception_ptr) noexcept {})(lookup(resolver, host, service, found));
   context.run();
   return found;
}

strings resolve_on_asio(const std::string& host, const std::string& service)
{
   boost::asio::io_context context;
   c_ares_async::resolver resolver(c_ares_async::make_asio_backend(context.get_executor()));

   strings found;
   c_ares_async::capy_spawn(context.get_executor())(lookup(resolver, host, service, found),
                                                    boost::asio::detached);
   context.run();
   return found;
}

} // namespace

TEST(BothLoops, ResolveInOneProgram)
{
   EXPECT_THAT(resolve_on_asio("192.0.2.7", "443"), ElementsAre("192.0.2.7:443"));
   EXPECT_THAT(resolve_on_corosio("192.0.2.8", "853"), ElementsAre("192.0.2.8:853"));

   //
   // And the other way round, in case whichever goes first leaves something behind.
   //
   EXPECT_THAT(resolve_on_corosio("2001:db8::1", "53"), ElementsAre("2001:db8::1:53"));
   EXPECT_THAT(resolve_on_asio("2001:db8::2", "53"), ElementsAre("2001:db8::2:53"));
}

#if C_ARES_ASYNC_ANYHTTP
TEST(BothLoops, HaveNoDnsOverQuicOrHttpsOnAsiosYet)
{
   boost::asio::io_context context;
   for (const bool https : {false, true})
   {
      try
      {
         c_ares_async::resolver resolver(
            c_ares_async::make_asio_backend(context.get_executor()),
            {.enabled = true, .quic = !https, .https = https, .verify = false});
         ADD_FAILURE() << "made a resolver";
      }
      catch (const c_ares_async::system_error& error)
      {
         EXPECT_EQ(error.code(), c_ares_async::errc::operation_not_supported);
      }
   }
}
#endif
