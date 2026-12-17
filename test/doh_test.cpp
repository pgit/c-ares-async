// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// DNS over HTTPS (RFC 8484), against anyhttp's server with a certificate made up for the
// occasion. Only built where the tests are on c_ares_async::anyhttp, on either runtime.
//
#include "keylog.hpp"
#include "resolver_fixture.hpp"

#include <c_ares_async/detail/doh_bridge.hpp>

#include <anyhttp/common.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>

#include <unistd.h>

using c_ares_async::error_code;
using c_ares_async::log_level;
using c_ares_async::tls_options;
using testing::AllOf;
using testing::Each;
using testing::ElementsAre;
using testing::Field;
using testing::IsEmpty;
using testing::Not;

using transport = fake_dns_server::transport;
using https_request = fake_dns_server::https_request;

namespace
{

constexpr const char* server_name = "dns.example.test";

tls_options https_options(std::string hostname, bool verify, std::string path,
                          c_ares_async::http_version http)
{
   return {.enabled = true,
           .https = true,
           .hostname = std::move(hostname),
           .verify = verify,
           .path = std::move(path),
           .http = http};
}

} // namespace

//
// Every test runs against a server that speaks HTTP/2 and HTTP/1.1, which the bridge takes HTTP/2
// of, and against one that speaks HTTP/1.1 only, which it falls back to: the parameter is the most
// the server speaks. And it runs over HTTP/3, which the server speaks as well, over QUIC on the
// same port, and which the bridge is told to: the parameter h3.
//
class DnsOverHttps : public event_loop_fixture,
                     public testing::WithParamInterface<anyhttp::Protocol>
{
protected:
   void SetUp() override
   {
      //
      // On the resolver's executor, which is anyhttp's runtime, as for DNS over QUIC.
      //
      server.use_https(executor(), certificate, server_path(), max_streams(), GetParam());
      server.add_address("www.example.test", "192.0.2.1");
      server.add_https("www.example.test", 1, ".", {{ARES_SVCB_PARAM_ALPN, {2, 'h', '3'}}});
      server.add_address("mail.example.test", "192.0.2.2");
   }

   void TearDown() override
   {
      //
      // The resolver, the server, and then whatever they leave on the context, until there is
      // nothing left: sessions that are ending, mostly, see DnsOverQuic.
      //
      destroy_resolver();
      server.shutdown();
      context.restart();
      context.run_for(std::chrono::seconds(10));
      EXPECT_TRUE(context.stopped()) << "still running after 10s";

      ::unsetenv("SSL_CERT_FILE");
      if (!trusted.empty())
         std::remove(trusted.c_str());
   }

   virtual std::string server_path() const { return "/dns-query"; }

   //
   // The options for DNS over HTTPS, over HTTP/3 where that is the parameter.
   //
   tls_options https(std::string hostname, bool verify, std::string path = "/dns-query") const
   {
      return https_options(std::move(hostname), verify, std::move(path),
                           GetParam() == anyhttp::Protocol::h3 ? c_ares_async::http_version::http3
                                                               : c_ares_async::http_version::http2);
   }
   virtual std::uint64_t max_streams() const { return 100; }

   //
   // As for DNS over TLS: the certificate is trusted by way of SSL_CERT_FILE, which anyhttp's
   // client goes by just the same, as it verifies against the default trust store.
   //
   void trust_the_server()
   {
      trusted = testing::TempDir() + "c_ares_async_doh_test_" + std::to_string(::getpid()) + ".pem";
      std::ofstream(trusted) << certificate.certificate_pem;
      ASSERT_EQ(::setenv("SSL_CERT_FILE", trusted.c_str(), 1), 0);
   }

   void make_resolver(const tls_options& tls)
   {
      running.reset(); // joins the one there was, if any
      resolver = std::make_unique<c_ares_async::resolver>(executor(), tls);
      running = std::make_unique<launched<c_ares_async::resolver>>(*this, *resolver);
      resolver->set_logger([this](log_level level, std::string_view message) {
         messages.emplace_back(level, message);
      });

      ASSERT_FALSE(resolver->set_servers(server.https_address()));
   }

   //
   // Joined first, as a resolver that is launched has to be, see event_loop_fixture.hpp: what was
   // pending fails then, and the bridges still have their connections and their queries out when
   // it goes.
   //
   void destroy_resolver()
   {
      running.reset();
      resolver.reset();
   }

   auto resolve(std::string_view host) { return run(resolver->resolve(std::string(host), "443")); }

   std::size_t logged_count(log_level level, std::string_view text) const
   {
      return std::ranges::count_if(messages, [&](const auto& message) {
         return message.first == level && message.second.find(text) != std::string::npos;
      });
   }

   bool logged(log_level level, std::string_view text) const
   {
      return logged_count(level, text) > 0;
   }

   //
   // How the session is logged once it is there.
   //
   std::string_view over() const
   {
      switch (GetParam())
      {
      case anyhttp::Protocol::h1:
         return "over HTTP/1.1";
      case anyhttp::Protocol::h3:
         return "over HTTP/3";
      case anyhttp::Protocol::h2:
         break;
      }
      return "over HTTP/2";
   }

   static inline const test_certificate certificate = make_test_certificate(server_name);

   fake_dns_server server{server_executor()};
   std::unique_ptr<c_ares_async::resolver> resolver;
   std::unique_ptr<launched<c_ares_async::resolver>> running; // after it: goes first
   std::vector<std::pair<log_level, std::string>> messages;
   std::string trusted;
};

