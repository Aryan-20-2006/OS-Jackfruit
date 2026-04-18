# MULTI-CONTAINER RUNTIME REPORT

## Team Details

- Name 1: ARYAN BURMAN
- SRN 1: PES2UG24CS088
- Name 2: ATHARVA SINGH
- SRN 2: PES2UG24CS095

## TABLE OF CONTENTS

| Chapter No. | Title | Page No. |
| --- | --- | --- |
| 1 | INTRODUCTION | 1 |
| 2 | PROBLEM DEFINITION | 2 |
| 3 | METHODOLOGY | 3 |
| 4 | CODE | 4 |
| 5 | RESULT AND DISCUSSION | 5 |
| 6 | OUTPUTS | 7 |
| 7 | GITHUB LINK | 8 |

## 1. INTRODUCTION

This project builds a lightweight container runtime in C with a kernel memory monitor. A long-running supervisor manages containers, while a CLI sends control commands. The system demonstrates process isolation, IPC, synchronized logging, and kernel-level memory enforcement.

## 2. PROBLEM DEFINITION

The project addresses five core needs:

1. Run multiple containers under one supervisor.
2. Control lifecycle using CLI commands.
3. Capture logs safely under concurrent output.
4. Enforce memory limits using kernel monitoring.
5. Analyze Linux scheduling behavior with experiments.

## 3. METHODOLOGY

### 3.1 Architecture

1. User-space runtime/supervisor in boilerplate/engine.c.
2. Kernel monitor module in boilerplate/monitor.c.

### 3.2 IPC

1. Control plane: UNIX domain socket (/tmp/mini_runtime.sock).
2. Data plane: pipes for container stdout/stderr.

### 3.3 Isolation and Execution

1. clone with namespace flags.
2. Child setup with hostname and chroot path.
3. /proc mount in container context.
4. Safe fallback in restricted environments.

### 3.4 Logging

1. Producer threads read pipe output.
2. Bounded queue with mutex and condition variables.
3. Consumer thread writes per-container logs.

### 3.5 Memory Policy

1. Soft limit: warning event.
2. Hard limit: kernel SIGKILL enforcement.

## 4. CODE

### 4.1 Command Interface

1. ./engine supervisor <base-rootfs>
2. ./engine start <id> <container-rootfs> <command> [--soft-mib N] [--hard-mib N] [--nice N]
3. ./engine run <id> <container-rootfs> <command> [--soft-mib N] [--hard-mib N] [--nice N]
4. ./engine ps
5. ./engine logs <id>
6. ./engine stop <id>

### 4.2 Metadata Tracked

1. ID, PID, rootfs, command.
2. State and start time.
3. Soft/hard limits.
4. Exit status and stop-request flag.
5. Log file path.

### 4.3 Build and Run

```bash
cd boilerplate
make
```

Terminal 1:

```bash
cd boilerplate
sudo insmod monitor.ko
sudo ./engine supervisor ./rootfs-base
```

Terminal 2:

```bash
cd boilerplate
sudo ./engine start alpha ./rootfs-alpha ./cpu_hog --soft-mib 48 --hard-mib 80
sudo ./engine start beta ./rootfs-beta ./io_pulse --soft-mib 64 --hard-mib 96 --nice 5
sudo ./engine ps
```

## 5. RESULT AND DISCUSSION

### 5.1 Runtime and Control

1. One supervisor handled multiple containers correctly.
2. CLI commands start, ps, logs, and stop worked as expected.
3. Metadata state transitions were visible and consistent.

### 5.2 Logging

1. stdout/stderr were captured into per-container log files.
2. Concurrent logging remained synchronized.
3. Shutdown completed without producer-consumer deadlock.

### 5.3 Memory Monitoring

1. Soft-limit crossing produced kernel warning logs.
2. Hard-limit crossing triggered SIGKILL.
3. ps/metadata reflected hard-limit termination correctly.

### 5.4 Scheduler Experiments

1. CPU vs CPU (nice 0 vs nice 10): difference was present but small in short runs.
2. CPU vs IO (same nice): IO task stayed responsive while CPU task stayed compute-heavy.

### 5.5 Discussion Summary

1. Design met functional goals for supervision, logging, and enforcement.
2. Results aligned with expected Linux scheduling behavior.
3. Main limits: root requirement, periodic RSS checks, centralized supervisor scaling.

## 6. OUTPUTS

Add screenshots in this order:

1. Task 1: two containers under one supervisor.
2. Task 2: ps metadata output.
3. Task 3: logs command and log files.
4. Task 4: CLI command and supervisor IPC response.
5. Task 5: soft-limit warning in dmesg.
6. Task 6: hard-limit kill in dmesg + ps state.
7. Scheduler experiment outputs.
8. Cleanup output.

Soft-limit command:

```bash
cd boilerplate
sudo ./engine run memsoft ./rootfs-alpha ./memory_hog --soft-mib 40 --hard-mib 200
dmesg | tail -n 80
```

Hard-limit command:

```bash
cd boilerplate
sudo ./engine run memhard ./rootfs-alpha ./memory_hog --soft-mib 40 --hard-mib 64
dmesg | tail -n 120
sudo ./engine ps
```

Cleanup:

```bash
cd boilerplate
sudo ./engine stop alpha || true
sudo ./engine stop beta || true
sudo pkill -f "./engine supervisor" || true
sudo rmmod monitor || true
make clean
```

## 7. GITHUB LINK

- [ADD YOUR GITHUB REPOSITORY LINK HERE]
- Example: https://github.com/username/OS-Jackfruit
