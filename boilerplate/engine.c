/*
 * engine.c - Supervised Multi-Container Runtime (User Space)
 *
 * Intentionally partial starter:
 *   - command-line shape is defined
 *   - key runtime data structures are defined
 *   - bounded-buffer skeleton is defined
 *   - supervisor / client split is outlined
 *
 * Students are expected to design:
 *   - the control-plane IPC implementation
 *   - container lifecycle and metadata synchronization
 *   - clone + namespace setup for each container
 *   - producer/consumer behavior for log buffering
 *   - signal handling and graceful shutdown
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
int child_fn(void *arg);
void *logging_thread(void *arg);
int register_with_monitor(int monitor_fd,
                          const char *container_id,
                          pid_t host_pid,
                          unsigned long soft_limit_bytes,
                          unsigned long hard_limit_bytes);
int unregister_from_monitor(int monitor_fd, const char *container_id, pid_t host_pid);

#include "monitor_ioctl.h"

#define STACK_SIZE (1024 * 1024)
#define CONTAINER_ID_LEN 32
#define CONTROL_PATH "/tmp/mini_runtime.sock"
#define LOG_DIR "logs"
#define CONTROL_MESSAGE_LEN 4096
#define CHILD_COMMAND_LEN 256
#define LOG_CHUNK_SIZE 4096
#define LOG_BUFFER_CAPACITY 16
#define MONITOR_DEVICE_PATH "/dev/container_monitor"
#define DEFAULT_SOFT_LIMIT (40UL << 20)
#define DEFAULT_HARD_LIMIT (64UL << 20)

typedef enum {
    CMD_SUPERVISOR = 0,
    CMD_START,
    CMD_RUN,
    CMD_PS,
    CMD_LOGS,
    CMD_STOP
} command_kind_t;

typedef enum {
    CONTAINER_STARTING = 0,
    CONTAINER_RUNNING,
    CONTAINER_STOPPED,
    CONTAINER_KILLED,
    CONTAINER_HARD_LIMIT_KILLED,
    CONTAINER_EXITED
} container_state_t;

typedef struct container_record {
    char id[CONTAINER_ID_LEN];
    char rootfs[PATH_MAX];
    char command[CHILD_COMMAND_LEN];
    pid_t host_pid;
    time_t started_at;
    container_state_t state;
    unsigned long soft_limit_bytes;
    unsigned long hard_limit_bytes;
    int exit_code;
    int exit_signal;
    int stop_requested;
    int producer_started;
    int producer_joined;
    pthread_t producer_thread;
    char log_path[PATH_MAX];
    struct container_record *next;
} container_record_t;

typedef struct {
    char container_id[CONTAINER_ID_LEN];
    size_t length;
    char data[LOG_CHUNK_SIZE];
} log_item_t;

typedef struct {
    log_item_t items[LOG_BUFFER_CAPACITY];
    size_t head;
    size_t tail;
    size_t count;
    int shutting_down;
    pthread_mutex_t mutex;
    pthread_cond_t not_empty;
    pthread_cond_t not_full;
} bounded_buffer_t;

typedef struct {
    command_kind_t kind;
    char container_id[CONTAINER_ID_LEN];
    char rootfs[PATH_MAX];
    char command[CHILD_COMMAND_LEN];
    unsigned long soft_limit_bytes;
    unsigned long hard_limit_bytes;
    int nice_value;
} control_request_t;

typedef struct {
    int status;
    char message[CONTROL_MESSAGE_LEN];
} control_response_t;

typedef struct {
    char id[CONTAINER_ID_LEN];
    char rootfs[PATH_MAX];
    char command[CHILD_COMMAND_LEN];
    int nice_value;
    int log_write_fd;
} child_config_t;

typedef struct {
    int server_fd;
    int monitor_fd;
    int should_stop;
    char base_rootfs[PATH_MAX];
    pthread_t logger_thread;
    bounded_buffer_t log_buffer;
    pthread_mutex_t metadata_lock;
    container_record_t *containers;
} supervisor_ctx_t;

typedef struct {
    supervisor_ctx_t *ctx;
    int read_fd;
    char container_id[CONTAINER_ID_LEN];
} producer_args_t;

static int send_control_request(const control_request_t *req);

static volatile sig_atomic_t g_terminate = 0;
static int g_server_fd = -1;
static volatile sig_atomic_t g_run_stop_requested = 0;

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage:\n"
            "  %s supervisor <base-rootfs>\n"
            "  %s start <id> <container-rootfs> <command> [--soft-mib N] [--hard-mib N] [--nice N]\n"
            "  %s run <id> <container-rootfs> <command> [--soft-mib N] [--hard-mib N] [--nice N]\n"
            "  %s ps\n"
            "  %s logs <id>\n"
            "  %s stop <id>\n",
            prog, prog, prog, prog, prog, prog);
}

static int parse_mib_flag(const char *flag,
                          const char *value,
                          unsigned long *target_bytes)
{
    char *end = NULL;
    unsigned long mib;

    errno = 0;
    mib = strtoul(value, &end, 10);
    if (errno != 0 || end == value || *end != '\0') {
        fprintf(stderr, "Invalid value for %s: %s\n", flag, value);
        return -1;
    }

    if (mib > ULONG_MAX / (1UL << 20)) {
        fprintf(stderr, "Value for %s is too large: %s\n", flag, value);
        return -1;
    }

    *target_bytes = mib * (1UL << 20);
    return 0;
}

static int parse_optional_flags(control_request_t *req,
                                int argc,
                                char *argv[],
                                int start_index)
{
    int i;

    for (i = start_index; i < argc; i += 2) {
        char *end = NULL;
        long nice_value;

        if (i + 1 >= argc) {
            fprintf(stderr, "Missing value for option: %s\n", argv[i]);
            return -1;
        }

        if (strcmp(argv[i], "--soft-mib") == 0) {
            if (parse_mib_flag("--soft-mib", argv[i + 1], &req->soft_limit_bytes) != 0)
                return -1;
            continue;
        }

        if (strcmp(argv[i], "--hard-mib") == 0) {
            if (parse_mib_flag("--hard-mib", argv[i + 1], &req->hard_limit_bytes) != 0)
                return -1;
            continue;
        }

        if (strcmp(argv[i], "--nice") == 0) {
            errno = 0;
            nice_value = strtol(argv[i + 1], &end, 10);
            if (errno != 0 || end == argv[i + 1] || *end != '\0' ||
                nice_value < -20 || nice_value > 19) {
                fprintf(stderr,
                        "Invalid value for --nice (expected -20..19): %s\n",
                        argv[i + 1]);
                return -1;
            }
            req->nice_value = (int)nice_value;
            continue;
        }

        fprintf(stderr, "Unknown option: %s\n", argv[i]);
        return -1;
    }

    if (req->soft_limit_bytes > req->hard_limit_bytes) {
        fprintf(stderr, "Invalid limits: soft limit cannot exceed hard limit\n");
        return -1;
    }

    return 0;
}

static const char *state_to_string(container_state_t state)
{
    switch (state) {
    case CONTAINER_STARTING:
        return "starting";
    case CONTAINER_RUNNING:
        return "running";
    case CONTAINER_STOPPED:
        return "stopped";
    case CONTAINER_KILLED:
        return "killed";
    case CONTAINER_HARD_LIMIT_KILLED:
        return "hard_limit_killed";
    case CONTAINER_EXITED:
        return "exited";
    default:
        return "unknown";
    }
}

static int bounded_buffer_init(bounded_buffer_t *buffer)
{
    int rc;

    memset(buffer, 0, sizeof(*buffer));

    rc = pthread_mutex_init(&buffer->mutex, NULL);
    if (rc != 0)
        return rc;

    rc = pthread_cond_init(&buffer->not_empty, NULL);
    if (rc != 0) {
        pthread_mutex_destroy(&buffer->mutex);
        return rc;
    }

    rc = pthread_cond_init(&buffer->not_full, NULL);
    if (rc != 0) {
        pthread_cond_destroy(&buffer->not_empty);
        pthread_mutex_destroy(&buffer->mutex);
        return rc;
    }

    return 0;
}

static void bounded_buffer_destroy(bounded_buffer_t *buffer)
{
    pthread_cond_destroy(&buffer->not_full);
    pthread_cond_destroy(&buffer->not_empty);
    pthread_mutex_destroy(&buffer->mutex);
}

static void bounded_buffer_begin_shutdown(bounded_buffer_t *buffer)
{
    pthread_mutex_lock(&buffer->mutex);
    buffer->shutting_down = 1;
    pthread_cond_broadcast(&buffer->not_empty);
    pthread_cond_broadcast(&buffer->not_full);
    pthread_mutex_unlock(&buffer->mutex);
}

/*
 * TODO:
 * Implement producer-side insertion into the bounded buffer.
 *
 * Requirements:
 *   - block or fail according to your chosen policy when the buffer is full
 *   - wake consumers correctly
 *   - stop cleanly if shutdown begins
 */
