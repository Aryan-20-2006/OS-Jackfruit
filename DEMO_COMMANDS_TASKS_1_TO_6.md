# OS-Jackfruit Commands Reference (Tasks 1-6)

This file lists the exact commands to run for the first 6 demo tasks shown in your screenshot.

Run on Ubuntu VM (not WSL) for full demo.

## One-time setup (before tasks)

Terminal:

```bash
cd boilerplate
sudo apt update
sudo apt install -y build-essential linux-headers-$(uname -r)
make

# If rootfs folders are not already present:
mkdir -p rootfs-base
wget -O alpine-minirootfs-3.20.3-x86_64.tar.gz https://dl-cdn.alpinelinux.org/alpine/v3.20/releases/x86_64/alpine-minirootfs-3.20.3-x86_64.tar.gz
tar -xzf alpine-minirootfs-3.20.3-x86_64.tar.gz -C rootfs-base
cp -a ./rootfs-base ./rootfs-alpha
cp -a ./rootfs-base ./rootfs-beta

# Copy workloads into container rootfs paths:
cp ./cpu_hog ./rootfs-alpha/
cp ./io_pulse ./rootfs-beta/
cp ./memory_hog ./rootfs-alpha/
```

Start supervisor and module in Terminal 1:

```bash
cd boilerplate
sudo insmod monitor.ko
ls -l /dev/container_monitor
sudo ./engine supervisor ./rootfs-base
```

Use Terminal 2 for CLI commands below.

## Task 1: Multi-container supervision

```bash
cd boilerplate
sudo ./engine start alpha ./rootfs-alpha ./cpu_hog --soft-mib 48 --hard-mib 80
sudo ./engine start beta ./rootfs-beta ./io_pulse --soft-mib 64 --hard-mib 96 --nice 5
```

Screenshot should show both containers running while one supervisor is alive.

## Task 2: Metadata tracking

```bash
cd boilerplate
sudo ./engine ps
```

Screenshot should show container metadata (id, pid, state, limits, etc.).

## Task 3: Bounded-buffer logging

```bash
cd boilerplate
sudo ./engine logs alpha
sudo ./engine logs beta

# Optional direct file view of logs written by logger consumer:
ls -l logs
tail -n 40 logs/alpha.log 2>/dev/null || true
tail -n 40 logs/beta.log 2>/dev/null || true
```

Screenshot should include log output showing pipeline activity.

## Task 4: CLI and IPC evidence

Run any CLI command and capture supervisor response, for example:

```bash
cd boilerplate
sudo ./engine ps
```

or

```bash
cd boilerplate
sudo ./engine stop beta
```

Screenshot should show command issued in CLI terminal and response from supervisor flow.

## Task 5: Soft-limit warning

```bash
cd boilerplate
sudo ./engine run memsoft ./rootfs-alpha ./memory_hog --soft-mib 40 --hard-mib 200
dmesg | tail -n 80
```

Screenshot should show soft-limit warning entry in `dmesg` (or equivalent log output).

## Task 6: Hard-limit enforcement

```bash
cd boilerplate
sudo ./engine run memhard ./rootfs-alpha ./memory_hog --soft-mib 40 --hard-mib 64
dmesg | tail -n 120
sudo ./engine ps
```

Screenshot should show hard-limit kill in `dmesg` and matching state/reason in `engine ps`.

## Quick cleanup after capture

Run from another terminal:

```bash
cd boilerplate
sudo ./engine stop alpha || true
sudo ./engine stop beta || true
sudo pkill -f "./engine supervisor" || true
sudo rmmod monitor || true
```