// --------------------------------------------------------------------------------------------------

TEST_P(DnsOverHttps, ResolvesOverHttpsAndNothingElse)
{
   make_resolver(https({}, false));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));

   EXPECT_GE(server.count(transport::https), 1u);
   EXPECT_EQ(server.count(transport::udp), 0u);
   EXPECT_EQ(server.count(transport::tcp), 0u);
   EXPECT_EQ(server.count(transport::tls), 0u);
   EXPECT_EQ(server.count(transport::quic), 0u);
   EXPECT_TRUE(logged(log_level::info, over()));
}

//
// Without HTTP/2 in ALPN, a server that has it as well speaks HTTP/1.1 all the same.
//
TEST_P(DnsOverHttps, SpeaksHttp11WhereToldTo)
{
   auto options = https({}, false);
   options.http = c_ares_async::http_version::http1;
   make_resolver(options);

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_THAT(server.https_requests(), Not(IsEmpty()));
   EXPECT_TRUE(logged(log_level::info, "over HTTP/1.1"));
   EXPECT_FALSE(logged(log_level::info, "over HTTP/2"));
}

//
// HTTP/3 is QUIC's, not TLS's on TCP: a server that offers HTTP/1.1 alone there has it as well.
//
TEST_P(DnsOverHttps, SpeaksHttp3WhereToldTo)
{
   auto options = https({}, false);
   options.http = c_ares_async::http_version::http3;
   make_resolver(options);

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_THAT(server.https_requests(), Not(IsEmpty()));
   EXPECT_TRUE(logged(log_level::info, "over HTTP/3"));
   EXPECT_FALSE(logged(log_level::info, "over HTTP/2"));
}

TEST_P(DnsOverHttps, PostsEveryQueryAsADnsMessageWithAnIdOfZero)
{
   make_resolver(https({}, false));

   const auto [ec, endpoints] = resolve("www.example.test");
   ASSERT_FALSE(ec) << ec.message();

   //
   // RFC 8484, section 4.1. c-ares picks an ID of its own for every query, and tells the answers
   // apart by it -- which it still can, as it gets its own IDs back.
   //
   EXPECT_THAT(server.https_requests(), Not(IsEmpty()));
   EXPECT_THAT(
      server.https_requests(),
      Each(AllOf(Field(&https_request::method, "POST"), Field(&https_request::path, "/dns-query"),
                 Field(&https_request::content_type, "application/dns-message"),
                 Field(&https_request::accept, "application/dns-message"),
                 Field(&https_request::id, 0u))));
}

