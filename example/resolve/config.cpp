// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

#include "config.hpp"

#include <boost/corosio/ip_address.hpp>
#include <boost/program_options.hpp>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <ranges>
#include <unordered_set>
#include <utility>

#include <fcntl.h>
#include <unistd.h>

namespace po = boost::program_options;

std::optional<c_ares_async::IpAddress> makeAddress(std::string_view text)
{
   auto [ec, address] = boost::corosio::make_ip_address(text);
   return ec ? std::nullopt : std::optional(address);
}

//
// The host of a URL, which is all of it that DNS is ever asked about. Anything without a scheme
// is taken to start at the host already, so a plain host name comes back as it is.
//
static std::string_view hostOf(std::string_view url)
{
   //
   // "://" only ends a scheme where it comes first -- further in, it belongs to a path or query.
   //
   if (const auto scheme = url.find("://"); scheme < url.find_first_of("/?#"))
      url.remove_prefix(scheme + 3);

   url = url.substr(0, url.find_first_of("/?#"));

   if (const auto at = url.rfind('@'); at != std::string_view::npos)
      url.remove_prefix(at + 1); // user:password@

   //
   // An IPv6 address comes in brackets, which is what keeps its colons apart from the one in
   // front of a port. Without brackets, more than one colon means there is no port.
   //
   if (url.starts_with('['))
      return url.substr(1, url.find(']') - 1);

   const auto colon = url.find(':');
   return colon == url.rfind(':') ? url.substr(0, colon) : url;
}

//
// Appends the hosts of the URLs in 'path' to 'hosts', one URL per line, skipping blank lines and
// '#' comments. Several URLs on one host are still only one name to look up, so every host is
// taken once, where it comes first. Returns false if the file cannot be read.
//
static bool readHosts(const std::string& path, std::vector<std::string>& hosts)
{
   std::ifstream file(path);
   if (!file)
      return false;

   std::unordered_set<std::string> seen(hosts.begin(), hosts.end());
   for (std::string line; std::getline(file, line);)
   {
      const auto first = line.find_first_not_of(" \t\r");
      if (first == std::string::npos || line[first] == '#')
         continue;

      const auto last = line.find_last_not_of(" \t\r");
      std::string host(hostOf(std::string_view(line).substr(first, last - first + 1)));
      std::ranges::transform(host, host.begin(), [](unsigned char c) { return std::tolower(c); });

      if (!host.empty() && seen.insert(host).second)
         hosts.push_back(std::move(host));
   }

   return !file.bad();
}

std::vector<std::string_view> serversOf(std::string_view list)
{
   std::vector<std::string_view> servers;
   for (const auto part : std::views::split(list, ','))
   {
      const std::string_view server(part);
      if (const auto first = server.find_first_not_of(" \t"); first != std::string_view::npos)
         servers.push_back(server.substr(first, server.find_last_not_of(" \t") - first + 1));
   }

   return servers;
}

std::optional<ServerName> serverName(std::string_view server)
{
   if (server.contains("://") || server.contains('[') || server.contains('%'))
      return std::nullopt;

   const auto colon = server.find(':');
   if (colon != server.rfind(':'))
      return std::nullopt; // a bare IPv6 address, which has several colons and no port

   const auto name = server.substr(0, colon);
   if (name.empty() || makeAddress(name))
      return std::nullopt;

   return ServerName{name, colon == std::string_view::npos ? "" : server.substr(colon)};
}

//
// The host names among the servers, each of them once.
//
static std::vector<std::string> serverNames(std::string_view servers)
{
   std::vector<std::string> names;
   for (const auto server : serversOf(servers))
   {
      const auto named = serverName(server);
      if (named && !std::ranges::contains(names, named->name))
         names.emplace_back(named->name);
   }

   return names;
}

void addServer(std::string& list, std::string_view server)
{
   list += list.empty() ? "" : ",";
   list += server;
}

std::string serverAddress(const ServerName& server, const c_ares_async::IpAddress& address)
{
   //
   // An IPv6 address only needs its brackets once there is a port behind it.
   //
   return server.port.empty() ? address.to_string()
          : address.is_v6()   ? std::format("[{}]{}", address.to_string(), server.port)
                              : address.to_string() + std::string(server.port);
}