static int bounded_buffer_push(bounded_buffer_t *buffer, const log_item_t *item)
{
    pthread_mutex_lock(&buffer->mutex);

    while (buffer->count == LOG_BUFFER_CAPACITY && !buffer->shutting_down)
        pthread_cond_wait(&buffer->not_full, &buffer->mutex);

    if (buffer->shutting_down) {
        pthread_mutex_unlock(&buffer->mutex);
        return -1;
    }

    buffer->items[buffer->tail] = *item;
    buffer->tail = (buffer->tail + 1) % LOG_BUFFER_CAPACITY;
    buffer->count++;

    pthread_cond_signal(&buffer->not_empty);
    pthread_mutex_unlock(&buffer->mutex);

    return 0;
}

static void signal_handler(int sig)
{
    (void)sig;
    g_terminate = 1;
    if (g_server_fd >= 0)
        close(g_server_fd);
}

static void run_client_signal_handler(int sig)
{
    (void)sig;
    g_run_stop_requested = 1;
}

static ssize_t read_full(int fd, void *buf, size_t len)
{
    size_t off = 0;
    char *p = (char *)buf;

    while (off < len) {
        ssize_t n = read(fd, p + off, len - off);
        if (n == 0)
            break;
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        off += (size_t)n;
    }

    return (ssize_t)off;
}

