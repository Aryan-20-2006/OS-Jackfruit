# Multi-Container Runtime

## Team Information

- Name 1: ARYAN BURMAN
- SRN 1: PES2UG24CS088
- Name 2: ATHARVA SINGH
- SRN 2: PES2UG24CS095

## Project Summary

This project implements a supervised multi-container runtime in C with:

- User-space runtime and supervisor (`boilerplate/engine.c`)
- Kernel memory monitor module (`boilerplate/monitor.c`)
- Shared ioctl ABI (`boilerplate/monitor_ioctl.h`)
- Workload programs for memory and scheduler experiments

The supervisor is a long-running process that receives CLI commands over a UNIX domain socket, launches containers, tracks metadata, and routes container stdout/stderr into a bounded-buffer logging pipeline.

## Build, Load, and Run Instructions

### 1. Environment Setup

Required environment:

- Ubuntu 22.04/24.04 VM
- Secure Boot disabled
- Not WSL

Install dependencies:

```bash
sudo apt update
sudo apt install -y build-essential linux-headers-$(uname -r)
```

Optional preflight:

```bash
cd boilerplate
chmod +x environment-check.sh
sudo ./environment-check.sh
```

### 2. Prepare Root Filesystems

```bash
cd boilerplate
mkdir -p rootfs-base
wget -O alpine-minirootfs-3.20.3-x86_64.tar.gz \
	https://dl-cdn.alpinelinux.org/alpine/v3.20/releases/x86_64/alpine-minirootfs-3.20.3-x86_64.tar.gz
tar -xzf alpine-minirootfs-3.20.3-x86_64.tar.gz -C rootfs-base

cp -a ./rootfs-base ./rootfs-alpha
cp -a ./rootfs-base ./rootfs-beta
```

Copy workloads into container filesystems when needed:

```bash
cp ./cpu_hog ./rootfs-alpha/
cp ./io_pulse ./rootfs-beta/
cp ./memory_hog ./rootfs-alpha/
```

### 3. Build

Build all targets:

```bash
cd boilerplate
make
```

CI-safe compile path:

```bash
make -C boilerplate ci
```

### 4. Kernel Module Lifecycle

Load module:

```bash
cd boilerplate
sudo insmod monitor.ko
ls -l /dev/container_monitor
```

Unload module:

```bash
sudo rmmod monitor
```

### 5. Start Supervisor

```bash
cd boilerplate
sudo ./engine supervisor ./rootfs-base
```

### 6. CLI Usage

Supported commands:

```bash
./engine start <id> <container-rootfs> <command> [--soft-mib N] [--hard-mib N] [--nice N]
./engine run   <id> <container-rootfs> <command> [--soft-mib N] [--hard-mib N] [--nice N]
./engine ps
./engine logs <id>
./engine stop <id>
```

Examples:

```bash
sudo ./engine start alpha ./rootfs-alpha ./cpu_hog --soft-mib 48 --hard-mib 80
sudo ./engine start beta  ./rootfs-beta  ./io_pulse --soft-mib 64 --hard-mib 96 --nice 5

sudo ./engine ps
sudo ./engine logs alpha
sudo ./engine stop alpha

sudo ./engine run gamma ./rootfs-alpha ./cpu_hog
echo $?
```

## Implemented Features

### Runtime + Supervisor

- Long-running supervisor process with UNIX socket control-plane
- Container metadata list with synchronization
- Start/run/ps/logs/stop command handling
- Rootfs uniqueness check for running containers
- Child reaping and state updates

### Logging Pipeline

- Pipe-based stdout/stderr capture from containers
- Bounded buffer with mutex + condition variables
- Producer thread per container pipe
- Consumer logging thread writing per-container log files under `logs/`
- Graceful shutdown signaling for log consumer

### Isolation Path

- Container launch attempts `clone()` with namespace flags
- Child attempts hostname setup
- Child attempts `chroot` + `/proc` mount when running as root
- Safe fallback behavior when running without needed privileges

### Kernel Monitor

- Character device `/dev/container_monitor`
- IOCTL register/unregister for host PID tracking
- Kernel linked-list of monitored entries with lock protection
- Periodic RSS checking
- Soft-limit warning once per entry
- Hard-limit SIGKILL enforcement and stale-entry cleanup

