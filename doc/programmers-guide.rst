.. cpp:namespace:: c_ares_async

Programmer's guide
==================

This goes through what a program does with the library, from its first lookup to shutting down.
The code is taken from :src:`doc/snippets.cpp`, which is compiled with every build. What is about
how it is all done rather than how it is used has a page of its own, starting with
:doc:`design`.

.. contents:: On this page
   :local:
   :depth: 2

Prerequisites
-------------

A C++20 compiler, c-ares 1.34 or later, OpenSSL or AWS-LC, and Capy and Corosio, which the build
fetches -- with Boost 1.88 or later for a program that is Asio's. The README has :src:`the full list
<README.md>`, and the ways to get the library into a build. A program on Corosio links the library,
and one on Asio the bridge, which brings the library along:

.. code-block:: cmake

   target_link_libraries(app PRIVATE c_ares_async::c_ares_async)
   target_link_libraries(app PRIVATE c_ares_async::asio)

There is one header to include, which has everything but what is for Asio:

.. code-block:: cpp

   #include <c_ares_async.hpp>

The interface is written in the coroutines of Capy and the addresses of Corosio. They have names in
``c_ares_async``, such as :cpp:type:`Task` and :cpp:type:`TcpEndpoint`, which :ref:`the reference
<types>` lists.

A first lookup
--------------

The whole of a program on Corosio, which looks up the addresses of a name:

.. literalinclude:: ../example/corosio/minimal.cpp
   :language: cpp
   :start-at: #include <c_ares_async.hpp>

A :cpp:class:`resolver` is made on an executor, and from then on everything it does happens there.
There is no thread behind it, so nothing happens unless the context runs. The same program on Asio
is :src:`example/asio/minimal.cpp`, and :ref:`from-asio` goes through it.

Running the resolver
--------------------

**Nothing is received without** :cpp:func:`resolver::run`. A lookup sends its query, but the
waiting, for the sockets of c-ares and for its timeouts, is done in there, and the resolver does not
start it by itself. So nothing of it goes on once the coroutine it belongs to is through.

Next to the lookups
^^^^^^^^^^^^^^^^^^^

``capy::when_any`` runs it next to the work that does the lookups. Once the work is done, that
stops :cpp:func:`run() <resolver::run>`, and the coroutine goes on when both are through, before the
resolver goes:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [next-to-run]
   :end-before: // [next-to-run-end]

The work has to come back without an error, whatever the lookups came to: ``when_any`` takes no
other branch for a winner, and stops nothing for one that fails.

On its own
^^^^^^^^^^

Where there is no coroutine to put it in, :cpp:func:`resolver::launch` starts it, and
:cpp:func:`resolver::join` stops it and waits until it is through:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [launch]
   :end-before: // [launch-end]

.. warning::

   A resolver that is launched has to be joined before it goes. One that is not ends the program
   with ``std::terminate``, as a ``std::thread`` does that is still joinable. That goes for every way
   out of the coroutine, an exception among them, so prefer ``when_any`` where there is a choice.

The operations
--------------

:cpp:func:`resolver::resolve` and :cpp:func:`resolver::resolve_https` are coroutines that yield the
error and the result as a tuple:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [coroutine]
   :end-before: // [coroutine-end]

What they return is a ``capy::task`` of ``capy::results``, which is what the combinators of Capy and
Corosio take: a lookup goes into ``corosio::timeout()`` and ``capy::when_all()`` as it is. The
examples from here on take a resolver that is running.

.. _from-asio:

From a program that is Asio's
-----------------------------

Two things make the library one for Asio, and both are headers of their own:

.. code-block:: cpp

   #include <c_ares_async/ext/asio/capy_spawn.hpp>
   #include <c_ares_async/ext/asio/io_backend.hpp>

:cpp:func:`make_asio_backend` has the resolver wait on Asio's event loop, so that the
``asio::io_context`` is the only one there is. And :cpp:func:`capy_spawn` is what ``co_spawn()`` is
for an ``awaitable``: it runs a coroutine of Capy's on an executor of Asio's, as an operation that
takes any completion token. Without one it is deferred, and can be awaited as it is:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [asio-awaitable]
   :end-before: // [asio-awaitable-end]

What went wrong with the lookup is in the result. The ``std::exception_ptr`` that comes ahead of it
is for what the coroutine throws, which ``use_awaitable`` and the like throw again. A callback sees
both:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [asio-callback]
   :end-before: // [asio-callback-end]

It is called on its associated executor, if it has one, and never from inside the function that it
is given to.

**Anything that is a coroutine of Capy's goes into it**, not only the lookups. What takes more than
one of them is best written as one, with what Capy has for that, and spawned as a whole. The
resolver needs no :cpp:func:`launch() <resolver::launch>` then:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [asio-task]
   :end-before: // [asio-task-end]

The task is to be made right there, in the second pair of parentheses.

Handling errors
---------------

A lookup fails with a c-ares status code in :cpp:func:`ares_category`, which
:cpp:func:`make_ares_error` makes something to compare against, or with
:cpp:var:`errors::canceled`:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [errors]
   :end-before: // [errors-end]

The ones to expect:

.. list-table::
   :header-rows: 1

   * - Error
     - What it means
   * - ``ARES_ENOTFOUND``
     - There is no such name.
   * - ``ARES_ENODATA``
     - The name is there, a record of the type asked for is not. For an HTTPS record that is the
       common case rather than a problem.
   * - ``ARES_ETIMEOUT``
     - The servers do not answer.
   * - ``ARES_ECONNREFUSED``
     - The servers cannot be reached. With DNS over TLS this is also what a certificate that was
       turned down looks like, see :ref:`logging`.
   * - :cpp:var:`errors::canceled`
     - The lookup was cancelled, or :cpp:func:`resolver::run` was stopped, or the resolver went away.

None of this is thrown. What throws is the constructor of the :cpp:class:`resolver`, where c-ares or
the TLS library cannot be set up, and :cpp:func:`resolver::run` and :cpp:func:`resolver::launch`,
with ``std::logic_error``, where it is running already.

Addresses
---------

:cpp:func:`resolver::resolve` looks up the addresses of both families, the way
``ares_getaddrinfo()`` does for a stream socket. ``/etc/hosts`` and the search domains are taken
into account and the endpoints come sorted, the one to try first in front. An address in place of
the name is taken as it is, without a query.

The second argument is the port that every endpoint gets, by its number or by the name it has in
``/etc/services``. It does not take part in the question, so a service that is not in there is
no error: it comes to port 0, as an empty one does.

HTTPS records
-------------

An :cpp:struct:`https_record` tells a client which protocols an endpoint speaks before it connects:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [https-records]
   :end-before: // [https-records-end]

A record with a :cpp:member:`priority <https_record::priority>` of 0 is an alias, where
:cpp:member:`target <https_record::target>` names the host to go on with. Any other describes a
service, with :cpp:member:`params <https_record::params>` saying how to reach it, one string per
parameter the way a zone file has it, like ``alpn=h3,h2``. :doc:`https-records` has more on what
comes back.

.. _both-at-once:

Addresses and records at once
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

These are two separate questions, and c-ares has no trouble with several of them in flight, so the
records cost no second round trip:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [both-at-once]
   :end-before: // [both-at-once-end]

Given the two lookups as they are, ``when_all`` would stop the one for the addresses as soon as the
other says that there is no record, which is the common case.

Which servers to ask
--------------------

A resolver starts out with the servers of the system, from ``/etc/resolv.conf``.
:cpp:func:`resolver::set_servers` replaces them:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [set-servers]
   :end-before: // [set-servers-end]

They have to be addresses. A server that only has a name needs that name looked up first, by another
resolver.

Where to send from
------------------

The queries go out from whichever address the system's routes pick for the server. On a host with
more than one, :cpp:func:`resolver::set_local_address` chooses, for the servers of its family:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [local-address]
   :end-before: // [local-address-end]

It is the same over UDP, TCP, DNS over TLS, DNS over QUIC and DNS over HTTPS. It holds for the
connections made after it, so it goes with :cpp:func:`resolver::set_servers`, before the first
lookup. An address that is not one of the host's is no error until there is something to send: then
the lookups fail with ``ARES_ECONNREFUSED``, as for a server that cannot be reached.

DNS over TLS
------------

:cpp:struct:`tls_options` is given to the constructor, as it is for all the queries of a resolver or
for none of them:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [dns-over-tls]
   :end-before: // [dns-over-tls-end]

.. warning::

   Without a :cpp:member:`hostname <tls_options::hostname>` the certificate chain is verified, but
   not whose certificate it is. Setting :cpp:member:`verify <tls_options::verify>` to false takes
   any certificate at all, which is for testing.

How the transport works, and why one name is better off as one server, is in :doc:`dns-over-tls`.

DNS over QUIC and DNS over HTTPS
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

With :cpp:member:`quic <tls_options::quic>` or :cpp:member:`https <tls_options::https>` as well, the
queries go over QUIC, on port 853, or as HTTPS requests, on port 443, with the same
:cpp:member:`hostname <tls_options::hostname>` and :cpp:member:`verify <tls_options::verify>`.
Both take anyhttp, which the library is built with where ``C_ARES_ASYNC_ANYHTTP`` is on, see
:doc:`dns-over-quic` and :doc:`dns-over-https`, and Corosio's event loop or Asio's. Without the
one or the other, a resolver asked for either cannot be made: the constructor throws, with
``errc::operation_not_supported``.

Decrypting a capture
^^^^^^^^^^^^^^^^^^^^

:cpp:member:`keylog_file <tls_options::keylog_file>` names a file that the secrets of every TLS
handshake are appended to, in the key log format that Wireshark reads as its "(Pre)-Master-Secret
log filename". With it, a capture of the queries can be read in the clear. The library does not
look at ``SSLKEYLOGFILE``, which curl and the browsers go by, so a program that wants to does that
itself:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [keylog]
   :end-before: // [keylog-end]

The file is created with mode 0600, because whoever can read it can read the traffic, and a
resolver whose file cannot be written cannot be made. DNS over HTTPS over HTTP/2 or HTTP/1.1 is
the exception, where nothing is logged, see :ref:`keylog`.

.. _logging:

Logging
-------

The library writes nowhere by itself. What it has to say goes to the function given to
:cpp:func:`resolver::set_logger`, with a :cpp:enum:`log_level` that says how much it matters:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [logging]
   :end-before: // [logging-end]

This is worth having for DNS over TLS in particular. All c-ares gets to see of a handshake that
failed is a connection that went away, so the lookup says no more than ``ARES_ECONNREFUSED``, and
the reason is in the message and nowhere else.

The function is called on a thread that runs the executor, from inside the operations of the
resolver. It should come back quickly, and must not destroy the resolver.

Cancellation
------------

.. warning::

   **Cancelling one lookup cancels all of them.** c-ares has no handle for a single request, so what
   a cancellation can do is ``ares_cancel()``, for the whole resolver. Every pending operation then
   completes with :cpp:var:`errors::canceled`. Use c-ares 1.34.7 or later where lookups get
   cancelled, as earlier ones can run into `GHSA-6wfj-rwm7-3542
   <https://github.com/c-ares/c-ares/security/advisories/GHSA-6wfj-rwm7-3542>`__ here. CMake warns
   about it.

