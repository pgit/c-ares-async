c-ares-async
============

A small wrapper around the `c-ares <https://c-ares.org/>`__ DNS library that makes its lookups
coroutines, of `Capy <https://github.com/cppalliance/capy>`__. They run on the event loop of
`Corosio <https://github.com/cppalliance/corosio>`__ or, through a thin bridge, on that of `Asio
<https://www.boost.org/doc/libs/release/doc/html/boost_asio.html>`__: no thread of its own, any
number of lookups in flight at once, addresses as well as HTTPS records, and over UDP, TCP, DNS over
TLS or, with anyhttp, DNS over QUIC and DNS over HTTPS.

**THIS REPOSITORY IS PURELY EXPERIMENTAL**

:doc:`programmers-guide` is the place to start. It goes through what a program does with the
library, in the order it does it, and links to :doc:`reference` for everything it mentions.

.. toctree::
   :maxdepth: 2
   :caption: Guide

   programmers-guide

.. toctree::
   :maxdepth: 1
   :caption: How it works

   design
   event-loops
   https-records
   dns-over-tls
   dns-over-quic
   dns-over-https

.. toctree::
   :maxdepth: 2
   :caption: Reference

   reference
