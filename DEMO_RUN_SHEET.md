# OS-Jackfruit Demo Run Sheet (One Page)

Use this exact flow during final demo and screenshot capture.

## 1) What to run where

Ubuntu VM (official demo and grading):
- Full build and runtime tests
- Kernel module load/unload
- Supervisor + containers
- Memory limit checks via dmesg
- Final screenshots

WSL (optional support only):
- Code edits
- Quick compile smoke check only

WSL safe command:
    make -C boilerplate ci

## 2) Pre-demo setup (Ubuntu VM)

From repo root:
    cd boilerplate
    sudo apt update
    sudo apt install -y build-essential linux-headers-$(uname -r)

Preflight:
    chmod +x environment-check.sh
    sudo ./environment-check.sh

Prepare rootfs:
    mkdir -p rootfs-base
    wget -O alpine-minirootfs-3.20.3-x86_64.tar.gz https://dl-cdn.alpinelinux.org/alpine/v3.20/releases/x86_64/alpine-minirootfs-3.20.3-x86_64.tar.gz
    tar -xzf alpine-minirootfs-3.20.3-x86_64.tar.gz -C rootfs-base
    cp -a ./rootfs-base ./rootfs-alpha
    cp -a ./rootfs-base ./rootfs-beta

Copy workloads:
    cp ./cpu_hog ./rootfs-alpha/
    cp ./cpu_hog ./rootfs-beta/
    cp ./io_pulse ./rootfs-beta/
    cp ./memory_hog ./rootfs-alpha/

Build:
    make

## 3) Runtime launch sequence (Ubuntu VM)

Terminal 1 (supervisor):
    cd boilerplate
    sudo insmod monitor.ko
    ls -l /dev/container_monitor
    sudo ./engine supervisor ./rootfs-base

Terminal 2 (CLI commands):
    cd boilerplate
    sudo ./engine start alpha ./rootfs-alpha ./cpu_hog --soft-mib 48 --hard-mib 80
    sudo ./engine start beta ./rootfs-beta ./io_pulse --soft-mib 64 --hard-mib 96 --nice 5
    sudo ./engine ps
    sudo ./engine logs alpha

## 4) Scheduler experiments (Ubuntu VM)

Experiment E1: CPU vs CPU with different nice values
    sudo ./engine run e1n0 ./rootfs-alpha ./cpu_hog --nice 0
    sudo ./engine run e1n10 ./rootfs-beta ./cpu_hog --nice 10

Experiment E2: CPU vs IO
    sudo ./engine run e2cpu ./rootfs-alpha ./cpu_hog --nice 0
    sudo ./engine run e2io ./rootfs-beta ./io_pulse --nice 0

## 5) Memory monitor checks (Ubuntu VM)

Soft-limit warning case:
    sudo ./engine run memsoft ./rootfs-alpha ./memory_hog --soft-mib 40 --hard-mib 200
    dmesg | tail -n 80

Hard-limit kill case:
    sudo ./engine run memhard ./rootfs-alpha ./memory_hog --soft-mib 40 --hard-mib 64
    dmesg | tail -n 120
    sudo ./engine ps

## 6) Teardown (Ubuntu VM)

From another terminal:
    cd boilerplate
    sudo ./engine stop alpha || true
    sudo ./engine stop beta || true
    sudo pkill -f "./engine supervisor" || true
    ps aux | grep engine
    dmesg | tail -n 80
    sudo rmmod monitor

## 7) Screenshot checklist (take in this order)

1. Multi-container supervision
- Show supervisor running and at least two containers active.

2. Metadata tracking
- Show engine ps output with id, pid, state, limits, and exit/final reason fields.

3. Bounded-buffer logging
- Show logs produced through pipeline, plus evidence it is active (producer/consumer behavior or ongoing log updates).

4. CLI and IPC
- Show one CLI command and supervisor response.

5. Soft-limit warning
- Show dmesg warning when crossing soft limit.

6. Hard-limit enforcement
- Show dmesg kill event plus ps metadata reflecting hard-limit kill.

7. Scheduling experiment
- Show E1 or E2 outputs and measurable difference (time/responsiveness/completion behavior).

8. Clean teardown
- Show no zombies/stale containers after stop and supervisor shutdown.

## 8) Final README completion checklist

- Team names and SRNs filled
- Build/load/run commands reproducible
- All 8 annotated screenshots included
- Engineering analysis sections complete
- Scheduler results table with observations
- Design choices and tradeoffs written
