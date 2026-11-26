# DOSAGENT development

How to build DOSAGENT, make release archives, and test it, plus notes on
how it works. For installing and using it, see [README.md](README.md).

## Layout

```
src/main.c      REPL, config, system prompt, agent loop, approvals
src/api.c       request building, SSE stream parsing, history
src/http.c      HTTP/1.1 client (keep-alive, chunked)
src/net.c       sockets (BSD on host, Watt-32 on DOS) + BearSSL TLS
src/tlsfast.c   TLS speed-ups for a 386: trust anchor cache, deferred
                certificate chain check
src/tools.c     run_command, read_file, write_file, edit_file, list_dir,
                read_screen (DOS only)
src/json.c      small JSON DOM parser and writer
src/charset.c   CP437 <-> UTF-8
src/platform.c  DOS vs POSIX: keyboard, screen, entropy
src/session.c   session files (.SES) and transcripts (.TXT), resume
dos/watt32/     generated Watt-32 errno files (see Building)
dist/           files that only go into the release archive
tools/          version.sh: version and archive name from the git tag;
                relnotes.sh: release notes from CHANGELOG.md;
                ecbench.c: BearSSL public-key benchmark (make bench)
test/           mock API server, QEMU + FreeDOS test machine
.github/        GitHub Actions workflow that builds releases
```

## Building

BearSSL and Watt-32 are git submodules in `third_party/`, pinned to the
commits this was tested with. Clone with `git clone --recursive`, or run
`git submodule update --init` in an existing clone. CWSDPMI is not in git:
the DOS build downloads `csdpmi7b.zip` into `third_party/cwsdpmi/` on first
use and checks its SHA-256.

Host test build (Linux): `make host` produces `build/host/agent`.

