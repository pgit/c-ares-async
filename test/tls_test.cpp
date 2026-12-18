// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// DNS over TLS, against a server that presents a certificate made up for the occasion.
//
#include "keylog.hpp"
#include "resolver_fixture.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <unistd.h>

using c_ares_async::error_code;
using c_ares_async::log_level;
using c_ares_async::make_ares_error;
using c_ares_async::tls_options;
using testing::Contains;
using testing::Each;
using testing::ElementsAre;
using testing::Field;
using testing::HasSubstr;
using testing::IsEmpty;
using testing::Not;
using testing::Pair;

using transport = fake_dns_server::transport;

namespace
{

constexpr const char* server_name = "dns.example.test";

} // namespace

class DnsOverTls : public event_loop_fixture
{
protected:
   void SetUp() override
   {
      server.use_tls(certificate);
      server.add_address("www.example.test", "192.0.2.1");
      server.add_https("www.example.test", 1, ".", {{ARES_SVCB_PARAM_ALPN, {2, 'h', '3'}}});
   }

   void TearDown() override
   {
      running.reset();
      resolver.reset();

      ::unsetenv("SSL_CERT_FILE");
      if (!trusted.empty())
         std::remove(trusted.c_str());
   }

   //
   // Makes the server's certificate one that the TLS library trusts, which has to be done
   // before the resolver is made. The resolver verifies against the default trust store and
   // has no way of being given another, but both OpenSSL and AWS-LC let SSL_CERT_FILE say which
   // file that is.
   //
   void trust_the_server()
   {
      trusted = testing::TempDir() + "c_ares_async_test_" + std::to_string(::getpid()) + ".pem";
      std::ofstream(trusted) << certificate.certificate_pem;
      ASSERT_EQ(::setenv("SSL_CERT_FILE", trusted.c_str(), 1), 0);
   }

   //
   // The resolver under test, which only ever asks the fake server.
   //
   void make_resolver(const tls_options& tls)
   {
      running.reset(); // joins the one there was, if any
      resolver = std::make_unique<c_ares_async::resolver>(executor(), tls);
      running = std::make_unique<launched<c_ares_async::resolver>>(*this, *resolver);
      resolver->set_logger([this](log_level level, std::string_view message) {
         messages.emplace_back(level, message);
      });

      ASSERT_FALSE(resolver->set_servers(server.address()));
   }

   auto resolve(std::string_view host) { return run(resolver->resolve(std::string(host), "443")); }

   static inline const test_certificate certificate = make_test_certificate(server_name);

   fake_dns_server server{server_executor()};

   //
   // Held by pointer rather than in a std::optional, which asks whether a resolver converts to
   // an executor -- a question Capy's any_executor answers by failing to compile, see
   // doc/event-loops.rst.
   //
   std::unique_ptr<c_ares_async::resolver> resolver;
   std::unique_ptr<launched<c_ares_async::resolver>> running; // after it: goes first

   std::vector<std::pair<log_level, std::string>> messages;
   std::string trusted;
};

// --------------------------------------------------------------------------------------------------

TEST_F(DnsOverTls, ResolvesOverTlsAndNothingElse)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));

   EXPECT_EQ(server.handshakes(), 1u);
   EXPECT_GE(server.count(transport::tls), 1u);
   EXPECT_EQ(server.count(transport::udp), 0u);
   EXPECT_EQ(server.count(transport::tcp), 0u);
}

TEST_F(DnsOverTls, VerifiesTheCertificateAgainstTheName)
{
   trust_the_server();
   make_resolver({.enabled = true, .hostname = server_name, .verify = true});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_EQ(server.handshakes(), 1u);
}

TEST_F(DnsOverTls, RejectsACertificateForAnotherName)
{
   trust_the_server();
   make_resolver({.enabled = true, .hostname = "other.example.test", .verify = true});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_EQ(server.handshakes(), 0u);
   EXPECT_THAT(server.queries(), IsEmpty()) << "not a question before the server is who it says";

   //
   // c-ares only ever sees a connection that went away, so the reason is in the log or nowhere.
   //
   EXPECT_THAT(messages, Contains(Pair(log_level::error, HasSubstr("TLS handshake failed"))));
}

TEST_F(DnsOverTls, RejectsACertificateNobodyVouchesFor)
{
   // the name is right, but the certificate is in no trust store
   make_resolver({.enabled = true, .hostname = server_name, .verify = true});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_EQ(server.handshakes(), 0u);
   EXPECT_THAT(server.queries(), IsEmpty());
   EXPECT_THAT(messages, Contains(Pair(log_level::error, HasSubstr("TLS handshake failed"))));
}

TEST_F(DnsOverTls, TakesAnyCertificateWhenToldNotToVerify)
{
   // neither trusted nor for this name
   make_resolver({.enabled = true, .hostname = "other.example.test", .verify = false});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
}

TEST_F(DnsOverTls, VerifiesTheChainWhereThereIsNoNameToCheck)
{
   trust_the_server();
   make_resolver({.enabled = true, .hostname = {}, .verify = true});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
}

