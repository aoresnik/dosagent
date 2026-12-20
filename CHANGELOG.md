# Changelog

Notable changes to DOSAGENT, in the format of
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/). Versions are the
release tags without the leading `v` (see DEVELOPMENT.md, Releases).

## [Unreleased]

## [0.1] - 2026-12-20

The first stable release. DOSAGENT talks to the Anthropic Messages API, or
to a local model through llama.cpp's `llama-server`, from MS-DOS on a 386
or better: over a packet driver, Watt-32 TCP/IP and BearSSL TLS 1.2, with
tools for running commands, reading, writing and editing files, listing
directories and reading the screen, each approved by the user. The
program is the same as in 0.1rc1.

### Changed
- The nginx configuration in README.md for a proxy that takes TLS off
  DOSAGENT's hands has now been tested.

## [0.1rc1] - 2026-12-20

### Fixed
- read_file sent a file that is one very long line (minified code, a log
  without line breaks) whole, past the output size limit. Such a line is
  now cut at the limit and marked with how many bytes were left out.
- edit_file changed the whole file's line endings to CRLF when the file
  had any, and removed a final ^Z. Now only the replaced text changes; it
  gets the line endings of the text it replaces.
- edit_file said "old_str not found" when old_str had characters that
  can't be in the file: ones outside its code page, or the U+FFFD that
  read_file shows for bytes that aren't valid UTF-8 (with `charset=utf8`).
  It now says what's wrong.
- When a reply broke off mid-stream and was retried, the new reply was
  printed below the half-printed one. DOSAGENT now says the partial reply
  above is discarded.
- A read error in the middle of a file (a bad sector, a floppy taken out)
  made read_file show the part read so far as the whole file, and
  edit_file could write that part back over the file. Both now report
  the error and leave the file alone.
- Messages about malformed JSON from the server, such as "[bad stream
  event: ...]", gave the number of bytes after the error as its offset;
  they now give its position from the start. A string cut off right after
  a backslash is now reported as unterminated instead of accepted.

## [0.1beta5] - 2026-12-20

### Security
- Since 0.1beta4, an attacker who can intercept the connection could get
  DOSAGENT to send the API key to them: a handshake broken off after the
  key exchange left a session whose certificate was never checked, and
  the retry resumed it. Only sessions that passed the certificate check
  are resumed now.

### Fixed
- On a slow PC, a server that didn't resume the TLS session after the
  certificate check could make the first request fail after two full
  handshakes. A connection left idle by a slow check is now retried like
  a kept-alive one: once, and only if it fails before any reply arrives.
- Esc or Ctrl-C pressed while the server's certificate is being checked
  (half a minute on a 386) was ignored, and the request was sent anyway.
  It now cancels the request when the check ends; the check itself can't
  be interrupted. "[checking the server's certificate...]" is now shown
  whenever the check runs, instead of only after a slow handshake.
- A tool call without arguments, such as read_screen, could be dropped as
  "[Incomplete tool call dropped: output limit reached.]" when its input
  was streamed as an empty string. A tool call that is dropped because its
  input is malformed now says so, instead of blaming the output limit.
- RANDSEED.BIN is now replaced at startup, not only on `/quit`, so a crash
  or a reboot doesn't make the next start reuse the same seed.
- A `seed_file` or `cacert` given as an absolute path (such as
  `C:\TEMP\RANDSEED.BIN`) that didn't exist was looked for in the
  directory of DOSAGENT.EXE instead, so a new seed file was never created.
- The last certificate in a CA file without a final newline was skipped.
- On CGA and MDA, the model was told the screen is 80x1 instead of 80x25.

## [0.1beta4] - 2026-11-30

### Added
- The decoded CA certificates are saved as `CACERT.TAC` next to
  `CACERT.PEM`, so only the first start decodes the bundle (most of a
  minute on a 386). The cache is rebuilt when `CACERT.PEM` changes.

### Changed
- DOSAGENT.EXE is about 250 KB smaller again (745 KB to 495 KB): the
  Watt-32 features it doesn't use (IPv6, gzip, packet tracing, multicast,
  TFTP, RARP, loopback, statistics, message translation and others) are no
  longer built in, and Watt-32 is compiled for size.