TEST_P(DnsOverHttps, VerifiesTheCertificateAgainstTheName)
{
   trust_the_server();
   make_resolver(https(server_name, true));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_TRUE(logged(log_level::info, std::string("verified for '") + server_name + "'"));
}

TEST_P(DnsOverHttps, RejectsACertificateForAnotherName)
{
   trust_the_server();
   make_resolver(https("other.example.test", true));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_THAT(server.https_requests(), IsEmpty())
      << "not a question before the server is who it says";
   EXPECT_TRUE(logged(log_level::error, "DoH connection to 127.0.0.1:"));
}

TEST_P(DnsOverHttps, RejectsACertificateNobodyVouchesFor)
{
   make_resolver(https(server_name, true));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_THAT(server.https_requests(), IsEmpty());
}

TEST_P(DnsOverHttps, TakesAnyCertificateWhenToldNotToVerify)
{
   make_resolver(https("other.example.test", false));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_TRUE(logged(log_level::info, "NOT (verify is off)"));
}

//
// Unlike DNS over TLS and DNS over QUIC, which check the chain only where there is no name: the
// URL has a host, which is the server's address then, and the certificate has to be for that.
// The one here is for the name only.
//
TEST_P(DnsOverHttps, VerifiesTheCertificateAgainstTheAddressWhereThereIsNoName)
{
   trust_the_server();
   make_resolver(https({}, true));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_THAT(server.https_requests(), IsEmpty());
}

TEST_P(DnsOverHttps, KeepsTheConnectionForTheNextQuestion)
{
   make_resolver(https({}, false));

   for (const auto* host : {"www.example.test", "mail.example.test", "www.example.test"})
   {
      const auto [ec, endpoints] = resolve(host);
      EXPECT_FALSE(ec) << ec.message();
   }

   EXPECT_EQ(logged_count(log_level::info, "established with"), 1u)
      << "a handshake per name is what this is there to avoid";
}

TEST_P(DnsOverHttps, SendsAddressAndHttpsQueriesDownOneConnection)
{
   make_resolver(https({}, false));

   std::optional<std::tuple<error_code, c_ares_async::resolver::results_type>> addresses;
   std::optional<std::tuple<error_code, c_ares_async::resolver::https_results_type>> records;

   start([](c_ares_async::resolver& resolver, auto& addresses) -> c_ares_async::Task<void> {
      addresses = co_await resolver.resolve("www.example.test", "443");
   }(*resolver, addresses));

   start([](c_ares_async::resolver& resolver, auto& records) -> c_ares_async::Task<void> {
      records = co_await resolver.resolve_https("www.example.test");
   }(*resolver, records));

   ASSERT_TRUE(run_until([&] { return addresses && records; }));

   const auto& [ec, endpoints] = *addresses;
   const auto& [https_ec, found] = *records;

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_FALSE(https_ec) << https_ec.message();
   ASSERT_EQ(found.size(), 1u);
   EXPECT_THAT(found[0].params, ElementsAre("alpn=h3"));

   EXPECT_EQ(logged_count(log_level::info, "established with"), 1u);
   EXPECT_GE(server.https_requests().size(), 3u) << "A, AAAA and HTTPS, each a request of its own";
}

TEST_P(DnsOverHttps, ReportsAServerThatIsNotThere)
{
   make_resolver(https({}, false));

   //
   // A port that was free a moment ago, with nobody listening on it now, which TCP is told at once.
   //
   std::string nowhere;
   {
      fake_dns_server gone(server_executor());
      nowhere = gone.address();
   }
   ASSERT_FALSE(resolver->set_servers(nowhere));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_EQ(ec, c_ares_async::make_ares_error(ARES_ECONNREFUSED)) << ec.message();
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_TRUE(logged(log_level::error, "DoH connection to 127.0.0.1:"));
}

//
// The server is not told where a request comes from, so this is as far as the tests see: a local
// address the host has works, and one that it does not have fails the connection. anyhttp's own
// tests see the TCP connection come from the address.
//
TEST_P(DnsOverHttps, SendsFromTheLocalAddress)
{
   make_resolver(https({}, false));
   resolver->set_local_address(ip_address("127.0.0.3"));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_THAT(server.https_requests(), Not(IsEmpty()));
}

