# Sinty Recovery

The recovery for Sinty OS: a small, signed, always-present image that survives a
dead main system (a broken boot, a bad update, on-disk corruption) and lets you
re-download and reinstall a fresh, signed Sinty over a cable or wifi, or repair
the current one, with no desktop.

## What it does

- Brings up the network with no NetworkManager and no compositor: a plugged
  cable comes online on its own, and wifi goes through wpa_supplicant's control
  interface. Both take their own DHCP lease.
- Reinstall: fetch a signed image from the update URL, verify it end to end with
  the recovery's embedded ROOT key, stage it and point the boot-state at it.
- Repair: roll back to last_known_good with no network.
- Two front-ends over one shared core: a text UI (the graphics-free
  fallback) and a Cairo UI (KMS-direct, reusing the shared singularity-loginui
  renderer).

## Build

```sh
git submodule update --init deps/sinty-initramfs
make build            # build/atom-recovery, build/sinty-pind and build/sinty-recovery-ui
make test
make check            # format and lint
```

Written in [Foundation](https://lang.foundation). Requires the Foundation SDK
1.0.0, Foundation Build and the OpenSSL development files; the Cairo UI also
needs the singularity-loginui library and the Cairo and Pango development
files. The boot and
deployment logic is the `bootkit` package of
[sinty-initramfs](https://github.com/singularityos-lab/sinty-initramfs), a
submodule under `deps/`; the `download` and `linux` packages come from the
Foundation registry.

## Local API

`atom-recovery --mode serve` exposes an HTTP/1.1 API over a unix socket
(`/run/atom-recovery.sock`, mode 0660), so the Cairo UI drives the same Core the
text UI uses in process.

| Method + path     | Request body     | Response (200)                                      |
|-------------------|------------------|-----------------------------------------------------|
| `GET /scan`       | --               | `[{"ssid","signal","secure"}, ...]`                 |
| `POST /connect`   | `{"ssid","psk"}` | `{"ok":true}`                                        |
| `GET /status`     | --               | deployment status (below)                           |
| `POST /reinstall` | --               | `{"started":true}`                                  |
| `POST /rollback`  | --               | `{"started":true}`                                  |
| `POST /repair`    | --               | `{"started":true}`                                  |

Errors return non-200 with `{"error":"..."}`. `signal` is dBm (more negative is
weaker); an empty `psk` means an open network. `POST /connect` blocks until
associated + DHCP. `reinstall`, `repair` and `rollback` start a job and return
at once: follow it on `GET /status`. `GET /status`:

```json
{
  "current": "...", "pending": "...", "rollback": "...", "last_known_good": "...",
  "boot_attempts": 3, "recovery": "...", "kernelcache": 0, "security_level": 0
}
```

```sh
curl --unix-socket /run/atom-recovery.sock http://localhost/status
curl --unix-socket /run/atom-recovery.sock -X POST http://localhost/connect \
  -d '{"ssid":"HomeNet","psk":"secret"}'
```

## License

GPL-3.0-only. See [LICENSE](LICENSE). Contributions are under the [CLA](CLA.md).

## Use of Generative AI

Maintainers may use generative AI tools as assistants while working on sinty-recovery. Non-trivial assisted commits disclose the tool, model, and scope of the work.

AI tools may assist with code comments, documentation, repetitive code, and issue triage. Maintainers make project decisions and review every assisted change before it is merged.

Use these trailers for non-trivial assisted commits:

```plain
Assisted-by: <tool>:<model-version>
AI-Scope: <what the tool generated and the prompt or a short prompt summary>
```

Single-line completions, renames, and formatting changes do not need trailers.

Coding agents must also follow [AGENTS.md](AGENTS.md) before changing files,
creating commits, or opening pull requests.
