Software classification
-----------------------

This software is currently considered unfinished and experimental.

It will remain so until anyone starts using it for anything but
experiments.

Reporting security issues
-------------------------

Until people actually start using this software in production and
sharing traces, there is no reason to be coy about any security
issues you might find. Just open a regular issue or merge request
in our github project.

Security concerns
-----------------

There are two usage patterns for this software: Capture and replay
(replay including here post-processing or trace inspection).

The capture library has no privileges that the captured app does not
already have during capture, so there is nothing to be gained from
securing it.

Replay (parsing the trace file in any way with this software) can,
however, introduce an untrusted input into a trusted environment if
the trace file comes from outside the trusted environment (eg a
customer or an outside bug report), and this carries with it the
risk of a security breach.

Security design
---------------

API tracing exposes a very large attack surface to tools that can be
exploited by a clever attacker by modifying a trace file by hand and
sending it to an unsuspecting victim. Instead of attempting to harden
this entire surface entrypoint by entrypoint, lavatube is
experimenting with a sandbox to reduce what can be gained by such an
attack.

Tools that support sandboxing default to level 3. The sandbox has four levels:

* Zero - sandbox disabled.
* One - ability of getting root privileges removed.
* Two - Landlock denies new TCP binds and outgoing TCP connects, with
  per-tool exceptions for outgoing destination ports. This level also denies
  file execution and creation of device nodes, FIFOs, and pathname sockets.
  It requires Landlock ABI 4 or later and build headers with TCP support.
* Three - Landlock also restricts file and directory creation, removal, and
  opening files for writes to the current working directory and its descendants.
  Truncation is confined to that same tree and requires Landlock ABI 3 or later.
  The policy allows write opens under `/dev` for device access and preserves
  access through descriptors opened before confinement. The `lava-cli log`
  and `lava-cli syslog` commands can also create, write, and truncate files
  in their private log cache directory.

The first level is entered on program startup. Replay and trace inspection
apply the requested Landlock levels before opening the trace and starting
their workers. Replay prepares its display connection, service listener, and
external journal follower first.

However, Vulkan layers are also affected by these capability changes,
so validation layers, screenshot layers, and performance tools might
all become dysfunctional.

`lava-agent`, `lava-cli`, and `lava-tui` need to create new connections while
running. At sandbox levels two and three, they retain outgoing TCP access only
to their configured destination ports. This is the replay-service port for
`lava-cli`, the configured model and optional replay-service ports for
`lava-tui`, and the model and replay-service ports for `lava-agent`. Landlock
restricts ports rather than remote addresses, so this does not limit
connections to a specific host on an allowed port.