static int write_full(int fd, const void *buf, size_t len)
{
    size_t off = 0;
    const char *p = (const char *)buf;

    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        off += (size_t)n;
    }

    return 0;
}

static container_record_t *find_container_locked(supervisor_ctx_t *ctx, const char *id)
{
    container_record_t *cur = ctx->containers;
    while (cur) {
        if (strncmp(cur->id, id, sizeof(cur->id)) == 0)
            return cur;
        cur = cur->next;
    }
    return NULL;
}

static int rootfs_in_use_locked(supervisor_ctx_t *ctx, const char *rootfs)
{
    container_record_t *cur = ctx->containers;
    while (cur) {
        if (cur->state == CONTAINER_RUNNING &&
            strncmp(cur->rootfs, rootfs, sizeof(cur->rootfs)) == 0)
            return 1;
        cur = cur->next;
    }
    return 0;
}

static void update_container_exit_locked(container_record_t *rec, int status)
{
    rec->exit_signal = 0;
    rec->exit_code = 0;

    if (WIFEXITED(status)) {
        rec->state = CONTAINER_EXITED;
        rec->exit_code = WEXITSTATUS(status);
        return;
    }

    if (WIFSIGNALED(status)) {
        rec->exit_signal = WTERMSIG(status);
        if (rec->stop_requested)
            rec->state = CONTAINER_STOPPED;
        else if (rec->exit_signal == SIGKILL)
            rec->state = CONTAINER_HARD_LIMIT_KILLED;
        else
            rec->state = CONTAINER_KILLED;
        rec->exit_code = 128 + rec->exit_signal;
    }
}

static void *producer_thread(void *arg)
{
    producer_args_t *producer = (producer_args_t *)arg;
    char buf[LOG_CHUNK_SIZE];
    ssize_t n;

    while ((n = read(producer->read_fd, buf, sizeof(buf))) > 0) {
        log_item_t item;
        memset(&item, 0, sizeof(item));
        strncpy(item.container_id, producer->container_id, sizeof(item.container_id) - 1);
        item.length = (size_t)n;
        memcpy(item.data, buf, (size_t)n);

        if (bounded_buffer_push(&producer->ctx->log_buffer, &item) != 0)
            break;
    }

    close(producer->read_fd);
    free(producer);
    return NULL;
}

static int spawn_container(supervisor_ctx_t *ctx, const control_request_t *req, pid_t *child_pid)
{
    int pipefd[2];
    pid_t pid;
    child_config_t *config;
    void *child_stack;
    container_record_t *record;
    producer_args_t *producer;
    pthread_t producer_tid;

    if (pipe(pipefd) != 0)
        return -1;

    config = (child_config_t *)calloc(1, sizeof(*config));
    if (!config) {
        close(pipefd[0]);
        close(pipefd[1]);
        errno = ENOMEM;
        return -1;
    }

    strncpy(config->id, req->container_id, sizeof(config->id) - 1);
    strncpy(config->rootfs, req->rootfs, sizeof(config->rootfs) - 1);
    strncpy(config->command, req->command, sizeof(config->command) - 1);
    config->nice_value = req->nice_value;
    config->log_write_fd = pipefd[1];

    child_stack = malloc(STACK_SIZE);
    if (!child_stack) {
        free(config);
        close(pipefd[0]);
        close(pipefd[1]);
        errno = ENOMEM;
        return -1;
    }

    pid = clone(child_fn,
                (char *)child_stack + STACK_SIZE,
                SIGCHLD | CLONE_NEWUTS | CLONE_NEWNS | CLONE_NEWPID,
                config);

    if (pid < 0 && (errno == EPERM || errno == EINVAL)) {
        pid = fork();
        if (pid == 0)
            _exit(child_fn(config));
    }

    if (pid < 0) {
        free(child_stack);
        free(config);
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    free(child_stack);
    free(config);

    close(pipefd[1]);

    record = (container_record_t *)calloc(1, sizeof(*record));
    if (!record) {
        close(pipefd[0]);
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        errno = ENOMEM;
        return -1;
    }

    strncpy(record->id, req->container_id, sizeof(record->id) - 1);
    strncpy(record->rootfs, req->rootfs, sizeof(record->rootfs) - 1);
    strncpy(record->command, req->command, sizeof(record->command) - 1);
    snprintf(record->log_path, sizeof(record->log_path), "%s/%s.log", LOG_DIR, req->container_id);
    record->host_pid = pid;
    record->started_at = time(NULL);
    record->state = CONTAINER_RUNNING;
    record->soft_limit_bytes = req->soft_limit_bytes;
    record->hard_limit_bytes = req->hard_limit_bytes;

    pthread_mutex_lock(&ctx->metadata_lock);
    record->next = ctx->containers;
    ctx->containers = record;
    pthread_mutex_unlock(&ctx->metadata_lock);

    if (ctx->monitor_fd >= 0)
        register_with_monitor(ctx->monitor_fd,
                              req->container_id,
                              pid,
                              req->soft_limit_bytes,
                              req->hard_limit_bytes);

    producer = (producer_args_t *)calloc(1, sizeof(*producer));
    if (!producer) {
        close(pipefd[0]);
        errno = ENOMEM;
        return -1;
    }

    producer->ctx = ctx;
    producer->read_fd = pipefd[0];
    strncpy(producer->container_id, req->container_id, sizeof(producer->container_id) - 1);

    if (pthread_create(&producer_tid, NULL, producer_thread, producer) != 0) {
        close(pipefd[0]);
        free(producer);
        return -1;
    }
    record->producer_started = 1;
    record->producer_joined = 0;
    record->producer_thread = producer_tid;

    *child_pid = pid;
    return 0;
}

static void reap_exited_children(supervisor_ctx_t *ctx)
{
    int status;
    pid_t pid;

    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        container_record_t *rec;

        pthread_mutex_lock(&ctx->metadata_lock);
        rec = ctx->containers;
        while (rec) {
            if (rec->host_pid == pid) {
                update_container_exit_locked(rec, status);
                break;
            }
            rec = rec->next;
        }
        pthread_mutex_unlock(&ctx->metadata_lock);

        if (rec && rec->producer_started && !rec->producer_joined) {
            pthread_join(rec->producer_thread, NULL);
            rec->producer_joined = 1;
        }

        if (rec && ctx->monitor_fd >= 0)
            unregister_from_monitor(ctx->monitor_fd, rec->id, pid);
    }
}