TEST_P(DnsOverHttps, KeepsTheLocalAddressToItsFamily)
{
   make_resolver(https({}, false));
   resolver->set_local_address(ip_address("2001:db8::1"));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(server.https_requests(), Not(IsEmpty()));
}

TEST_P(DnsOverHttps, FailsWhereTheLocalAddressIsNotOneOfTheHosts)
{
   make_resolver(https({}, false));
   resolver->set_local_address(ip_address("192.0.2.9"));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_EQ(ec, c_ares_async::make_ares_error(ARES_ECONNREFUSED)) << ec.message();
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_THAT(server.https_requests(), IsEmpty());
   EXPECT_TRUE(logged(log_level::error, "connection to 127.0.0.1:"));
}

//
// A status that is not 2xx, and an answer that is no DNS message, are the end of the connection
// for c-ares, which fails the server then -- rather than waiting for every query to time out.
//
TEST_P(DnsOverHttps, GivesUpOnAServerThatAnswersWithAnError)
{
   server.set_https_status(503);
   make_resolver(https({}, false));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_TRUE(logged(log_level::error, "the server answers a query with status 503"));
   EXPECT_FALSE(logged(log_level::debug, "query timeout"));
}

//
// What the server says in the body of its error goes into the log, as Quad9's reason for its 505.
//
TEST_P(DnsOverHttps, LogsWhyTheServerAnswersWithAnError)
{
   server.set_https_status(505, "<html><body>This server requires\r\nHTTP/2.</body></html>\r\n");
   make_resolver(https({}, false));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_TRUE(
      logged(log_level::error,
             "the server answers a query with status 505: \"This server requires HTTP/2.\""));
   EXPECT_FALSE(logged(log_level::debug, "query timeout"));
}

TEST_P(DnsOverHttps, GivesUpOnAnAnswerThatIsNoDnsMessage)
{
   server.set_https_content_type("text/html");
   make_resolver(https({}, false));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_TRUE(logged(log_level::error, "a body of type 'text/html'"));
}

TEST_P(DnsOverHttps, TakesTheTypeOfAnAnswerWhateverItsCase)
{
   server.set_https_content_type("Application/DNS-Message; charset=binary");
   make_resolver(https({}, false));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
}

//
// The server has gone away and come back on the same port, and c-ares learns about the session
// that ended with it from the next query, which the session cannot take: it reconnects, and asks
// again.
//
TEST_P(DnsOverHttps, ConnectsAgainOnceTheServerHasGoneAway)
{
   make_resolver(https({}, false));

   const auto [ec, endpoints] = resolve("www.example.test");
   ASSERT_FALSE(ec) << ec.message();

   server.restart_https();
   std::ignore = run_until([] { return false; }, std::chrono::milliseconds(50));

   //
   // Another name, as c-ares has the answer for the first one in its cache.
   //
   const auto [again, more] = resolve("mail.example.test");
   EXPECT_FALSE(again) << again.message();
   EXPECT_THAT(more, ElementsAre(endpoint("192.0.2.2", 443)));
   EXPECT_EQ(logged_count(log_level::info, "established with"), 2u);
   EXPECT_TRUE(logged(log_level::debug, "connection over"));
}

TEST_P(DnsOverHttps, LetsGoOfAQueryInFlightWhenDestroyed)
{
   server.set_https_hold(true);
   make_resolver(https({}, false));

   std::optional<std::tuple<error_code, c_ares_async::resolver::results_type>> result;
   start([](c_ares_async::resolver& resolver, auto& result) -> c_ares_async::Task<void> {
      result = co_await resolver.resolve("www.example.test", "443");
   }(*resolver, result));

   ASSERT_TRUE(run_until([&] { return !server.https_requests().empty(); }));
   destroy_resolver();

   //
   // The bridge has requests out, and the session, and goes on after the resolver: it must not
   // log to the resolver's logger, or touch anything else of it, once that is gone.
   //
   ASSERT_TRUE(run_until([&] { return result.has_value(); }));
   EXPECT_EQ(std::get<0>(*result), c_ares_async::errors::canceled);
   std::ignore = run_until([] { return false; }, std::chrono::milliseconds(100));
}

