# Cairo recovery UI

The graphical recovery front-end: a KMS-direct wifi picker (scan, pick, on-screen
keyboard for the password), a progress view for download and verify, the
Reinstall / Repair / Unlock menu, debug bridge pairing and the data partition
repair. It renders with Cairo through the shared `singularity-loginui` renderer
(the same one the greeter and the boot splash use), with no compositor.

It drives the same recovery Core as the text UI, over the agent's local API.

The screens, the flows and the API client are Foundation code under `src/`.
`native/recovery.c` holds only what needs C: the DRM dumb-buffer setup, evdev
reads, the Cairo and loginui calls, and a buffer for the PIN and the wifi
password that is zeroed when cleared.

```sh
foundation build . -o sinty-recovery-ui
foundation test .
RECOVERY_MOCK=1 RECOVERY_PNG=out ./sinty-recovery-ui   # every screen as a PNG
```

`RECOVERY_MOCK=1` replaces the agent with a built-in mock;
`RECOVERY_MOCK_UNLOCK_ARMED`, `RECOVERY_MOCK_SDB_PENDING`, `RECOVERY_MOCK_DATA`
(`accounting`, `needs-user`, `nopin`, `unrepairable`) and `RECOVERY_MOCK_REASON`
shape what it answers. `vm-test.sh` runs the UI against vkms in a throwaway VM.