std::expected<Config, int> parseConfig(int argc, char* argv[], std::string_view native)
{
   Config config;

   po::options_description desc("Allowed options");
   auto opts = desc.add_options();
   opts("help,h", "produce help message");
   opts("verbose,v", po::value<std::vector<std::string>>()->zero_tokens(),
        "show what the library has to say, and anyhttp's info; twice (-vv) for anyhttp's debug "
        "and a ruler per step of the event loop");
   const auto instead = std::format("use {} instead of c-ares", native);
   opts("native", po::bool_switch(&config.native), instead.c_str());
   opts("service,s", po::value(&config.service)->default_value(config.service),
        "service name or port number to resolve for");
   opts("server,n", po::value(&config.servers),
        "DNS server(s) to query instead of the ones from /etc/resolv.conf, comma separated "
        "addresses or host names (c-ares only) -- try 192.0.2.1 for a black hole");
   opts("dot,t", po::bool_switch(&config.tls.enabled),
        "use DNS over TLS (RFC 7858) -- forces TCP and moves the servers to port 853 (c-ares "
        "only)");
   opts("doq,q", po::bool_switch(&config.tls.quic),
        "use DNS over QUIC (RFC 9250) instead -- on UDP port 853, with --tls-hostname and "
        "--tls-no-verify as for --dot (c-ares on Corosio only, and a build with "
        "C_ARES_ASYNC_ANYHTTP)");
   opts("doh", po::bool_switch(&config.tls.https),
        "use DNS over HTTPS (RFC 8484) instead -- POSTs on TCP port 443, over HTTP/2 unless "
        "told --doh-http1 or --doh-http3, with --tls-hostname and --tls-no-verify as for --dot "
        "(c-ares on Corosio only, and a build with C_ARES_ASYNC_ANYHTTP)");
   opts("doh-path", po::value(&config.tls.path)->default_value(config.tls.path),
        "path of the URL that --doh sends the queries to");
   opts("doh-http1", po::value<bool>()->zero_tokens()->notifier([&config](bool) {
      config.tls.http = c_ares_async::http_version::http1;
   }),
        "offer \"http/1.1\" only in ALPN with --doh, not \"h2\", so that it speaks HTTP/1.1 "
        "with a server that has HTTP/2 as well");
   opts("doh-http3", po::value<bool>()->zero_tokens()->notifier([&config](bool) {
      config.tls.http = c_ares_async::http_version::http3;
   }),
        "speak HTTP/3 with --doh, over QUIC on UDP port 443, as a server with \"alpn=h3\" in its "
        "HTTPS record has it -- with no falling back to TCP where that fails");
   opts("tls-hostname", po::value(&config.tls.hostname),
        "server name to use for SNI and to verify the certificate against, e.g. "
        "one.one.one.one -- a host name given as --server is used unless told otherwise");
   opts("tls-no-verify",
        po::value<bool>()->zero_tokens()->notifier([&config](bool) { config.tls.verify = false; }),
        "accept any certificate (testing only)");
   opts("no-alpn",
        po::value<bool>()->zero_tokens()->notifier([&config](bool) { config.tls.alpn = false; }),
        "do not offer \"dot\" in ALPN with --dot, for a server that does ALPN for other "
        "protocols only and breaks off the handshake for it");
   opts("keylog", po::value(&config.tls.keylog_file)->value_name("FILE"),
        "append the secrets of every TLS handshake with the DNS servers to FILE, in the key log "
        "format that Wireshark reads, to decrypt a capture with; default: $SSLKEYLOGFILE, as for "
        "curl, with --dot, --doq or --doh. On Corosio, --doh is logged with --doh-http3 only");
   opts("file,f", po::value(&config.file),
        "file of URLs to resolve the hosts of, one per line -- the results are listed one line "
        "per host: name, first IPv4 address, first IPv6 address, HTTPS record");
   opts("concurrency,c", po::value(&config.concurrency)->default_value(config.concurrency),
        "number of hosts to look up at the same time");
   opts("ordered,o", po::bool_switch(&config.ordered),
        "print the results in the order the hosts were given, rather than as the answers come in");
   opts("color", po::bool_switch(&config.color),
        "colour the output even where it does not go to a terminal, e.g. into 'less -R'");
   opts("host", po::value(&config.hosts)->multitoken(), "host name(s) to resolve");

   po::positional_options_description positional;
   positional.add("host", -1);

   //
   // Where curl and the browsers log their TLS secrets to, for Wireshark -- which --keylog says
   // otherwise, and which is nothing to complain about where there is no TLS to log.
   //
   const char* sslkeylogfile = std::getenv("SSLKEYLOGFILE");

   po::variables_map vm;
   try
   {
      const auto parsed =
         po::command_line_parser(argc, argv).options(desc).positional(positional).run();
      po::store(parsed, vm);
      po::notify(vm);
      config.verbosity =
         static_cast<int>(std::ranges::count(parsed.options, "verbose", &po::option::string_key));
   }
   catch (const po::error& ex)
   {
      std::cerr << ex.what() << '\n' << desc;
      return std::unexpected(EXIT_FAILURE);
   }

   if (vm.count("help"))
   {
      const auto program = std::filesystem::path(argv[0]).filename().string();
      std::cout << std::format("Usage: {0} [options] <host>...\n"
                               "       {0} [options] --file <urls>\n",
                               program)
                << desc;
      return std::unexpected(EXIT_SUCCESS);
   }

   if (config.concurrency < 1)
   {
      std::cerr << "--concurrency has to be at least 1\n" << desc;
      return std::unexpected(EXIT_FAILURE);
   }

   if (!config.file.empty() && !readHosts(config.file, config.hosts))
   {
      std::cerr << "cannot read " << config.file << ": " << std::strerror(errno) << '\n';
      return std::unexpected(EXIT_FAILURE);
   }

   if (config.hosts.empty())
   {
      std::cerr << "no host given\n" << desc;
      return std::unexpected(EXIT_FAILURE);
   }

   if (config.tls.quic && config.tls.https)
   {
      std::cerr << "--doq and --doh are two ways of asking, choose one\n" << desc;
      return std::unexpected(EXIT_FAILURE);
   }

   if (!vm["doh-path"].defaulted() && !config.tls.https)
   {
      std::cerr << "--doh-path only applies with --doh\n" << desc;
      return std::unexpected(EXIT_FAILURE);
   }

   if (vm.count("doh-http1") && vm.count("doh-http3"))
   {
      std::cerr << "--doh-http1 and --doh-http3 are the one or the other\n" << desc;
      return std::unexpected(EXIT_FAILURE);
   }

   for (const auto* option : {"doh-http1", "doh-http3"})
      if (vm.count(option) && !config.tls.https)
      {
         std::cerr << "--" << option << " only applies with --doh\n" << desc;
         return std::unexpected(EXIT_FAILURE);
      }

   //
   // DNS over QUIC and DNS over HTTPS have an ALPN of their own, which they cannot do without.
   //
   if (!config.tls.alpn && (!config.tls.enabled || config.tls.quic || config.tls.https))
   {
      std::cerr << "--no-alpn only applies with --dot\n" << desc;
      return std::unexpected(EXIT_FAILURE);
   }

   // DNS over QUIC and DNS over HTTPS are the other encrypted transports, and take what DNS over
   // TLS does
   config.tls.enabled = config.tls.enabled || config.tls.quic || config.tls.https;
   const std::string_view transport = config.tls.quic    ? "--doq"
                                      : config.tls.https ? "--doh"
                                                         : "--dot";

   if (config.tls.enabled)
   {
      if (config.native)
      {
         std::cerr << std::format("{} is not supported by {}\n", transport, native) << desc;
         return std::unexpected(EXIT_FAILURE);
      }

      //
      // A server given by name has said what its certificate is for already, and saying it a
      // second time is a chore. An address is no name to check a certificate against, though, and
      // of several names none is the one for all of the servers -- rather than quietly talk to
      // whoever answers, say so.
      //
      if (config.tls.hostname.empty())
      {
         const auto names = serverNames(config.servers);
         if (names.size() == 1)
         {
            config.tls.hostname = names.front();
         }
         else if (config.tls.verify)
         {
            std::cerr << transport
                      << (names.empty() ? " needs a name to verify the server certificate "
                                          "against: a host name as --server, or --tls-hostname"
                                        : ": --server names several hosts, so it needs "
                                          "--tls-hostname to verify their certificates against")
                      << ", or --tls-no-verify to skip the check\n"
                      << desc;
            return std::unexpected(EXIT_FAILURE);
         }
      }
   }
   else if (!config.tls.hostname.empty() || !config.tls.verify)
   {
      std::cerr << "--tls-hostname and --tls-no-verify only apply with --dot, --doq or --doh\n"
                << desc;
      return std::unexpected(EXIT_FAILURE);
   }
   else if (vm.count("keylog"))
   {
      std::cerr << "--keylog only applies with --dot, --doq or --doh\n" << desc;
      return std::unexpected(EXIT_FAILURE);
   }

   if (config.tls.enabled && !vm.count("keylog") && sslkeylogfile)
      config.tls.keylog_file = sslkeylogfile;

   //
   // The resolver would throw for a file it can't write, and nothing would catch that. Opened the
   // way the library opens it, and closed again, that is said here instead.
   //
   if (!config.tls.keylog_file.empty())
   {
      const int fd =
         ::open(config.tls.keylog_file.c_str(), O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
      if (fd < 0)
      {
         std::cerr << std::format("can't write the TLS key log '{}': {}\n", config.tls.keylog_file,
                                  std::strerror(errno));
         return std::unexpected(EXIT_FAILURE);
      }
      ::close(fd);
   }

   return config;
}