TEST_P(DnsOverHttps, LetsGoOfAConnectionBeingMadeWhenDestroyed)
{
   make_resolver(https({}, false));

   //
   // A listener that never accepts: the kernel completes the TCP handshake, and the TLS handshake
   // is still waiting for an answer when the resolver goes. For HTTP/3, a UDP socket on the same
   // port that never reads, which the QUIC handshake waits for in the same way.
   //
   boost::asio::ip::tcp::acceptor black_hole(server_executor(),
                                             {boost::asio::ip::address_v4::loopback(), 0});
   boost::asio::ip::udp::socket udp_black_hole(
      server_executor(),
      {boost::asio::ip::address_v4::loopback(), black_hole.local_endpoint().port()});
   ASSERT_FALSE(
      resolver->set_servers("127.0.0.1:" + std::to_string(black_hole.local_endpoint().port())));

   std::optional<std::tuple<error_code, c_ares_async::resolver::results_type>> result;
   start([](c_ares_async::resolver& resolver, auto& result) -> c_ares_async::Task<void> {
      result = co_await resolver.resolve("www.example.test", "443");
   }(*resolver, result));

   std::ignore = run_until([] { return false; }, std::chrono::milliseconds(50));
   destroy_resolver();

   ASSERT_TRUE(run_until([&] { return result.has_value(); }));
   EXPECT_EQ(std::get<0>(*result), c_ares_async::errors::canceled);
   std::ignore = run_until([] { return false; }, std::chrono::milliseconds(100));
}

#if C_ARES_ASYNC_COROSIO
//
// On Corosio, run() ends the session on its way out, which join() waits for. c-ares still has the
// socket of it, and reads the end of its stream once it runs again.
//
TEST_P(DnsOverHttps, ConnectsAgainWhenLaunchedAgain)
{
   make_resolver(https({}, false));

   const auto [first_ec, first] = resolve("www.example.test");
   ASSERT_FALSE(first_ec) << first_ec.message();

   running.reset(); // joins
   running = std::make_unique<launched<c_ares_async::resolver>>(*this, *resolver);

   //
   // Another name, as c-ares has the answer for the first one in its cache.
   //
   const auto [ec, endpoints] = resolve("mail.example.test");
   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.2", 443)));
   EXPECT_EQ(logged_count(log_level::info, "established with"), 2u);
}
#endif

//
// anyhttp writes it, to a file of its own opening -- for TLS over TCP, only where it gets at the
// TLS library of the stream. Corosio's TLS stream does not let it, see tls_options::keylog_file:
// over HTTP/1.1 and HTTP/2 the file is opened and stays empty. When that changes, so does this
// test, and the documentation with it. HTTP/3 is QUIC, which has a TLS context of anyhttp's own.
//
TEST_P(DnsOverHttps, LogsTheSecretsOfTheHandshake)
{
   const test_keylog keylog;
   auto options = https({}, false);
   options.keylog_file = keylog.path.string();
   make_resolver(options);

   const auto [ec, endpoints] = resolve("www.example.test");
   EXPECT_FALSE(ec) << ec.message();

   if (C_ARES_ASYNC_COROSIO && GetParam() != anyhttp::Protocol::h3)
   {
      EXPECT_TRUE(std::filesystem::exists(keylog.path)) << "opened all the same";
      EXPECT_THAT(keylog.lines(), IsEmpty());
      return;
   }

   keylog.expect_one_tls13_handshake();
   keylog.expect_only_the_owner_can_read_it();
}

