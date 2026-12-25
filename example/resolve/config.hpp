// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// What the command line says. Nothing in here knows an event loop, so ../corosio/resolve.cpp and
// ../asio/resolve.cpp share it.
//
#pragma once

#include <c_ares_async/tls_options.hpp>
#include <c_ares_async/types.hpp>

#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct Config
{
   int verbosity = 0; // how many times -v was given
   bool native = false;
   bool ordered = false;
   bool color = false;
   int concurrency = 10;
   std::string service = "443";
   std::string servers;
   std::string file; // where the URLs came from, which also asks for the one-line-per-host listing
   std::vector<std::string> hosts;
   c_ares_async::tls_options tls;
};

//
// The configuration, or what main() is to return right away. 'native' is how to call the resolver
// that --native uses, which each of the programs has one of its own for.
//
std::expected<Config, int> parseConfig(int argc, char* argv[], std::string_view native);

//
// 'text' as an address, or nothing where it is a name. A name that is an address already is no
// name to hang a record on, and c-ares answers it without a query.
//
std::optional<c_ares_async::IpAddress> makeAddress(std::string_view text);

// --------------------------------------------------------------------------------------------------

//
// The entries of the comma separated --server list.
//
std::vector<std::string_view> serversOf(std::string_view list);

//
// A --server entry that is a host name, and the port behind it -- colon included -- if there is
// one.
//
struct ServerName
{
   std::string_view name;
   std::string_view port;
};

//
// Tells the names on --server from the addresses, which are all c-ares takes for a server:
// "192.0.2.1", "192.0.2.1:5353", "[::1]:5353", "fe80::1%eth0" or a dns:// URI. Whatever is none of
// these is a name, with or without a port.
//
std::optional<ServerName> serverName(std::string_view server);

//
// Appends a server to a list that resolver::set_servers() takes.
//
void addServer(std::string& list, std::string_view server);

//
// 'address' in place of the name in 'server', with the port that is behind it.
//
std::string serverAddress(const ServerName& server, const c_ares_async::IpAddress& address);
