# Experimental Blood Implementations

Pinned Blood toolchain: see [`spec/asn1c/BLOOD_VERSION`](../spec/asn1c/BLOOD_VERSION).

## JPIP server

A JPIP server in Blood with the behaviour of the C++ `esajpip`: the same
`server.ini`, the protocol of [`CHANNELS.md`](../CHANNELS.md) and the profile of
[`JPIP_PROFILE.md`](../JPIP_PROFILE.md). It uses only `std` and the packages here.

| Package | Contents |
| --- | --- |
| [`j2k_wire/`](j2k_wire) | Codecs of the JP2, JPX and codestream fields, generated from [`spec/`](../spec). Do not edit. |
| [`jpip/`](jpip) | One JPIP session: request fields, image index, window, cache model and JPP messages. It knows no sockets or threads. |
| [`esajpip/`](esajpip) | The server: configuration, HTTP/1.1, log and threads. |

`esajpip.main` runs these threads, which share no state and send each other
messages:

- The control thread owns the listener and the tables of connections and channels.
- One I/O thread per processor owns the sockets of its connections and generates their responses.
- Eight open threads index the images of new channels, the oldest request first.
- The log thread writes the log.

A channel's session is a `linear` value. It moves to the thread that uses it and
back, and an I/O thread frees it. Source files are mapped only while an image
is opened or a response is generated.

Besides its session, a response in progress holds the chunk being sent, of at
most `jpip.chunk_size` bytes and its HTTP framing. With gzip it also holds up to
32 KiB of earlier input with the last chunk's, 192 KiB of match tables, and
compressed bytes for the next chunks. All of this is freed when the response
ends. Between responses a channel keeps only its image index, its cache model
and the state of its window. The index has the place of every 64th packet that
was needed, and reads the PLT entries after it again.

It differs from the C++ server in this:

- A named pipe with an image name is `404` at once instead of `503` after a timeout.
- HTTP heads and the `model` field are parsed more strictly.
- A client that resets its connection gives up its waiting request at once.
- The first request line of a connection has a `431` only if its `HTTP/1.1` ends within the 2 KiB limit.
- A request line over the limit ends the channel it names only if its target ends within the limit.
- `Bad request` log lines have the target only with `logging.requests`, as it may name a channel.
- A failed start is also reported on the standard error output.
- GLib escapes in `server.ini` values are not interpreted, and some log texts are different.

The server reads `server.ini` from its working directory.

## File tools

`hv_transcode` and `hv_merge` in Blood, with the command lines, the messages and
the output bytes of the C programs in [`transcode/`](../transcode/README.md) and
[`merge/`](../merge/README.md).

| Package | Contents |
| --- | --- |
| [`j2k/`](j2k) | JP2 and codestream reading and rules, precinct and code-block geometry, and box and marker writing, on the codecs of `j2k_wire/`. |
| [`transcode/`](transcode) | The transcoder, and output files that appear when they are complete. |
| [`hv_transcode/`](hv_transcode) | The `hv_transcode` program. |
| [`merge/`](merge) | The `hv_merge` program. |

They differ from the C programs in this:

- Arguments, and the words of argument files, must be UTF-8.
- Errors are written whole. The C programs cut them at 511 bytes (`hv_transcode`) or 4,095 bytes (`hv_merge`).
- `hv_merge` names the output file when it cannot write to it.
- `hv_merge` holds the header and XML boxes of one input, and all the links, in memory before it writes them.
- The temporary file stays if an input of `hv_merge` is truncated during the merge, which ends the program.

## Build and test

Run these here:

```sh
blood check
blood lint
blood test --release
blood build --release --lto full esajpip -o /path/to/esajpip
blood build --release --lto full hv_transcode -o /path/to/hv_transcode
blood build --release --lto full merge -o /path/to/hv_merge
```

The command tests of the C programs also run on these. They delete `WORK_DIR` first:

```sh
sh ../tests/transcode/cli_test.sh /path/to/hv_transcode ../tests/transcode/fixtures WORK_DIR
sh ../tests/merge/cli_test.sh /path/to/hv_merge /path/to/hv_transcode \
    ../tests/merge/fixtures ../tests/transcode/fixtures WORK_DIR
```

After a change in `spec/`, or to the Blood emitter in `spec/asn1c`, regenerate
`j2k_wire/`:

```sh
./generate.sh          # writes j2k_wire/
./generate.sh --check  # fails if j2k_wire/ is out of date
```

## Upgrading Blood

1. **Upgrade and rewrite:** Install/check the new Blood release, read its `UPGRADE.md` and `api-diff.txt` (under `~/.blood/toolchains/v<X.Y.Z>/share/migrations/`), update [`spec/asn1c/BLOOD_VERSION`](../spec/asn1c/BLOOD_VERSION), and run `blood rewrite --to <X.Y.Z> --from <old>` and all built-in rewrite passes across `spec/asn1c` and `experimental/` (including the `asn1c` Blood emitter and regenerated files).
2. **Idiomatic cleanup:** Sweep the codebase for newer idioms, standard-library helpers, and stricter lint rules; verify (`check`, `lint`, `test`) and commit.
3. **Adopt helpful features:** Audit new and existing language and standard-library features that improve correctness, security, or performance; adopt the worthwhile ones, verify, and commit.
4. **Adversarial review and fix:** Run an independent review over the upgrade and follow-up commits, fix findings, verify (including sanitizers), and commit.
5. **Re-check LTO:** Re-benchmark `--release`, `--release --lto thin`, and `--release --lto full` on macOS and Linux to see if LTO regressions have been fixed and update build commands if so.