## Demo Checklist (Screenshots)

Include annotated screenshots for:

1. Multi-container supervision
2. `ps` metadata tracking output
3. Bounded-buffer logging evidence and log files
4. CLI command and supervisor IPC response
5. Soft-limit warning (`dmesg`)
6. Hard-limit enforcement (`dmesg`) and metadata reflection
7. Scheduler experiment with observable differences
8. Clean teardown (no zombies, clean exits)

## Simple Guide For The 6 Tasks (Commands + Meaning)

Use Terminal 1 for supervisor, Terminal 2 for CLI commands.

### Before Task 1 (one-time run)

Terminal 1:

```bash
cd boilerplate
sudo insmod monitor.ko
sudo ./engine supervisor ./rootfs-base
```

What this does:
- Loads the kernel monitor module.
- Starts the long-running supervisor process.

### Task 1: Multi-container supervision

Terminal 2:

```bash
cd boilerplate
sudo ./engine start alpha ./rootfs-alpha ./cpu_hog --soft-mib 48 --hard-mib 80
sudo ./engine start beta ./rootfs-beta ./io_pulse --soft-mib 64 --hard-mib 96 --nice 5
```

What this does:
- Starts two containers under one supervisor.
- Proves multiple containers can run at the same time.

### Task 2: Metadata tracking

```bash
cd boilerplate
sudo ./engine ps
```

What this does:
- Shows container metadata like ID, PID, state, and limits.

### Task 3: Bounded-buffer logging

```bash
cd boilerplate
sudo ./engine logs alpha
sudo ./engine logs beta
```

Optional proof from files:

```bash
ls -l logs
tail -n 40 logs/alpha.log 2>/dev/null || true
tail -n 40 logs/beta.log 2>/dev/null || true
```

What this does:
- Reads logs captured by the supervisor logging pipeline.
- Confirms logs are written to per-container files.

### Task 4: CLI and IPC evidence

```bash
cd boilerplate
sudo ./engine ps
```

or

```bash
cd boilerplate
sudo ./engine stop beta
```

What this does:
- Sends a CLI command to the supervisor.
- Shows request/response behavior over the control IPC path.

### Task 5: Soft-limit warning

```bash
cd boilerplate
sudo ./engine run memsoft ./rootfs-alpha ./memory_hog --soft-mib 40 --hard-mib 200
dmesg | tail -n 80
```

What this does:
- Runs a memory-heavy workload that crosses soft limit.
- Shows soft-limit warning in kernel logs.

### Task 6: Hard-limit enforcement

```bash
cd boilerplate
sudo ./engine run memhard ./rootfs-alpha ./memory_hog --soft-mib 40 --hard-mib 64
dmesg | tail -n 120
sudo ./engine ps
```

What this does:
- Runs memory-heavy workload with low hard limit.
- Kernel kills the process after hard-limit breach.
- `ps` reflects hard-limit kill status.

## Engineering Analysis

### 1. Isolation Mechanisms

What we do:
- Use PID, UTS, and mount namespaces.
- Give each container a separate rootfs copy.
- Use `chroot` and mount `/proc` inside container.

Why it matters:
- Container gets its own process/hostname/filesystem view.
- Commands like `ps` work from inside container.
- This is container isolation, not a VM: all containers still share host kernel.

### 2. Supervisor and Process Lifecycle

What we do:
- Keep one long-running supervisor process.
- Supervisor handles start/run/stop/ps/logs.
- Reap children using `SIGCHLD`.

Why it matters:
- Prevents zombie processes.
- Keeps one source of truth for container state.
- Makes stop/kill behavior predictable.

### 3. IPC, Threads, and Synchronization

Two IPC paths are used with separate responsibilities:

- Control-plane: UNIX domain socket between CLI client and supervisor
- Data-plane: pipes for container log streams

What we do:
- Control path: CLI talks to supervisor over UNIX socket.
- Data path: container stdout/stderr goes through pipes.
- Logging uses producer-consumer with bounded buffer, mutex, and condition variables.
- Metadata and logging use separate locks.

