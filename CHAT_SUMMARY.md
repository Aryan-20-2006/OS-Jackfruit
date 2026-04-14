# Chat Summary (Saved Session)

Date: 2026-04-13

## What Was Completed

1. Fixed child command execution path to run commands from the container rootfs.
2. Connected runtime log pipe -> bounded buffer -> logging thread.
3. Implemented supervisor control-plane IPC (UNIX socket) and CLI command handling for:
   - start
   - run
   - ps
   - logs
   - stop
4. Added metadata tracking improvements (state, limits, pid, log path, exit info).
5. Implemented kernel monitor TODO sections in `boilerplate/monitor.c`:
   - monitored linked list
   - locking
   - periodic RSS checks
   - soft/hard limit policy
   - register/unregister paths
   - cleanup on unload
6. Added clone-based container launch attempt with namespace flags and fallback for restricted environments.
7. Added root-only isolation path in child (`sethostname`, `chroot`, `/proc` mount) with safe unprivileged fallback.
8. Improved `ps` output to list multiple tracked containers with richer metadata.
9. Added run-client signal forwarding behavior (`SIGINT`/`SIGTERM`) to request `stop` while waiting.
10. Updated run return status behavior to return container exit status.
11. Updated top-level `README.md` to a submission-ready format aligned to the project guide.

## Commands Frequently Used During Validation

```bash
cd boilerplate
make ci
gcc -Wall -Wextra -Werror -std=c11 engine.c -o engine -pthread
./engine supervisor ./rootfs-base
./engine start alpha ./rootfs-alpha ./cpu_hog
./engine ps
./engine logs alpha
./engine stop alpha
./engine run beta ./rootfs-alpha ./cpu_hog; echo $?
```

## Notes

- Full isolation behavior requires `sudo` in a proper Ubuntu VM.
- In unprivileged environments (or where kernel features are restricted), fallback behavior is expected.

## Latest Additions

1. Replaced top-level `README.md` with a submission-ready structure.
2. Ran scheduler experiments and updated README with measured E1/E2 observations:
   - E1: cpu_hog vs cpu_hog (nice 0 vs nice 10), both completed around 10s on this environment.
   - E2: cpu_hog vs io_pulse, io_pulse finished earlier while cpu_hog ran to 10s.