TEST_P(DnsOverHttps, CannotBeMadeWithAKeyLogItCannotWrite)
{
   auto options = https({}, false);
   options.keylog_file = "/nonexistent/keylog";

   try
   {
      c_ares_async::resolver resolver(executor(), options);
      ADD_FAILURE() << "a resolver with a key log it cannot write";
   }
   catch (const c_ares_async::system_error& error)
   {
      EXPECT_EQ(error.code(), c_ares_async::errc::no_such_file_or_directory) << error.what();
   }
}

TEST_P(DnsOverHttps, CannotBeAskedForQuicAsWell)
{
   auto options = https({}, false);
   options.quic = true;

   try
   {
      c_ares_async::resolver both(executor(), options);
      FAIL() << "a resolver for DNS over QUIC and DNS over HTTPS at once";
   }
   catch (const c_ares_async::system_error& error)
   {
      EXPECT_EQ(error.code(), c_ares_async::errc::invalid_argument) << error.what();
   }
}

//
// HTTP2 and HTTP11, after what the server speaks at most, and HTTP3, after what the bridge is told.
//
const auto protocols =
   testing::Values(anyhttp::Protocol::h2, anyhttp::Protocol::h1, anyhttp::Protocol::h3);
const auto http2 = testing::Values(anyhttp::Protocol::h2, anyhttp::Protocol::h3);
const auto http11 = testing::Values(anyhttp::Protocol::h1);

std::string protocol_name(const testing::TestParamInfo<anyhttp::Protocol>& info)
{
   return anyhttp::to_string(info.param);
}

INSTANTIATE_TEST_SUITE_P(, DnsOverHttps, protocols, protocol_name);

// --------------------------------------------------------------------------------------------------

//
// What HTTP/2 and HTTP/3 have and HTTP/1.1 does not: streams that end on a session that goes on,
// and a limit on how many of them there are at once.
//
class DnsOverHttp2 : public DnsOverHttps
{
};

INSTANTIATE_TEST_SUITE_P(, DnsOverHttp2, http2, protocol_name);

//
// A stream that the server resets, before there is a response, has its query sent again -- once.
// That is for a server that refuses a stream over the limit it has not told the session about
// yet, see DnsOverHttpsOneStream; over HTTP/1.1, the server ends the connection instead; a server
// that resets them all does not get asked for ever.
//
TEST_P(DnsOverHttp2, AsksAgainOnceWhereTheServerResetsTheStream)
{
   server.set_silent(true); // which resets the stream, with no response on it

   ASSERT_EQ(::setenv("RES_OPTIONS", "timeout:1 attempts:1", 1), 0);
   make_resolver(https({}, false));
   ASSERT_EQ(::unsetenv("RES_OPTIONS"), 0);

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_EQ(ec, c_ares_async::make_ares_error(ARES_ETIMEOUT)) << ec.message();
   EXPECT_THAT(endpoints, IsEmpty());
   ASSERT_THAT(server.queries(), Not(IsEmpty()));
   for (const auto& query : server.queries())
      EXPECT_EQ(server.count(query.name, query.type), 2u) << query.name << " " << query.type;
   EXPECT_TRUE(logged(log_level::debug, "sending the query again"));
}

// --------------------------------------------------------------------------------------------------

//
// Over HTTP/1.1, the session has one request at a time, its answer included: the next query waits
// in the bridge until then, and does not get to the server.
//
class DnsOverHttp11 : public DnsOverHttps
{
};

INSTANTIATE_TEST_SUITE_P(, DnsOverHttp11, http11, protocol_name);

TEST_P(DnsOverHttp11, AsksOneQueryAtATime)
{
   server.set_https_hold(true);
   make_resolver(https({}, false));

   std::optional<std::tuple<error_code, c_ares_async::resolver::results_type>> result;
   start([](c_ares_async::resolver& resolver, auto& result) -> c_ares_async::Task<void> {
      result = co_await resolver.resolve("www.example.test", "443"); // A and AAAA
   }(*resolver, result));

   ASSERT_TRUE(run_until([&] { return !server.https_requests().empty(); }));
   std::ignore = run_until([] { return false; }, std::chrono::milliseconds(100));
   EXPECT_EQ(server.https_requests().size(), 1u);
   EXPECT_TRUE(logged(log_level::info, "over HTTP/1.1"));

   destroy_resolver();
   ASSERT_TRUE(run_until([&] { return result.has_value(); }));
   EXPECT_EQ(std::get<0>(*result), c_ares_async::errors::canceled);
}