With a stop token
^^^^^^^^^^^^^^^^^

What cancels a lookup is the ``std::stop_token`` of the coroutine that awaits it:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [stop-token]
   :end-before: // [stop-token-end]

That is also what Capy's combinators go by, so ``when_any`` and ``when_all`` cancel the lookups in
the branches that they stop: ``when_any`` once another one has won, and ``when_all`` once another one
has failed.

``corosio::timeout()`` gives a lookup a deadline. The lookup is cancelled just the same, but what it
reports in that place is its own code, not :cpp:var:`errors::canceled`:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [timeout]
   :end-before: // [timeout-end]

``corosio::timeout()`` needs the event loop of Corosio, and ends the program on any other.

On Asio
^^^^^^^

:cpp:func:`capy_spawn` triggers the stop token on a cancellation of the terminal type, which is what
``cancel_after()`` and the awaitable operator ``||`` send. A partial or total cancellation alone is
ignored. ``cancel_after()`` gives a lookup a deadline:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [cancel-after]
   :end-before: // [cancel-after-end]

A ``cancellation_signal`` does it when told:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [cancel-signal]
   :end-before: // [cancel-signal-end]

Lifetime
--------

**The resolver goes last of what uses it:** after its :cpp:func:`run() <resolver::run>`, which
``when_any`` and :cpp:func:`join() <resolver::join>` see to, and before its context. It stays where it
was made, and can be neither copied nor moved.