static void handle_control_request(supervisor_ctx_t *ctx,
                                   const control_request_t *req,
                                   control_response_t *resp)
{
    container_record_t *rec;
    pid_t pid;
    int status;

    resp->status = 1;
    snprintf(resp->message, sizeof(resp->message), "Unhandled command");

    if (req->kind == CMD_START || req->kind == CMD_RUN) {
        pthread_mutex_lock(&ctx->metadata_lock);
        rec = find_container_locked(ctx, req->container_id);
        if (rec && (rec->state == CONTAINER_RUNNING || rec->state == CONTAINER_STARTING)) {
            pthread_mutex_unlock(&ctx->metadata_lock);
            snprintf(resp->message, sizeof(resp->message), "container id already running");
            return;
        }
        if (rootfs_in_use_locked(ctx, req->rootfs)) {
            pthread_mutex_unlock(&ctx->metadata_lock);
            snprintf(resp->message, sizeof(resp->message), "rootfs already in use by running container");
            return;
        }
        pthread_mutex_unlock(&ctx->metadata_lock);

        if (spawn_container(ctx, req, &pid) != 0) {
            snprintf(resp->message, sizeof(resp->message), "spawn failed: %s", strerror(errno));
            return;
        }

        if (req->kind == CMD_START) {
            resp->status = 0;
            snprintf(resp->message, sizeof(resp->message), "started id=%s pid=%d", req->container_id, pid);
            return;
        }

        if (waitpid(pid, &status, 0) < 0) {
            snprintf(resp->message, sizeof(resp->message), "wait failed: %s", strerror(errno));
            return;
        }

        pthread_mutex_lock(&ctx->metadata_lock);
        rec = ctx->containers;
        while (rec) {
            if (rec->host_pid == pid) {
                update_container_exit_locked(rec, status);
                break;
            }
            rec = rec->next;
        }
        pthread_mutex_unlock(&ctx->metadata_lock);

        if (rec && rec->producer_started && !rec->producer_joined) {
            pthread_join(rec->producer_thread, NULL);
            rec->producer_joined = 1;
        }

        if (ctx->monitor_fd >= 0)
            unregister_from_monitor(ctx->monitor_fd, req->container_id, pid);

        resp->status = WIFEXITED(status) ? WEXITSTATUS(status) :
                      (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1);
        if (WIFEXITED(status)) {
            snprintf(resp->message, sizeof(resp->message), "run exit_code=%d", WEXITSTATUS(status));
        } else if (WIFSIGNALED(status)) {
            snprintf(resp->message,
                     sizeof(resp->message),
                     "run signaled=%d status=%d",
                     WTERMSIG(status),
                     128 + WTERMSIG(status));
        } else {
            snprintf(resp->message, sizeof(resp->message), "run finished");
        }
        return;
    }

    if (req->kind == CMD_PS) {
        size_t off = 0;

        pthread_mutex_lock(&ctx->metadata_lock);
        rec = ctx->containers;
        if (!rec) {
            snprintf(resp->message, sizeof(resp->message), "no containers tracked");
            resp->status = 0;
            pthread_mutex_unlock(&ctx->metadata_lock);
            return;
        }

        off += (size_t)snprintf(resp->message + off,
                                sizeof(resp->message) - off,
                                "id pid state soft hard exit signal log\n");

        while (rec && off < sizeof(resp->message)) {
            int wrote = snprintf(resp->message + off,
                                 sizeof(resp->message) - off,
                                 "%s %d %s %lu %lu %d %d %s\n",
                                 rec->id,
                                 rec->host_pid,
                                 state_to_string(rec->state),
                                 rec->soft_limit_bytes,
                                 rec->hard_limit_bytes,
                                 rec->exit_code,
                                 rec->exit_signal,
                                 rec->log_path);
            if (wrote < 0 || (size_t)wrote >= sizeof(resp->message) - off)
                break;
            off += (size_t)wrote;
            rec = rec->next;
        }

        resp->status = 0;
        pthread_mutex_unlock(&ctx->metadata_lock);
        return;
    }

    if (req->kind == CMD_LOGS) {
        snprintf(resp->message, sizeof(resp->message), "%s/%s.log", LOG_DIR, req->container_id);
        resp->status = 0;
        return;
    }

    if (req->kind == CMD_STOP) {
        pthread_mutex_lock(&ctx->metadata_lock);
        rec = find_container_locked(ctx, req->container_id);
        if (!rec || rec->state != CONTAINER_RUNNING) {
            pthread_mutex_unlock(&ctx->metadata_lock);
            snprintf(resp->message, sizeof(resp->message), "container not running");
            return;
        }
        rec->stop_requested = 1;
        pid = rec->host_pid;
        pthread_mutex_unlock(&ctx->metadata_lock);

        if (kill(pid, SIGTERM) != 0) {
            snprintf(resp->message, sizeof(resp->message), "stop failed: %s", strerror(errno));
            return;
        }

        resp->status = 0;
        snprintf(resp->message, sizeof(resp->message), "stop requested id=%s", req->container_id);
        return;
    }
}