// --------------------------------------------------------------------------------------------------

class DnsOverHttpsElsewhere : public DnsOverHttps
{
protected:
   std::string server_path() const override { return "/resolve"; }
};

INSTANTIATE_TEST_SUITE_P(, DnsOverHttpsElsewhere, protocols, protocol_name);

TEST_P(DnsOverHttpsElsewhere, AsksAtThePathItIsGiven)
{
   make_resolver(https({}, false, "/resolve"));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_THAT(server.https_requests(), Each(Field(&https_request::path, "/resolve")));
}

TEST_P(DnsOverHttpsElsewhere, GivesUpOnAServerThatHasNothingAtThePath)
{
   make_resolver(https({}, false));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_TRUE(logged(log_level::error, "the server answers a query with status 404"));
}

// --------------------------------------------------------------------------------------------------

using c_ares_async::detail::error_text;

TEST(DohErrorText, IsTheTextOfTheBody)
{
   EXPECT_EQ(error_text(""), "");
   EXPECT_EQ(error_text("<html><body></body></html>\r\n"), "");
   EXPECT_EQ(error_text("<html><body>Not <b>here</b></body></html>"), "Not here");
   EXPECT_EQ(error_text("  one\r\n\ttwo  three \n"), "one two three");
   EXPECT_EQ(error_text("bin\x01"
                        "ary\xc3\xa4"),
             "bin?ary??");
}

TEST(DohErrorText, IsCutShort)
{
   EXPECT_EQ(error_text("0123456789", 10), "0123456789");
   EXPECT_EQ(error_text("0123456789", 4), "0123...");
   EXPECT_EQ(error_text("012 3456789", 4), "012...");
}

// --------------------------------------------------------------------------------------------------

class DnsOverHttpsOneStream : public DnsOverHttp2
{
protected:
   std::uint64_t max_streams() const override { return 1; }
};

INSTANTIATE_TEST_SUITE_P(, DnsOverHttpsOneStream, http2, protocol_name);

TEST_P(DnsOverHttpsOneStream, SendsEachQueryOnceTheServerAllowsAnotherStream)
{
   make_resolver(https({}, false));

   std::optional<std::tuple<error_code, c_ares_async::resolver::results_type>> addresses;
   std::optional<std::tuple<error_code, c_ares_async::resolver::https_results_type>> records;

   start([](c_ares_async::resolver& resolver, auto& addresses) -> c_ares_async::Task<void> {
      addresses = co_await resolver.resolve("www.example.test", "443");
   }(*resolver, addresses));

   start([](c_ares_async::resolver& resolver, auto& records) -> c_ares_async::Task<void> {
      records = co_await resolver.resolve_https("www.example.test");
   }(*resolver, records));

   ASSERT_TRUE(run_until([&] { return addresses && records; }));

   const auto& [ec, endpoints] = *addresses;
   const auto& [https_ec, found] = *records;

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_FALSE(https_ec) << https_ec.message();
   EXPECT_EQ(found.size(), 1u);

   //
   // One request at a time, and the next once the answer to the one before is in -- not once
   // c-ares has given up on the query and sent it again. Until the server's SETTINGS are in, the
   // session does not know about the limit, and the server refuses the streams over it, which
   // never get to the server's handler: those queries go out again, see AsksAgainOnce... -- on
   // Corosio, mostly, which sends before the SETTINGS are in.
   //
   EXPECT_EQ(logged_count(log_level::info, "established with"), 1u);
   EXPECT_EQ(server.https_requests().size(), 3u) << "A, AAAA and HTTPS, and each of them once";
   EXPECT_TRUE(logged(log_level::debug, "1 queries out, as many as the server takes"));
   EXPECT_FALSE(logged(log_level::debug, "query timeout"));
}