Stopping :cpp:func:`run() <resolver::run>` fails the lookups that are pending with
:cpp:var:`errors::canceled`, as there is nothing to complete them otherwise. So does destroying the
resolver. Either way their coroutines are not resumed from in there but by their executor, so the
context has to run for them to be.

A context may go with coroutines still suspended on it. That unwinds them: nothing is resumed, their
frames are destroyed, and with them a resolver that runs under ``when_any``. A resolver that is
launched is not up to that, see :ref:`event-loop-constraints`.

:doc:`design` says what happens to what is in flight, and why.

Threads
-------

A resolver is an I/O object like any other: **any number of resolvers may be in use at the same time,
on whichever threads, but each of them is for one thread at a time.**

That is about more than the calls a program makes. :cpp:func:`run() <resolver::run>` is at work, too,
whenever a socket is ready or a timeout has passed. On a context that one thread runs, nothing more
is needed. Where the context runs on several, make the executor of the resolver a strand, and use the
resolver from inside that strand only:

* **Start the lookups from a coroutine on the strand.** That is where the coroutine resumes, too.
* **Cancel them from there.** A cancellation calls into the resolver on the thread that sends it:
  the one that requests the stop or, on Asio, emits the cancellation signal. So it has to come from
  a coroutine on the same strand, not from another thread.
