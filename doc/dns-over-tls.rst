.. cpp:namespace:: c_ares_async

DNS over TLS
============

c-ares has no encrypted transport of its own. `ares_set_servers_csv() <https://c-ares.org/docs/ares_set_servers_csv.html>`__
documents ``dns+tls://`` (port 853) and ``dns+https://`` (port 443) alongside ``dns://``, but, in its own
words, "the underlying implementations for those features do not yet exist and therefore will
result in errors if they are attempted to be used" -- the parser rejects both with ``ARES_EBADSTR``,
in 1.34.5 as in 1.34.8. The only TLS-related things it does have are the ``TLSA`` and ``HTTPS`` record
*types*, which are things to ask about, not ways to ask.

What it does have is `ares_set_socket_functions_ex() <https://c-ares.org/docs/ares_set_socket_functions_ex.html>`__,
which replaces its socket layer wholesale. DNS over TCP is a length-prefixed byte stream and c-ares
does that framing itself, so wrapping the stream in TLS is enough to make it DNS over TLS
(`RFC 7858 <https://www.rfc-editor.org/rfc/rfc7858>`__). That is what
:src:`src/tls_transport.cpp` does, against the OpenSSL API:

* :cpp:member:`tls_options::enabled` puts the channel in ``ARES_FLAG_USEVC | ARES_FLAG_STAYOPEN`` -- TCP only,
  and the connection outlives the query, because otherwise it is a handshake per name;
* the servers move to port 853. The ones that came from ``/etc/resolv.conf`` with ``:53`` on them are
  moved when the resolver is made, and a list given to :cpp:func:`set_servers() <resolver::set_servers>` gets the port wherever it
  names none -- a port that it does spell out is taken at face value;
* ``asocket()`` creates the socket and remembers it, ``arecvfrom()``/``asendto()`` become ``SSL_read()``
  and ``SSL_write()``, and TCP fast open is refused with ``ENOSYS`` -- it would defer the connect to
  the first write, and the first write is the one that needs a finished handshake.

The handshake itself is deliberately *not* driven from those callbacks. c-ares decides what to wait
for from the queries it has pending, which has nothing to do with what the TLS library needs next,
and answering a write-readiness event with ``EAGAIN`` because the handshake wants to read would just
spin -- a connected socket is writable nearly always. So :cpp:func:`resolver::run` calls
``tls_transport::advance()`` first, waits on whatever ``SSL_connect()`` asked for, and only lets c-ares
see the socket once there is a session on it. A handshake that fails leaves the socket poisoned,
and the next ``SSL_read()`` reports ``ECONNRESET`` so that c-ares fails the server the usual way.

DNS over QUIC and DNS over HTTPS need more than a TLS session under the byte stream: a stream of
QUIC's for each message, or an HTTP request. They are done in the same socket functions all the
same, with a bridge to anyhttp that cuts the byte stream into its messages and says itself when a
socket can be read, see :doc:`dns-over-quic` and :doc:`dns-over-https`.

Whose certificate
-----------------

A certificate is verified against the trust store that the TLS library uses by default, and
against :cpp:member:`tls_options::hostname`, which also goes into SNI. c-ares takes addresses for its servers
and nothing else, so the name cannot come from the server list: it has to be given, and a resolver
that only has the name of its server needs that name looked up first -- by another resolver, in
the clear. :src:`example/resolve` does exactly that for a name on ``--server``.

Without a name there is nothing to check the certificate against, so only its chain is verified.
:cpp:member:`tls_options::verify` set to false skips the check altogether, which is for testing.

c-ares only ever gets to see a connection that went away, so a lookup that fails for a certificate
says no more than ``ARES_ECONNREFUSED``. Why the handshake failed is in the message that goes to the
logger, and nowhere else:

.. code-block:: text

   error TLS handshake failed: hostname mismatch

ALPN
----

