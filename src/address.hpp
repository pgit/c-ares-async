// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// The addresses that c-ares hands over, as the interface has them.
//
#pragma once

#include <c_ares_async/types.hpp>

#include <boost/corosio/ipv4_address.hpp>
#include <boost/corosio/ipv6_address.hpp>

#include <netinet/in.h>
#include <sys/socket.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <optional>
#include <string>

namespace c_ares_async::detail
{

//
// The bytes of an IPv4 or IPv6 address, as the text of it. What c-ares hands over in the
// "ipv4hint" and "ipv6hint" parameters of an HTTPS record is the wire format, not an endpoint.
//
inline std::string address_text(const std::array<unsigned char, 4>& bytes)
{
   return boost::corosio::ipv4_address(bytes).to_string();
}

inline std::string address_text(const std::array<unsigned char, 16>& bytes)
{
   return boost::corosio::ipv6_address(bytes).to_string();
}

//
// 'address' as a TcpEndpoint, or nothing where it is of another family.
//
inline std::optional<TcpEndpoint> make_endpoint(const sockaddr* address, std::size_t length)
{
   if (address->sa_family == AF_INET && length >= sizeof(sockaddr_in))
   {
      sockaddr_in sa{};
      std::memcpy(&sa, address, sizeof(sa));

      boost::corosio::ipv4_address::bytes_type bytes;
      std::memcpy(bytes.data(), &sa.sin_addr, bytes.size());
      return TcpEndpoint(boost::corosio::ipv4_address(bytes), ntohs(sa.sin_port));
   }

   if (address->sa_family == AF_INET6 && length >= sizeof(sockaddr_in6))
   {
      sockaddr_in6 sa{};
      std::memcpy(&sa, address, sizeof(sa));

      boost::corosio::ipv6_address::bytes_type bytes;
      std::memcpy(bytes.data(), &sa.sin6_addr, bytes.size());
      return TcpEndpoint(boost::corosio::ipv6_address(bytes, sa.sin6_scope_id),
                         ntohs(sa.sin6_port));
   }

   return std::nullopt;
}

} // namespace c_ares_async::detail