* **Configure the resolver there**, with :cpp:func:`resolver::set_servers`,
  :cpp:func:`resolver::set_local_address` and :cpp:func:`resolver::set_logger`. The logger is called
  from inside the strand.
* **Run it there**, which :cpp:func:`resolver::launch` does by itself.
* **Destroy it there**, or once the threads are through. Making it before the threads start is
  fine as well.

On Corosio, that is a coroutine that is started on a ``capy::strand``. This is ``look_up()`` from
above, as it is:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [strand-corosio]
   :end-before: // [strand-corosio-end]

A resolver that is made anywhere else takes the strand itself. The :cpp:type:`Executor` is a
``capy::any_executor``, which takes no strand, so that is a constructor of its own, see
:ref:`event-loop-constraints`.

On Asio, it is a coroutine on a strand just the same:

.. literalinclude:: snippets.cpp
   :language: cpp
   :start-after: // [strand]
   :end-before: // [strand-end]

The other way of putting threads to work needs no strand: a context for every thread, run by that
thread alone, and a resolver of its own on each.

c-ares has a library initialization of its own, ``ares_library_init()`` and
``ares_library_cleanup()``, neither of which is thread safe. They are the program's to call, not the
resolver's, which calls neither: ``ares_library_init()`` once before any other c-ares function and
before the program starts any other thread, and ``ares_library_cleanup()`` once it has ended them
all, as `the c-ares documentation <https://linux.die.net/man/3/ares_library_init>`__ says -- the
threads of the context included, so the context goes first. On Linux, c-ares does without them, but
``main()`` in :src:`example/corosio/resolve.cpp` calls them all the same.

:src:`test/threads_test.cpp` does all of this, on both event loops and over UDP as well as TLS: one
resolver on a strand of a context that four threads run, with the lookups of eight coroutines in
flight at once; sixteen resolvers on such a context, each on a strand of its own; and a context per
thread. The ``tsan`` and ``anyhttp-tsan`` presets run it with the thread sanitizer, on both.

Pseudo code for looking up many names
-------------------------------------

One resolver is enough for any number of names, as c-ares keeps the queries apart. What is left to
the program is how many of them to have in flight, which comes to a number of workers that share
one list. They all run on one thread and only ever switch at a ``co_await``, so no lock is needed:

.. code-block:: text

   next = 0

   worker():
       while next < hosts.size():
           host = hosts[next++]
           ec, endpoints = co_await resolver.resolve(host, "443")
           report(host, ec, endpoints)

   when_any(resolver.run(), when_all(worker() times concurrency))

Keep in mind that cancelling any of these lookups cancels all of them, which is what a program that
stops on a signal wants. A worker should ask whether it was cancelled itself rather than go by the
error of the lookup, as an answer that was on its way when the signal came is a good one, and going
by that alone it would start on the next name. The real thing is ``resolveAll()`` in
:src:`example/corosio/resolve.cpp`, and on Asio in :src:`example/asio/resolve.cpp`.

Pseudo code for driving c-ares from an event loop
-------------------------------------------------

There is nothing a program has to do for this, as it is what the library is for, but it is the
shortest way to say how it works. c-ares says which sockets it wants watched,
:cpp:func:`resolver::run` waits for all of them at once, and c-ares is told when one of them is
ready:

.. code-block:: text

   // c-ares calls this for every socket it opens, closes or changes its interest in
   on_socket_state(fd, readable, writable):
       if not readable and not writable:
           forget(fd)                       // about to be closed, and still valid for now
       else:
           sockets[fd].want = { readable, writable }
       wake()                               // there is something else to wait for now

   run():
       until stopped:
           waits = [ until woken ]
           for socket in sockets:
               for event in what socket, or its TLS handshake, wants:
                   waits += until socket is ready for event
           if ares_timeout() says something is in flight:
               waits += that long

           winner = co_await when_any(waits)        // stops the others, and waits for them

           if winner is a socket that still wants the event:
               if its handshake of DNS over TLS is not finished:
                   advance it
               else:
                   ares_process_fds(channel, { socket.fd, event })
           if winner is the timeout:
               ares_process_fds(channel, no events)

       ares_cancel(channel)                 // nothing would complete these any more

   // c-ares calls this from inside ares_getaddrinfo() or ares_process_fds()
   on_lookup_done(status, result):
       post(executor, the coroutine that awaits it)       // never resumed from in here

The real thing is in :src:`src/resolver.cpp`, and :doc:`design` has the reasons for it.

Examples
--------

* :src:`example/corosio/minimal.cpp` and :src:`example/asio/minimal.cpp` are the shortest program
  that resolves a name, on either event loop.
* :src:`example/resolve <example/resolve/README.md>` is a command line with all of it, on either
  event loop as well: many names at once, HTTPS records, DNS over TLS, cancellation.
