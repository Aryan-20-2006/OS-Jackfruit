# Multi-Container Runtime

## Team Information

- Name 1: TODO
- SRN 1: TODO
- Name 2: TODO
- SRN 2: TODO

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

## Engineering Analysis

### 1. Isolation Mechanisms

Containers rely on Linux namespace separation and rootfs remapping. PID/UTS/mount namespaces isolate process views, hostname, and mount behavior. Filesystem view isolation is established through `chroot` in the privileged path. Even with containerization, the host kernel remains shared across all containers.

### 2. Supervisor and Process Lifecycle

A persistent supervisor centralizes process management, metadata, and cleanup. It creates child processes, tracks states, handles stop requests, reaps exits, and serves CLI clients. This avoids orphaned processes and makes lifecycle transitions observable via `ps` and logs.

### 3. IPC, Threads, and Synchronization

Two IPC paths are used:

- Control-plane: UNIX domain socket between CLI client and supervisor
- Data-plane: pipes for container log streams

The bounded buffer uses mutex + condition variables to avoid races, corruption, and busy waiting. Metadata locking is separate from log buffer locking to reduce contention and keep concerns isolated.

### 4. Memory Management and Enforcement

RSS approximates resident physical memory use but does not represent all kernel overhead. Soft and hard limits encode different policies: soft gives early warning, hard enforces safety. Hard enforcement in kernel space is stronger because the kernel has authoritative scheduling and signal control.

### 5. Scheduling Behavior

Scheduler experiments compare different workload mixes (CPU-bound vs I/O-bound) and priorities (`nice`). Observations should include completion time and responsiveness changes. Lower nice values generally get more CPU share under contention, while I/O-heavy workloads may appear more responsive.

## Design Decisions and Tradeoffs

1. UNIX socket control-plane: simple request/response model; tradeoff is manual message framing.
2. Linked-list metadata storage: straightforward updates; tradeoff is linear lookup for large container counts.
3. Bounded buffer for logs: prevents unbounded memory growth; tradeoff is potential producer blocking under sustained high output.
4. Kernel timer-based RSS checks: simple periodic monitoring; tradeoff is coarse granularity between checks.

## Scheduler Experiment Results

| Experiment | Workloads | Nice/Affinity | Observed Completion | Observed Responsiveness | Notes |
| --- | --- | --- | --- | --- | --- |
| E1 | cpu_hog vs cpu_hog | nice 0 vs nice 10 | Both completed in about 10s (duration line from both logs shows 10). | Similar wall-time on this host; no strong split observed in this environment. | Captured from logs e1n0 and e1n10 and ps exit states. |
| E2 | cpu_hog vs io_pulse | both nice 0 | cpu_hog completed at duration 10s; io_pulse reached iteration 20 and exited sooner. | io_pulse remained visibly periodic while cpu_hog consumed CPU continuously. | Captured from logs e2cpu and e2io and ps exit states. |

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