TEST_F(DnsOverTls, KeepsItsServersWhenGivenNone)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false});

   //
   // That is all an empty list is to do. In particular it is not to send the server that was
   // set, with a port of its own, off to the one that DNS over TLS has by default.
   //
   EXPECT_FALSE(resolver->set_servers(""));

   const auto [ec, endpoints] = resolve("www.example.test");
   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
}

TEST_F(DnsOverTls, KeepsTheConnectionForTheNextQuestion)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false});

   for (int i = 0; i < 3; ++i)
   {
      const auto [ec, endpoints] = resolve("www.example.test");
      EXPECT_FALSE(ec) << ec.message();
   }

   EXPECT_EQ(server.connections(), 1u) << "a handshake per name is what this is there to avoid";
   EXPECT_EQ(server.handshakes(), 1u);
}

TEST_F(DnsOverTls, SendsAddressAndHttpsQueriesDownOneConnection)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false});

   //
   // Both in flight at the same time, so that it is one connection carrying the two of them
   // rather than one after the other.
   //
   std::optional<std::tuple<error_code, c_ares_async::resolver::results_type>> addresses;
   std::optional<std::tuple<error_code, c_ares_async::resolver::https_results_type>> https;

   start([](c_ares_async::resolver& resolver, auto& addresses) -> c_ares_async::Task<void> {
      addresses = co_await resolver.resolve("www.example.test", "443");
   }(*resolver, addresses));

   start([](c_ares_async::resolver& resolver, auto& https) -> c_ares_async::Task<void> {
      https = co_await resolver.resolve_https("www.example.test");
   }(*resolver, https));

   ASSERT_TRUE(run_until([&] { return addresses && https; }));

   const auto& [ec, endpoints] = *addresses;
   const auto& [https_ec, records] = *https;

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_FALSE(https_ec) << https_ec.message();
   ASSERT_EQ(records.size(), 1u);
   EXPECT_THAT(records[0].params, ElementsAre("alpn=h3"));

   EXPECT_EQ(server.connections(), 1u);
   EXPECT_EQ(server.count(transport::udp), 0u);
}

TEST_F(DnsOverTls, SaysWhatWasNegotiatedAndWithWhom)
{
   trust_the_server();
   make_resolver({.enabled = true, .hostname = server_name, .verify = true});

   resolve("www.example.test");

   EXPECT_THAT(messages, Contains(Pair(log_level::info, HasSubstr("TLS established: TLSv1.3"))));
   EXPECT_THAT(messages, Contains(Pair(log_level::info, HasSubstr("CN=dns.example.test"))));
   EXPECT_THAT(messages, Contains(Pair(log_level::info, HasSubstr(", verified"))));
}

TEST_F(DnsOverTls, DoesNotCallAnUncheckedCertificateVerified)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false});

   resolve("www.example.test");

   EXPECT_THAT(messages, Contains(Pair(log_level::info, HasSubstr("NOT verified"))));
}

TEST_F(DnsOverTls, OffersDotInAlpn)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(server.alpn_offered(), ElementsAre("dot"));

   // the server does no ALPN, which is no reason not to go on
   EXPECT_THAT(messages, Contains(Pair(log_level::info, HasSubstr(", alpn=none"))));
}

TEST_F(DnsOverTls, SaysWhichProtocolTheServerPicked)
{
   server.use_tls(certificate, "dot");
   make_resolver({.enabled = true, .hostname = {}, .verify = false});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(messages, Contains(Pair(log_level::info, HasSubstr(", alpn=dot"))));
}

TEST_F(DnsOverTls, OffersNoAlpnWhenToldNotTo)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false, .alpn = false});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_EQ(server.handshakes(), 1u);
   EXPECT_THAT(server.alpn_offered(), IsEmpty());
   EXPECT_THAT(messages, Each(Pair(testing::_, Not(HasSubstr("alpn=")))));
}

//
// A server that does ALPN, though not for DNS, breaks off the handshake where it is offered
// "dot" -- which is what turning the offer off is for.
//
TEST_F(DnsOverTls, GetsThroughToAServerThatDoesAlpnForOthersOnlyWithoutIt)
{
   server.use_tls(certificate, "h2");

   make_resolver({.enabled = true, .hostname = {}, .verify = false});
   const auto [refused, nothing] = resolve("www.example.test");
   EXPECT_TRUE(refused);
   EXPECT_EQ(server.handshakes(), 0u);
   EXPECT_THAT(messages, Contains(Pair(log_level::error, HasSubstr("TLS handshake failed"))));

   make_resolver({.enabled = true, .hostname = {}, .verify = false, .alpn = false});
   const auto [ec, endpoints] = resolve("www.example.test");
   EXPECT_FALSE(ec) << ec.message();
   EXPECT_THAT(endpoints, ElementsAre(endpoint("192.0.2.1", 443)));
   EXPECT_EQ(server.handshakes(), 1u);
}