- When CACERT.PEM can't be used, DOSAGENT says why: the file can't be
  opened, or how many bytes and certificates it read and BearSSL's error
  for the first certificate it rejected (a damaged copy shows up as a size
  that doesn't match DIR).
- README.md explains why HTTPS is slow on a 386 (about 35 seconds for the
  first request) and how a proxy on the LAN can take TLS off its hands.

### Fixed
- HTTPS to api.anthropic.com failed on a real 386 with "TLS error: I/O
  error": the server gives up after 15 seconds, and checking its
  certificates takes about 27 seconds on a 386. The certificates are now
  checked after the handshake, and DOSAGENT then reconnects and resumes
  the session. Only ECDHE cipher suites are offered now.
- A read error in CACERT.PEM made DOSAGENT hang at startup.

## [0.1beta3] - 2026-11-28

### Added
- `stream=0` in DOSAGENT.CFG gets each reply whole instead of streamed.
  This sends far fewer packets, which helps on PLIP or SLIP with a local
  model, but nothing is shown until the reply is complete.
- `keep_thinking=0` in DOSAGENT.CFG drops a local model's reasoning from
  earlier prompts when a new prompt is typed, so long sessions send less
  over the network and use less memory. Claude's thinking is always kept.

### Changed
- DOSAGENT.EXE is about 200 KB smaller and needs that much less memory:
  Watt-32's IDNA support (iconv and charset tables, for host names with
  national characters) is no longer built in.

## [0.1beta2] - 2026-11-28

### Added
- `DOSAGENT --help` (also `-h` and `/?`) prints command-line usage.

### Changed
- On DOS, a command chained with `&&` or `||` is no longer run (COMMAND.COM
  would pass the operators to the first program as arguments). The model is
  told why and to run each command on its own or use a batch file. The
  run_command description now states this too, since smaller models
  overlooked it in the system prompt.
- README.md recommends Ethernet, or PLIP over a parallel cable, and notes
  that SLIP over a serial port is slow.

## [0.1beta] - 2026-11-24

### Changed
- README.MD describes what DOSAGENT is useful for, with use cases that
  have been tested.

### Fixed
- The model's instructions said the screen is 80x25 even in other text
  modes, such as 80x50, contradicting the measured size given above them.

## [0.1alpha3] - 2026-11-21

### Added
- Prompt line editing: cursor keys, Home/End, word movement, Delete,
  overwrite mode, and Up/Down history of earlier prompts.
- AGENTS.TXT: notes for the agent, read from the directory of DOSAGENT.EXE
  and from the current directory, and added to the model's instructions.

### Fixed
- Programs with their own TCP/IP stack, such as mTCP's PING and HTGET, got
  no network replies when run through the agent. DOSAGENT now releases the
  packet driver while a command runs.

## [0.1alpha2] - 2026-11-15

### Fixed
- Crash with "Exiting due to signal SIGNOFP" on a 386 or 486SX without an
  FPU. The 387 emulator is now built into DOSAGENT.EXE, so EMU387.DXE is
  not needed.

## [0.1alpha] - 2026-11-15

### Added
- First release: an agentic harness that talks to the Anthropic Messages
  API over a packet driver, Watt-32 TCP/IP and BearSSL TLS 1.2.
- Tools for running commands, reading, writing and editing files, listing
  directories and reading the text screen, each action approved by the
  user.
- Works with llama.cpp's `llama-server` over plain HTTP.
- Release archive with CWSDPMI, a CA bundle, and a WATTCP.CFG set up for
  DHCP.

[Unreleased]: https://github.com/aoresnik/dosagent/compare/v0.1...HEAD
[0.1]: https://github.com/aoresnik/dosagent/compare/v0.1rc1...v0.1
[0.1rc1]: https://github.com/aoresnik/dosagent/compare/v0.1beta5...v0.1rc1
[0.1beta5]: https://github.com/aoresnik/dosagent/compare/v0.1beta4...v0.1beta5
[0.1beta4]: https://github.com/aoresnik/dosagent/compare/v0.1beta3...v0.1beta4
[0.1beta3]: https://github.com/aoresnik/dosagent/compare/v0.1beta2...v0.1beta3
[0.1beta2]: https://github.com/aoresnik/dosagent/compare/v0.1beta...v0.1beta2
[0.1beta]: https://github.com/aoresnik/dosagent/compare/v0.1alpha3...v0.1beta
[0.1alpha3]: https://github.com/aoresnik/dosagent/compare/v0.1alpha2...v0.1alpha3
[0.1alpha2]: https://github.com/aoresnik/dosagent/compare/v0.1alpha...v0.1alpha2
[0.1alpha]: https://github.com/aoresnik/dosagent/releases/tag/v0.1alpha