Why it matters:
- Clear separation of command traffic and log traffic.
- Avoids races/corruption in shared data.
- Keeps memory usage bounded during heavy logging.

### 4. Memory Management and Enforcement

What we do:
- Monitor RSS from kernel module.
- Soft limit logs warning.
- Hard limit kills process.

Why it matters:
- Soft limit alerts before failure.
- Hard limit protects host from runaway memory usage.
- Kernel enforcement is stronger and more reliable than user-space polling.

### 5. Scheduling Behavior

What we test:
- CPU vs CPU with different `nice` values.
- CPU vs IO at same `nice`.

What we observe:
- Lower `nice` usually gets more CPU share under contention.
- I/O-heavy task appears more responsive because it waits for I/O and yields CPU.

Key takeaway:
- Linux scheduling behavior depends on both priority and workload type.

## Design Decisions and Tradeoffs

1. Namespace + `chroot` isolation
- Choice: use namespaces + separate rootfs + `chroot`.
- Tradeoff: simpler than `pivot_root`, but not the strongest filesystem isolation method.
- Why we chose it: easy to build, stable in demo, and enough for project requirements.

2. Long-running supervisor architecture
- Choice: one supervisor controls all containers.
- Tradeoff: one central process can be a bottleneck if scaled a lot.
- Why we chose it: makes process tracking, signals, and cleanup much simpler.

3. Split IPC model (control vs logging)
- Choice: separate IPC for commands and logs.
- Tradeoff: extra code paths to maintain.
- Why we chose it: easier debugging and cleaner design.

4. Bounded-buffer logging
- Choice: producer-consumer queue with fixed size.
- Tradeoff: log producers may wait when buffer is full.
- Why we chose it: memory use stays bounded and predictable.

5. Kernel timer-based memory checks
- Choice: periodic RSS checks in kernel module.
- Tradeoff: action happens on check interval, not instantly at every allocation.
- Why we chose it: simple approach with reliable hard-limit enforcement.

6. Scheduler experiment design
- Choice: run CPU-vs-CPU and CPU-vs-IO experiments.
- Tradeoff: results can vary based on host load.
- Why we chose it: gives clear and repeatable scheduler behavior for viva.

## Scheduler Experiment Results

### Experiment E1: CPU vs CPU (`nice 0` vs `nice 10`)

- Commands:

```bash
sudo ./engine run e1n0 ./rootfs-alpha ./cpu_hog --nice 0
sudo ./engine run e1n10 ./rootfs-beta ./cpu_hog --nice 10
```

What these commands do:
- Start two CPU-heavy containers with different priorities.
- Help compare effect of `nice` on CPU share.

Observed data:
- Both runs finished around 10 seconds.
- Difference was small on this machine.

Takeaway:
- `nice` has an effect, but it may look small in short runs or low contention.

### Experiment E2: CPU vs IO (both `nice 0`)

- Commands:

```bash
sudo ./engine run e2cpu ./rootfs-alpha ./cpu_hog --nice 0
sudo ./engine run e2io ./rootfs-beta ./io_pulse --nice 0
```

What these commands do:
- Run one CPU-heavy workload and one I/O-heavy workload together.
- Compare responsiveness and completion behavior.

Observed data:
- `cpu_hog` finished around 10s.
- `io_pulse` stayed periodic and responsive.

Takeaway:
- I/O-bound jobs yield CPU while waiting, so they often feel more responsive.

### Comparison Table

| Experiment | Workloads | Configuration | Measured Observation | Scheduling Insight |
| --- | --- | --- | --- | --- |
| E1 | CPU vs CPU | nice 0 vs nice 10 | Both completed near 10s | Priority effect is real but can appear small |
| E2 | CPU vs IO | both nice 0 | IO task stayed periodic while CPU stayed compute-heavy | Workload type strongly affects responsiveness |

## Known Constraints

- Full namespace/chroot/proc behavior requires root privileges on a supported Ubuntu VM.
- In unprivileged environments, the runtime falls back gracefully and still demonstrates control/logging architecture.

## Cleanup Commands

```bash
cd boilerplate
sudo ./engine stop alpha
sudo ./engine stop beta
sudo pkill -f "./engine supervisor" || true
sudo rmmod monitor || true
make clean
```
