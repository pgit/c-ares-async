// Copyright (c) 2026 Peter Eisenlohr
// SPDX-License-Identifier: BSL-1.0

//
// How a resolver uses DNS over TLS, QUIC or HTTPS. It is the same on either runtime, so it is in
// the namespace itself rather than in the inline one of a runtime.
//
#pragma once

#include <string>

namespace c_ares_async
{

/** Which HTTP DNS over HTTPS speaks, see @ref c_ares_async::tls_options::http. */
enum class http_version
{
   http1, ///< HTTP/1.1, over TLS on TCP: ALPN offers `http/1.1` alone
   http2, ///< HTTP/2, over TLS on TCP -- or HTTP/1.1, where the server picks that in ALPN
   http3 ///< HTTP/3, over QUIC on UDP: ALPN offers `h3`, and there is nothing to fall back to
};

/** Whether a @ref resolver uses DNS over TLS (RFC 7858), DNS over QUIC
    (RFC 9250) or DNS over HTTPS (RFC 8484), and how.

    c-ares has no encrypted transport of its own. What the library does is
    to put a TLS session under the TCP connections that c-ares opens, which
    is all it takes to turn DNS over TCP into DNS over TLS -- or to have a
    QUIC connection answer for them, one stream per query, which makes it
    DNS over QUIC, or an HTTP session, one request per query, which makes
    it DNS over HTTPS.
 */
struct tls_options
{
   /** Sends every query over TLS: no UDP, and no TCP in the clear either. */
   bool enabled = false;

   /** With @ref enabled, sends the queries over QUIC rather than over TCP:
       DNS over QUIC, on UDP port 853, with the same @ref hostname and
       @ref verify.

       Only where the library is built with it, with anyhttp's QUIC: the
       target `c_ares_async::anyhttp`, which defines `C_ARES_ASYNC_ANYHTTP`.
       Without that, a resolver asked for it cannot be made.
    */
   bool quic = false;

   /** With @ref enabled, sends the queries as HTTPS requests rather than
       over TLS: DNS over HTTPS, each query a POST to @ref path, on TCP port
       443, with the same @ref hostname and @ref verify. HTTP/2, or HTTP/1.1
       where that is all the server speaks -- or what @ref http says.

       Only where the library is built with it, with anyhttp's HTTP client,
       as for @ref quic. It is the one or the other: a resolver asked for
       both cannot be made.
    */
   bool https = false;

   /** The name of the server, for SNI and for its certificate to be checked
       against.

       c-ares knows its servers by address and nothing else, so the name has
       to come from here. Without one there is no SNI, and @ref verify still
       checks that the certificate is one to trust but not whose it is --
       which is no more than knowing that the server is somebody.

       With @ref https, it is also the host of the URL that the queries go
       to, and the server's address is where there is none: the certificate
       is then checked against that address, which takes a certificate that
       is issued for it.
    */
   std::string hostname;

   /** Whether the certificate of the server is verified, against the trust
       store that the TLS library uses by default.

       Without this any certificate is taken, and with it anybody who is in
       a position to answer for the server. That is for testing.
    */
   bool verify = true;

   /** Whether DNS over TLS offers `dot` in ALPN, the protocol ID that is
       registered for it (RFC 9103, which has zone transfers over TLS insist
       on it; RFC 9461 has it as `alpn=dot` in SVCB records).

       Plain DNS over TLS (RFC 7858) does without, and a server that does not
       do ALPN, or does not care, ignores the offer -- most of them do. One
       that does ALPN for other protocols only is meant to break off the
       handshake, though (RFC 7301, section 3.2), which is what turning it
       off is for. What the server picked, if anything, is in the message
       the logger gets for the handshake.

       Only for DNS over TLS: DNS over QUIC has `doq` and DNS over HTTPS has
       `h3`, `h2` or `http/1.1`, which they cannot do without -- see
       @ref http for which of those.
    */
   bool alpn = true;

   /** With @ref https, the path of the URL that the queries are sent to:
       `/dns-query`, as most servers have it, unless told otherwise. The rest
       of the URL is `https://`, @ref hostname and the port of the server.
    */
   std::string path = "/dns-query";

   /** With @ref https, which HTTP the queries go over.

       @ref http_version::http2, the default, has ALPN offer `h2` ahead of
       `http/1.1`, and the session speaks what the server picks of the two.

       @ref http_version::http1 offers `http/1.1` alone, so the session
       speaks HTTP/1.1 with a server that would have HTTP/2 as well: one
       request at a time, its answer included. That is for a server whose
       HTTP/2 is not to be relied on, or for seeing what its HTTP/1.1 does.

       @ref http_version::http3 speaks HTTP/3, over QUIC on the same port,
       UDP rather than TCP -- what a server advertises as `alpn=h3` in its
       SVCB or HTTPS record (RFC 9461). It is HTTP/3 or nothing: where UDP
       does not get through, or the server has no HTTP/3, the connection
       fails, and there is no falling back to TCP, as a browser would.
    */
   http_version http = http_version::http2;

   /** Where to append the secrets of every TLS handshake, so that a capture
       of the traffic can be decrypted: in the NSS key log format that
       `SSLKEYLOGFILE` names for curl and the browsers, and that Wireshark
       reads as its "(Pre)-Master-Secret log filename". Empty, the default,
       logs nothing.

       A debugging aid: whoever can read the file can read the traffic, so
       it is created with mode 0600. It is appended to, and can be shared
       with other resolvers and other programs. The resolver opens it when it
       is made, and cannot be made where the file cannot be written. The
       library does not look at `SSLKEYLOGFILE` itself, that is for the
       program to do.

       DNS over TLS, DNS over QUIC and DNS over HTTPS over HTTP/3 are logged
       on either runtime. DNS over HTTPS over HTTP/2 or HTTP/1.1 is logged on
       Asio only: on Corosio, anyhttp's HTTP client goes over Corosio's TLS
       stream, which does not let anyhttp at its TLS library, and anyhttp
       warns of that, on every connection, in its own log.
    */
   std::string keylog_file;
};

} // namespace c_ares_async