static int cmd_run(int argc, char *argv[])
{
    control_request_t req;

    if (argc < 5) {
        fprintf(stderr,
                "Usage: %s run <id> <container-rootfs> <command> [--soft-mib N] [--hard-mib N] [--nice N]\n",
                argv[0]);
        return 1;
    }

    memset(&req, 0, sizeof(req));
    req.kind = CMD_RUN;

    strncpy(req.container_id, argv[2], sizeof(req.container_id) - 1);
    strncpy(req.rootfs, argv[3], sizeof(req.rootfs) - 1);
    strncpy(req.command, argv[4], sizeof(req.command) - 1);

    req.soft_limit_bytes = DEFAULT_SOFT_LIMIT;
    req.hard_limit_bytes = DEFAULT_HARD_LIMIT;

    if (parse_optional_flags(&req, argc, argv, 5) != 0)
        return 1;

    if (access(CONTROL_PATH, F_OK) == 0) {
        struct sigaction sa;
        struct sigaction old_int;
        struct sigaction old_term;
        int rc;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = run_client_signal_handler;
        sigemptyset(&sa.sa_mask);

        g_run_stop_requested = 0;
        sigaction(SIGINT, &sa, &old_int);
        sigaction(SIGTERM, &sa, &old_term);

        rc = send_control_request(&req);

        sigaction(SIGINT, &old_int, NULL);
        sigaction(SIGTERM, &old_term, NULL);
        return rc;
    }

    // Prepare child config
    child_config_t config;
    memset(&config, 0, sizeof(config));
    config.log_write_fd = -1;

    strncpy(config.id, req.container_id, sizeof(config.id) - 1);
    strncpy(config.rootfs, req.rootfs, sizeof(config.rootfs) - 1);
    strncpy(config.command, req.command, sizeof(config.command) - 1);

    // Create pipe for logging
    int pipefd[2];

    if (pipe(pipefd) == -1) {
        perror("pipe failed");
        return 1;
    }

    // Fork process
    pid_t pid = fork();

    if (pid == 0) {
        // CHILD

        close(pipefd[0]); // close read end

        // redirect stdout and stderr to pipe
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);

        close(pipefd[1]);

        child_fn(&config);
        exit(1);

    } else if (pid > 0) {
        // PARENT
        supervisor_ctx_t ctx;
        int thread_started = 0;

        close(pipefd[1]); // close write end

        memset(&ctx, 0, sizeof(ctx));
        if (bounded_buffer_init(&ctx.log_buffer) != 0) {
            perror("bounded_buffer_init failed");
            close(pipefd[0]);
            wait(NULL);
            return 1;
        }

        if (pthread_create(&ctx.logger_thread, NULL, logging_thread, &ctx) != 0) {
            perror("pthread_create failed");
            bounded_buffer_destroy(&ctx.log_buffer);
            close(pipefd[0]);
            wait(NULL);
            return 1;
        }
        thread_started = 1;

        char buffer[1024];
        ssize_t n;

        while ((n = read(pipefd[0], buffer, sizeof(buffer) - 1)) > 0) {
            log_item_t item;

            memset(&item, 0, sizeof(item));
            strncpy(item.container_id, req.container_id, sizeof(item.container_id) - 1);
            item.length = (size_t)n;
            memcpy(item.data, buffer, (size_t)n);

            if (bounded_buffer_push(&ctx.log_buffer, &item) != 0)
                break;
        }

        close(pipefd[0]);
        bounded_buffer_begin_shutdown(&ctx.log_buffer);
        if (thread_started)
            pthread_join(ctx.logger_thread, NULL);
        bounded_buffer_destroy(&ctx.log_buffer);
        wait(NULL);

    } else {
        perror("fork failed");
        return 1;
    }

    return 0;
}