DNS over TLS as RFC 7858 has it does without ALPN, but there is a protocol ID for it: ``dot``,
registered by RFC 9103, which has zone transfers over TLS insist on it, and what RFC 9461 has as
``alpn=dot`` in SVCB records. The transport offers it, and says what the server picked in the
message on the handshake -- ``alpn=dot``, or ``alpn=none`` from a server that does no ALPN or does
not care, which is most of them:

.. code-block:: text

   info fd=8 TLS established: TLSv1.3, cipher=TLS_AES_256_GCM_SHA384, group=X25519 (253 bits), alpn=dot

A server that does ALPN for other protocols only is meant to break off the handshake for it
(RFC 7301, section 3.2), and :cpp:member:`tls_options::alpn` set to false gets through to that one.
DNS over QUIC and DNS over HTTPS keep their own -- ``doq``, and ``h2`` or ``http/1.1`` -- either way.

One server per name
-------------------

Of the addresses that the name of a server has, it is best to make only the first a server. All of
them would look like failover for free, but c-ares gives every query its three tries once *per
server*, with the timeout doubling each time round: a name nobody has an answer for is given up on
after 3 attempts with one server and after 12 with the four that ``one.one.one.one`` comes to. For a
list of 1000 names of popular sites that took the run from under 3 s to 8 s and more -- nearly all
of it spent waiting for a handful of them.

.. _keylog:

Decrypting a capture
--------------------

:cpp:member:`tls_options::keylog_file` names a file to append the secrets of every TLS handshake to,
in the NSS key log format: what ``SSLKEYLOGFILE`` names for curl and the browsers, and what Wireshark
reads as its "(Pre)-Master-Secret log filename", under *Preferences*, *Protocols*, *TLS*, to show
the queries and answers in a capture. The file is opened as anyhttp opens it: for appending, so
that other resolvers and other programs can write to it as well, and with mode 0600, because
whoever can read it can read the traffic. A resolver whose file cannot be opened cannot be made:
the constructor throws, with the error of ``open()``.

For DNS over TLS, the transport installs the keylog callback on its ``SSL_CTX``, which is its own,
on either event loop and with either TLS library. For DNS over QUIC and DNS over HTTPS, the name goes
to anyhttp, as ``quic::Config::tls_keylog_file`` and ``client::Config::tls_keylog_file``, which
opens the file again on every connect and fails the connect where it cannot. The resolver tries it
once when it is made, as it does for DNS over TLS, so that a bad name does not look like a server
that is not there, query after query.

DNS over HTTPS over HTTP/2 or HTTP/1.1 is not logged. anyhttp's HTTP client goes over Corosio's TLS
stream, which makes its ``SSL_CTX`` on the first handshake and does not hand it
out, so there is nothing to install the callback on. anyhttp warns of that in its own log, on every
connection, and goes on without. DNS over QUIC, and DNS over HTTPS over HTTP/3, are logged all the
same: anyhttp's QUIC has an ``SSL_CTX`` of its own.

:src:`example/resolve` takes ``--keylog FILE``, or ``SSLKEYLOGFILE`` without it:

.. code-block:: text

   $ SSLKEYLOGFILE=keys.log resolve --dot --server dns.google www.example.com
   $ cut -d' ' -f1 keys.log
   CLIENT_HANDSHAKE_TRAFFIC_SECRET
   SERVER_HANDSHAKE_TRAFFIC_SECRET
   CLIENT_TRAFFIC_SECRET_0
   SERVER_TRAFFIC_SECRET_0
   EXPORTER_SECRET

Which TLS library
-----------------

``-DC_ARES_ASYNC_TLS=OpenSSL`` (the default) or ``-DC_ARES_ASYNC_TLS=AWS-LC``, with ``-Dssl_ROOT=`` saying
where the latter is installed. The transport uses nothing beyond the OpenSSL API that AWS-LC
implements too, but for the name of the key exchange group in the log message, which the two have
under different names: :src:`src/tls_transport.cpp` goes by the headers it sees for that. With ``C_ARES_ASYNC_ANYHTTP`` it has to be OpenSSL, see :doc:`dns-over-quic`.