TEST_F(DnsOverTls, ReportsAServerThatIsNotThere)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false});

   //
   // A port that was free a moment ago, with nobody listening on it now.
   //
   std::string nowhere;
   {
      fake_dns_server gone(server_executor());
      nowhere = gone.address();
   }
   ASSERT_FALSE(resolver->set_servers(nowhere));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_TRUE(ec);
   EXPECT_THAT(endpoints, IsEmpty());
}

//
// The socket under the TLS session is c-ares' own, which binds it as it does for plain TCP.
//
TEST_F(DnsOverTls, SendsFromTheLocalAddress)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false});
   resolver->set_local_address(ip_address("127.0.0.3"));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   EXPECT_EQ(server.handshakes(), 1u);
   EXPECT_THAT(server.queries(), Not(IsEmpty()));
   EXPECT_THAT(server.queries(), Each(Field(&fake_dns_server::query::from, "127.0.0.3")));
}

TEST_F(DnsOverTls, FailsWhereTheLocalAddressIsNotOneOfTheHosts)
{
   make_resolver({.enabled = true, .hostname = {}, .verify = false});
   resolver->set_local_address(ip_address("192.0.2.9"));

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_EQ(ec, make_ares_error(ARES_ECONNREFUSED)) << ec.message();
   EXPECT_THAT(endpoints, IsEmpty());
   EXPECT_EQ(server.connections(), 0u);
}

// --------------------------------------------------------------------------------------------------

TEST_F(DnsOverTls, LogsTheSecretsOfTheHandshake)
{
   const test_keylog keylog;
   make_resolver(
      {.enabled = true, .hostname = {}, .verify = false, .keylog_file = keylog.path.string()});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   keylog.expect_one_tls13_handshake();
   keylog.expect_only_the_owner_can_read_it();
}

TEST_F(DnsOverTls, AppendsToTheKeyLog)
{
   const test_keylog keylog;
   std::ofstream(keylog.path) << "# an earlier run\n";
   make_resolver(
      {.enabled = true, .hostname = {}, .verify = false, .keylog_file = keylog.path.string()});

   const auto [ec, endpoints] = resolve("www.example.test");

   EXPECT_FALSE(ec) << ec.message();
   ASSERT_THAT(keylog.lines(), Not(IsEmpty()));
   EXPECT_THAT(keylog.lines().front(), ElementsAre("#", "an", "earlier", "run"));
   keylog.expect_one_tls13_handshake(1);
}

//
// Each with a file of its own, as far as each of them knows: what they write does not mix.
//
TEST_F(DnsOverTls, SharesTheKeyLogWithAnotherResolver)
{
   const test_keylog keylog;
   const tls_options tls{
      .enabled = true, .hostname = {}, .verify = false, .keylog_file = keylog.path.string()};
   make_resolver(tls);

   c_ares_async::resolver other(executor(), tls);
   const auto running_other = launch(other);
   ASSERT_FALSE(other.set_servers(server.address()));

   EXPECT_FALSE(std::get<0>(resolve("www.example.test")));
   EXPECT_FALSE(std::get<0>(run(other.resolve("www.example.test", "443"))));

   EXPECT_EQ(server.handshakes(), 2u);
   std::set<std::string> randoms;
   for (const auto& line : keylog.lines())
   {
      ASSERT_EQ(line.size(), 3u);
      randoms.insert(line[1]);
   }
   EXPECT_EQ(randoms.size(), 2u) << "one client random for each handshake";
}

TEST_F(DnsOverTls, CannotBeMadeWithAKeyLogItCannotWrite)
{
   try
   {
      c_ares_async::resolver resolver(
         executor(), {.enabled = true, .verify = false, .keylog_file = "/nonexistent/keylog"});
      ADD_FAILURE() << "a resolver with a key log it cannot write";
   }
   catch (const c_ares_async::system_error& error)
   {
      EXPECT_EQ(error.code(), c_ares_async::errc::no_such_file_or_directory) << error.what();
      EXPECT_THAT(error.what(), HasSubstr("/nonexistent/keylog"));
   }
}

#if !C_ARES_ASYNC_ANYHTTP
TEST_F(DnsOverTls, RefusesDnsOverQuicWhereItIsNotBuiltIn)
{
   //
   // Not DNS over TLS in its place, nor anything else: what is asked for is not there.
   //
   try
   {
      c_ares_async::resolver quic(executor(), {.enabled = true, .quic = true});
      ADD_FAILURE() << "a resolver for DNS over QUIC without it";
   }
   catch (const c_ares_async::system_error& error)
   {
      EXPECT_EQ(error.code(), c_ares_async::errc::operation_not_supported) << error.what();
   }
}

TEST_F(DnsOverTls, RefusesDnsOverHttpsWhereItIsNotBuiltIn)
{
   try
   {
      c_ares_async::resolver https(executor(), {.enabled = true, .https = true});
      ADD_FAILURE() << "a resolver for DNS over HTTPS without it";
   }
   catch (const c_ares_async::system_error& error)
   {
      EXPECT_EQ(error.code(), c_ares_async::errc::operation_not_supported) << error.what();
   }
}
#endif