/*
 * TODO:
 * Implement consumer-side removal from the bounded buffer.
 *
 * Requirements:
 *   - wait correctly while the buffer is empty
 *   - return a useful status when shutdown is in progress
 *   - avoid races with producers and shutdown
 */
int bounded_buffer_pop(bounded_buffer_t *buffer, log_item_t *item)
{
    pthread_mutex_lock(&buffer->mutex);

    while (buffer->count == 0 && !buffer->shutting_down) {
        pthread_cond_wait(&buffer->not_empty, &buffer->mutex);
    }

    if (buffer->count == 0 && buffer->shutting_down) {
        pthread_mutex_unlock(&buffer->mutex);
        return -1;
    }

    *item = buffer->items[buffer->head];
    buffer->head = (buffer->head + 1) % LOG_BUFFER_CAPACITY;
    buffer->count--;

    pthread_cond_signal(&buffer->not_full);
    pthread_mutex_unlock(&buffer->mutex);

    return 0;
}

/*
 * TODO:
 * Implement the logging consumer thread.
 *
 * Suggested responsibilities:
 *   - remove log chunks from the bounded buffer
 *   - route each chunk to the correct per-container log file
 *   - exit cleanly when shutdown begins and pending work is drained
 */
void *logging_thread(void *arg)
{
    supervisor_ctx_t *ctx = (supervisor_ctx_t *)arg;
    log_item_t item;
    char path[PATH_MAX];

    while (1) {
        FILE *fp;

        if (bounded_buffer_pop(&ctx->log_buffer, &item) != 0)
            break;

        snprintf(path, sizeof(path), "%s/%s.log", LOG_DIR, item.container_id);
        fp = fopen(path, "a");
        if (fp) {
            fwrite(item.data, 1, item.length, fp);
            fclose(fp);
        }

        printf("LOG [%s]: %.*s",
               item.container_id,
               (int)item.length,
               item.data);
    }

    return NULL;
}

/*
 * TODO:
 * Implement the clone child entrypoint.
 *
 * Required outcomes:
 *   - isolated PID / UTS / mount context
 *   - chroot or pivot_root into rootfs
 *   - working /proc inside container
 *   - stdout / stderr redirected to the supervisor logging path
 *   - configured command executed inside the container
 */
int child_fn(void *arg)
{
    child_config_t *config = (child_config_t *)arg;

    if (config->log_write_fd >= 0) {
        if (dup2(config->log_write_fd, STDOUT_FILENO) < 0)
            perror("dup2 stdout failed");
        if (dup2(config->log_write_fd, STDERR_FILENO) < 0)
            perror("dup2 stderr failed");
        close(config->log_write_fd);
    }

    if (config->nice_value != 0)
        setpriority(PRIO_PROCESS, 0, config->nice_value);

    printf("Container started: %s\n", config->id);
    if (sethostname(config->id, strnlen(config->id, sizeof(config->id))) != 0)
        perror("sethostname failed");

    if (chdir(config->rootfs) != 0) {
        perror("chdir rootfs failed");
        return 1;
    }

    if (geteuid() == 0) {
        if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) != 0)
            perror("mount propagation setup failed");

        if (chroot(".") != 0) {
            perror("chroot failed");
            return 1;
        }

        if (chdir("/") != 0) {
            perror("chdir / failed");
            return 1;
        }

        if (mkdir("/proc", 0555) != 0 && errno != EEXIST)
            perror("mkdir /proc failed");

        if (mount("proc", "/proc", "proc", 0, NULL) != 0)
            perror("mount /proc failed");
    } else {
        printf("Warning: running without root, skipping chroot and /proc mount\n");
    }

    // Execute from inside rootfs; using a shell allows command strings with args.
    execl("/bin/sh", "sh", "-c", config->command, (char *)NULL);

    perror("exec failed");
    return 1;
}

int register_with_monitor(int monitor_fd,
                          const char *container_id,
                          pid_t host_pid,
                          unsigned long soft_limit_bytes,
                          unsigned long hard_limit_bytes)
{
    struct monitor_request req;

    memset(&req, 0, sizeof(req));
    req.pid = host_pid;
    req.soft_limit_bytes = soft_limit_bytes;
    req.hard_limit_bytes = hard_limit_bytes;
    strncpy(req.container_id, container_id, sizeof(req.container_id) - 1);

    if (ioctl(monitor_fd, MONITOR_REGISTER, &req) < 0)
        return -1;

    return 0;
}

int unregister_from_monitor(int monitor_fd, const char *container_id, pid_t host_pid)
{
    struct monitor_request req;

    memset(&req, 0, sizeof(req));
    req.pid = host_pid;
    strncpy(req.container_id, container_id, sizeof(req.container_id) - 1);

    if (ioctl(monitor_fd, MONITOR_UNREGISTER, &req) < 0)
        return -1;

    return 0;
}

/*
 * TODO:
 * Implement the long-running supervisor process.
 *
 * Suggested responsibilities:
 *   - create and bind the control-plane IPC endpoint
 *   - initialize shared metadata and the bounded buffer
 *   - start the logging thread
 *   - accept control requests and update container state
 *   - reap children and respond to signals
 */