DOS build: `make dos` produces `build/dos/DOSAGENT.EXE` and `CWSDPMI.EXE`.
It needs `nasm`, `curl`, `unzip` and a DJGPP cross-compiler such as
`i586-pc-msdosdjgpp-gcc` on `PATH`; set `DJGPP_PREFIX` if your toolchain
uses a different prefix. The releases are built with GCC 12.2 from
[build-djgpp](https://github.com/andrewwutw/build-djgpp) v3.4. Its prebuilt
Linux binaries need the flex runtime library (`libfl2` on Debian/Ubuntu);
the other packages listed there are only for building DJGPP itself. Only its
`bin/` directory needs to be on `PATH`: its `setenv` script also exports
`GCC_EXEC_PREFIX` and puts DJGPP's unprefixed `gcc` first on `PATH`, which
breaks the host compiler.

The Makefile compiles Watt-32 from its sources, so its `configur.sh` is not
needed. That script runs prebuilt helper programs from the Watt-32
repository. Two files Watt-32 normally generates by running a DOS program
are kept in `dos/watt32/`. They were produced by building
`util/errnos.c` with DJGPP 2.05 and running it under FreeDOS. Regenerate
them if you change the DJGPP version.

## Releases

`make dist` builds the release archive in `build/dist/`, so you can check
it before publishing. It contains `DOSAGENT.EXE`, `CWSDPMI.EXE` and
`CWSDPMI.DOC`, `README.md` as `README.MD` (with `docs/dosagent.png` as
`DOSAGENT.PNG`), `LICENSE` as `LICENSE.TXT`,
`DOSAGENT.CFG.example` as `DOSAGENT.CFG`, `dist/WATTCP.CFG`, a CA bundle as
`CACERT.PEM` (from `CACERT`, default `/etc/ssl/certs/ca-certificates.crt`)
and `NOTICES.TXT` (`dist/NOTICES.TXT` plus the Watt-32 and BearSSL license
texts). Text files get CRLF line endings.

The version comes from the git tag on HEAD (`tools/version.sh`):

| Tag on HEAD  | Version shown | Archive        |
|--------------|---------------|----------------|
| `v0.1alpha`  | 0.1alpha      | `DAGNT01A.ZIP` |
| `v0.2beta2`  | 0.2beta2      | `DAGNT02B.ZIP` |
| `v1.0rc1`    | 1.0rc1        | `DAGNT10R.ZIP` |
| `v1.0`       | 1.0           | `DAGNT10.ZIP`  |
| none         | dev-<commit>  | `DAGNT.ZIP`    |

Major and minor versions are one digit each, and only the qualifier's first
letter goes into the archive name, so it fits DOS's 8.3 limit. The
qualifier is optional; it starts with a lowercase letter and may contain
lowercase letters, digits, `.` and `-`. Tags with the same first letter
(`v0.1a`, `v0.1alpha`) give the same archive name. Other `v*` tags on HEAD
make the build fail.
`make dist TAG=v0.1alpha` builds exactly what that tag would, without
tagging.

Release notes come from `CHANGELOG.md` ([Keep a
Changelog](https://keepachangelog.com/en/1.1.0/) format). Note changes
under `## [Unreleased]` as you make them. `make dist` writes the section
for the version being built to `build/dist/RELNOTES.md` (the Unreleased
section for untagged builds). For a release build it fails if that version
has no section or the section is empty.

GitHub Actions (`.github/workflows/build.yml`) runs `make dist` on every
push and pull request and keeps the archive as a workflow artifact. Pushing
a `v*` tag also creates a GitHub release with the archive attached and
`RELNOTES.md` as its description, marked as a pre-release when the version
has a qualifier.

To release, rename `## [Unreleased]` to the new version, add an empty
`## [Unreleased]` above it, and update the links at the bottom of
`CHANGELOG.md`:

```
## [Unreleased]

## [0.1alpha3] - 2026-11-20
...
[Unreleased]: https://github.com/aoresnik/dosagent/compare/v0.1alpha3...HEAD
[0.1alpha3]: https://github.com/aoresnik/dosagent/compare/v0.1alpha2...v0.1alpha3
```

Check it with `make dist TAG=v0.1alpha3`, commit, then tag and push:

```
git tag v0.1alpha3
git push origin main v0.1alpha3
```

## Testing

`test/mock_server.py` is a scripted stand-in for the API. It speaks plain
HTTP, so set `tls=0` and point `host`/`port` at it. It checks that the
harness echoes thinking signatures and tool results correctly.

`test/qemu/` sets up a FreeDOS 1.4 machine: 486, 4 MB RAM, NE2000 on QEMU
user networking.

1. Download into `test/qemu/dl/`:
   - FD14-FloppyEdition.zip
   - pktd11.zip (Crynwr)
   - csdpmi7b.zip
   - an mTCP zip
2. Optionally put config files (`*.CFG`) in `test/qemu/`. They are copied
   to `C:\AGENT`; run `C:\AGENT\DOSAGENT -c C:\AGENT\NAME.CFG` for one
   other than `DOSAGENT.CFG`.
3. Optionally add FreeDOS packages from the
   [FreeDOS 1.4 repository](https://www.ibiblio.org/pub/micro/pc-stuff/freedos/files/repositories/1.4/):
   - Zips in `test/qemu/dl/pkg/` are installed into `C:\FREEDOS`, which is
     on `PATH`. Useful ones: `base/edit.zip`, `devel/bwbasic.zip`,
     `archiver/unzip.zip`, `base/devload.zip`, `base/find.zip` and
     `base/more.zip` (the boot floppy's own MORE comes first on `PATH`).
   - Zips in `test/qemu/dl/sample/` are copied unchanged to `C:\PKG`, as
     software for the agent to install, e.g. `base/nansi.zip` with the
     prompt "Install the NANSI driver from C:\PKG\NANSI.ZIP into
     C:\FREEDOS and load it now without rebooting" (needs UNZIP and
     DEVLOAD).
4. Run `./mkimages.sh`, then `./run.sh`. `boot.img` is only created when it
   is missing; delete it to pick up changes to its setup (such as `PATH`).

From inside the guest, the host is 10.0.2.2, so the mock server works there
too. For scripted runs, use `run.sh -headless` with `qemuctl.py`
(`screen`, `type`, `wait`).

## Design notes and limitations

**TLS**
- BearSSL, TLS 1.2 only, ECDHE cipher suites only. Session resumption
  avoids a full key exchange on reconnects.
- The certificate chain is checked after the handshake, not during it.
  api.anthropic.com closes a connection whose client takes over 15 s to
  answer, and on a 386 the chain check alone takes about 27 s (a P-384
  signature 22 s, a P-256 one 4.7 s). During the handshake only the key
  exchange signature is checked, against the server certificate's key.
  The full check (x509_minimal: chain, host name, dates, key usage) then
  runs before anything is sent; if it took long, DOSAGENT reconnects and
  resumes the checked session. A failed check is never resumed. See
  `src/tlsfast.c` and `conn_open` in `src/net.c`.
- `make bench` builds `ECBENCH.EXE` (`tools/ecbench.c`), which times
  BearSSL's public-key code. On a 386 the 32-bit (m31/i31) versions were
  fastest throughout.
- Certificate dates are checked against the DOS clock. If the check fails,
  the error shows the certificate's dates and the connection is not
  retried.
- `TZ` defaults to `UTC0` because, with `TZ` unset, DJGPP's time zone code
  reads uninitialized memory. `time()` was then decades off whenever the
  same program had just run.
- DOS has no OS random source. The generator is seeded from keystroke
  timing, the PIT and the BIOS tick counter, plus `RANDSEED.BIN`, which
  carries entropy from one run to the next. This is adequate for a
  curiosity, but don't treat it as strong.

**History**
- History is append-only and blocks are echoed back exactly as received.
  This keeps thinking-block signatures valid and makes prompt caching
  effective.
- The whole conversation is resent each turn. There is no compaction yet.

**Sessions**
- With `session_dir` set, every block `conv_append` adds is also written
  to a `.SES` file as one JSON line, `{"role":"user","block":{...}}`, with
  the block kept byte for byte. The first line holds the title, version,
  start time, model, server and system prompt; `{"model":...}` lines
  record `/model` switches. A resume replays the lines, so thinking signatures
  and tool_use ids stay valid and the prompt cache still matches.
- Each line is committed with `fsync`, since a DOS crash loses whatever is
  still buffered. A cut-off last line is skipped on load. A tool call
  without a result (the machine died while it ran) gets an error result
  saying it may or may not have run.
- The `.TXT` transcript is written in the local code page with CRLF: the
  prompts with timestamps, slash commands, the replies (and thinking, if
  shown), each tool call with the full result the model got, and the
  usage lines. Text that was streamed but then discarded (an interrupted
  reply) is not in either file.
- The title comes first in the header, as a JSON string padded with
  spaces to 200 bytes. `/title` rewrites it in place, and the session
  list reads only the start of each file, plus the directory entry's
  time and size. `auto_title` sends a separate quiet request (no tools,
  no thinking, not logged) with just the first prompt.
- A resumed session uses its saved system prompt, so `AGENTS.TXT` is read
  again only on `/clear`, as within one run.

**Running commands**
- `run_command` captures stdout and stderr through handle redirection, and
  feeds stdin from NUL. With `capture_screen`, it reads the text screen
  instead, for programs that write to video memory.
- `cd` and drive changes are handled inside the harness, so they persist
  between commands.
- The packet driver is released while a command runs and reopened after
  (Watt-32's `_eth_release()`/`_eth_init()`). Watt-32 receives every
  packet type, so otherwise a program with its own TCP/IP stack, such as
  mTCP's PING or HTGET, gets no packets. The IP address and ARP cache are
  kept; a kept-alive API connection may need a reconnect afterwards.

**Floating point**
- DOSAGENT.EXE is linked with `-lemu`, DJGPP's 387 emulator, so it runs on
  a 386 or 486SX without an FPU (otherwise it dies with SIGNOFP unless
  EMU387.DXE is present). An FPU is used when there is one. To test the
  emulator on a machine with an FPU, `SET 387=N` before running.

**Other limits**
- Tool inputs are buffered by the API rather than streamed (no
  `eager_input_streaming`). A truncated input would be invalid JSON, which
  cannot safely be echoed back in the history.