static int run_supervisor(const char *rootfs)
{
    supervisor_ctx_t ctx;
    int rc;
    struct sockaddr_un addr;
    struct sigaction sa;

    memset(&ctx, 0, sizeof(ctx));
    ctx.server_fd = -1;
    ctx.monitor_fd = -1;
    strncpy(ctx.base_rootfs, rootfs, sizeof(ctx.base_rootfs) - 1);

    rc = pthread_mutex_init(&ctx.metadata_lock, NULL);
    if (rc != 0) {
        errno = rc;
        perror("pthread_mutex_init");
        return 1;
    }

    rc = bounded_buffer_init(&ctx.log_buffer);
    if (rc != 0) {
        errno = rc;
        perror("bounded_buffer_init");
        pthread_mutex_destroy(&ctx.metadata_lock);
        return 1;
    }

    if (mkdir(LOG_DIR, 0755) != 0 && errno != EEXIST) {
        perror("mkdir logs");
        bounded_buffer_destroy(&ctx.log_buffer);
        pthread_mutex_destroy(&ctx.metadata_lock);
        return 1;
    }

    ctx.monitor_fd = open(MONITOR_DEVICE_PATH, O_RDWR);
    if (ctx.monitor_fd < 0)
        fprintf(stderr, "Warning: could not open %s (%s)\n", MONITOR_DEVICE_PATH, strerror(errno));

    ctx.server_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (ctx.server_fd < 0) {
        perror("socket");
        if (ctx.monitor_fd >= 0)
            close(ctx.monitor_fd);
        bounded_buffer_destroy(&ctx.log_buffer);
        pthread_mutex_destroy(&ctx.metadata_lock);
        return 1;
    }

    unlink(CONTROL_PATH);
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, CONTROL_PATH, sizeof(addr.sun_path) - 1);

    if (bind(ctx.server_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("bind");
        close(ctx.server_fd);
        if (ctx.monitor_fd >= 0)
            close(ctx.monitor_fd);
        bounded_buffer_destroy(&ctx.log_buffer);
        pthread_mutex_destroy(&ctx.metadata_lock);
        return 1;
    }

    if (listen(ctx.server_fd, 16) != 0) {
        perror("listen");
        close(ctx.server_fd);
        unlink(CONTROL_PATH);
        if (ctx.monitor_fd >= 0)
            close(ctx.monitor_fd);
        bounded_buffer_destroy(&ctx.log_buffer);
        pthread_mutex_destroy(&ctx.metadata_lock);
        return 1;
    }

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (pthread_create(&ctx.logger_thread, NULL, logging_thread, &ctx) != 0) {
        perror("pthread_create logger");
        close(ctx.server_fd);
        unlink(CONTROL_PATH);
        if (ctx.monitor_fd >= 0)
            close(ctx.monitor_fd);
        bounded_buffer_destroy(&ctx.log_buffer);
        pthread_mutex_destroy(&ctx.metadata_lock);
        return 1;
    }

    g_server_fd = ctx.server_fd;
    printf("Supervisor started with rootfs: %s\n", rootfs);

    while (!g_terminate) {
        int client_fd;
        control_request_t req;
        control_response_t resp;

        reap_exited_children(&ctx);

        client_fd = accept(ctx.server_fd, NULL, NULL);
        if (client_fd < 0) {
            if (errno == EINTR)
                continue;
            if (g_terminate)
                break;
            perror("accept");
            break;
        }

        memset(&req, 0, sizeof(req));
        memset(&resp, 0, sizeof(resp));

        if (read_full(client_fd, &req, sizeof(req)) == (ssize_t)sizeof(req)) {
            handle_control_request(&ctx, &req, &resp);
            if (write_full(client_fd, &resp, sizeof(resp)) != 0)
                perror("write response");
        }
        close(client_fd);
    }

    pthread_mutex_lock(&ctx.metadata_lock);
    {
        container_record_t *cur = ctx.containers;
        while (cur) {
            if (cur->state == CONTAINER_RUNNING) {
                cur->stop_requested = 1;
                kill(cur->host_pid, SIGTERM);
            }
            cur = cur->next;
        }
    }
    pthread_mutex_unlock(&ctx.metadata_lock);

    while (waitpid(-1, NULL, WNOHANG) > 0)
        ;

    pthread_mutex_lock(&ctx.metadata_lock);
    {
        container_record_t *cur = ctx.containers;
        while (cur) {
            container_record_t *next = cur->next;
            if (ctx.monitor_fd >= 0)
                unregister_from_monitor(ctx.monitor_fd, cur->id, cur->host_pid);
            if (cur->producer_started && !cur->producer_joined)
                pthread_join(cur->producer_thread, NULL);
            free(cur);
            cur = next;
        }
        ctx.containers = NULL;
    }
    pthread_mutex_unlock(&ctx.metadata_lock);

    bounded_buffer_begin_shutdown(&ctx.log_buffer);
    pthread_join(ctx.logger_thread, NULL);
    bounded_buffer_destroy(&ctx.log_buffer);
    pthread_mutex_destroy(&ctx.metadata_lock);

    if (ctx.monitor_fd >= 0)
        close(ctx.monitor_fd);
    if (ctx.server_fd >= 0)
        close(ctx.server_fd);
    unlink(CONTROL_PATH);

    return 0;
}

/*
 * TODO:
 * Implement the client-side control request path.
 *
 * The CLI commands should use a second IPC mechanism distinct from the
 * logging pipe. A UNIX domain socket is the most direct option, but a
 * FIFO or shared memory design is also acceptable if justified.
 */
static int send_control_request(const control_request_t *req)
{
    int fd;
    struct sockaddr_un addr;
    control_response_t resp;
    struct pollfd pfd;
    int stop_sent = 0;

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return 1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, CONTROL_PATH, sizeof(addr.sun_path) - 1);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        perror("connect supervisor");
        close(fd);
        return 1;
    }

    if (write_full(fd, req, sizeof(*req)) != 0) {
        perror("write request");
        close(fd);
        return 1;
    }

    if (req->kind == CMD_RUN) {
        while (1) {
            pfd.fd = fd;
            pfd.events = POLLIN;

            if (poll(&pfd, 1, 200) < 0) {
                if (errno == EINTR)
                    continue;
                perror("poll response");
                close(fd);
                return 1;
            }

            if (g_run_stop_requested && !stop_sent) {
                control_request_t stop_req;
                memset(&stop_req, 0, sizeof(stop_req));
                stop_req.kind = CMD_STOP;
                strncpy(stop_req.container_id, req->container_id, sizeof(stop_req.container_id) - 1);
                (void)send_control_request(&stop_req);
                stop_sent = 1;
            }

            if (pfd.revents & POLLIN)
                break;
        }
    }

    memset(&resp, 0, sizeof(resp));
    if (read_full(fd, &resp, sizeof(resp)) != (ssize_t)sizeof(resp)) {
        perror("read response");
        close(fd);
        return 1;
    }

    close(fd);

    if (req->kind == CMD_LOGS && resp.status == 0) {
        FILE *fp = fopen(resp.message, "r");
        if (!fp) {
            perror("open logs");
            return 1;
        }
        while (fgets(resp.message, sizeof(resp.message), fp) != NULL)
            fputs(resp.message, stdout);
        fclose(fp);
        return 0;
    }

    if (resp.message[0] != '\0')
        printf("%s\n", resp.message);

    if (req->kind == CMD_RUN)
        return resp.status;

    return resp.status != 0;
}

static int cmd_start(int argc, char *argv[])
{
    control_request_t req;

    if (argc < 5) {
        fprintf(stderr,
                "Usage: %s start <id> <container-rootfs> <command> [--soft-mib N] [--hard-mib N] [--nice N]\n",
                argv[0]);
        return 1;
    }

    memset(&req, 0, sizeof(req));
    req.kind = CMD_START;
    strncpy(req.container_id, argv[2], sizeof(req.container_id) - 1);
    strncpy(req.rootfs, argv[3], sizeof(req.rootfs) - 1);
    strncpy(req.command, argv[4], sizeof(req.command) - 1);
    req.soft_limit_bytes = DEFAULT_SOFT_LIMIT;
    req.hard_limit_bytes = DEFAULT_HARD_LIMIT;

    if (parse_optional_flags(&req, argc, argv, 5) != 0)
        return 1;

    return send_control_request(&req);
}



static int cmd_ps(void)
{
    control_request_t req;

    memset(&req, 0, sizeof(req));
    req.kind = CMD_PS;

    return send_control_request(&req);
}

static int cmd_logs(int argc, char *argv[])
{
    control_request_t req;

    if (argc < 3) {
        fprintf(stderr, "Usage: %s logs <id>\n", argv[0]);
        return 1;
    }

    memset(&req, 0, sizeof(req));
    req.kind = CMD_LOGS;
    strncpy(req.container_id, argv[2], sizeof(req.container_id) - 1);

    return send_control_request(&req);
}

static int cmd_stop(int argc, char *argv[])
{
    control_request_t req;

    if (argc < 3) {
        fprintf(stderr, "Usage: %s stop <id>\n", argv[0]);
        return 1;
    }

    memset(&req, 0, sizeof(req));
    req.kind = CMD_STOP;
    strncpy(req.container_id, argv[2], sizeof(req.container_id) - 1);

    return send_control_request(&req);
}




int main(int argc, char *argv[])
{
    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }

    if (strcmp(argv[1], "supervisor") == 0) {
        if (argc < 3) {
            fprintf(stderr, "Usage: %s supervisor <base-rootfs>\n", argv[0]);
            return 1;
        }
        return run_supervisor(argv[2]);
    }

    if (strcmp(argv[1], "start") == 0)
        return cmd_start(argc, argv);

    if (strcmp(argv[1], "run") == 0)
        return cmd_run(argc, argv);

    if (strcmp(argv[1], "ps") == 0)
        return cmd_ps();

    if (strcmp(argv[1], "logs") == 0)
        return cmd_logs(argc, argv);

    if (strcmp(argv[1], "stop") == 0)
        return cmd_stop(argc, argv);

    usage(argv[0]);
    return 1;
}
