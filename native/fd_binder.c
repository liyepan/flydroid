/* Userspace binder broker and client. Original flydroid code.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Guest processes never touch the host /dev/binder. The runtime turns
 * /dev/binder opens into a socket to this broker, and translates the
 * Linux binder ioctl ABI into broker messages.
 */
#define _GNU_SOURCE
#include "fd_binder.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <unistd.h>

#define MAGIC 0x31424446u /* FDB1 */

enum {
    OP_HELLO = 1,
    OP_SET_CTX = 2,
    OP_TXN = 3,
    OP_REPLY = 4,
    OP_ACQUIRE = 5,
    OP_RELEASE = 6,
    OP_WAIT = 7,
    OP_OK = 100,
    OP_ERR = 101,
    OP_REPLY_DATA = 102,
    OP_INCOMING = 103,
    OP_IDLE = 104
};

#define TF_ONE_WAY 0x01u

#define BINDER_TYPE_BINDER        0x73622a85u
#define BINDER_TYPE_WEAK_BINDER   0x77622a85u
#define BINDER_TYPE_HANDLE        0x73682a85u
#define BINDER_TYPE_WEAK_HANDLE   0x77682a85u
#define BINDER_TYPE_FD            0x66642a85u

#define IOC_DIRSHIFT 30
#define IOC_SIZESHIFT 16
#define IOC_TYPESHIFT 8
#define IOC_W 1u
#define IOC_R 2u
#define IOC(dir, type, nr, size) (((dir) << IOC_DIRSHIFT) | ((size) << IOC_SIZESHIFT) | ((type) << IOC_TYPESHIFT) | (nr))

struct binder_write_read {
    uint64_t write_size;
    uint64_t write_consumed;
    uint64_t write_buffer;
    uint64_t read_size;
    uint64_t read_consumed;
    uint64_t read_buffer;
};

struct binder_version {
    int32_t protocol_version;
};

struct binder_transaction_data {
    union {
        uint32_t handle;
        uint64_t ptr;
    } target;
    uint64_t cookie;
    uint32_t code;
    uint32_t flags;
    int32_t sender_pid;
    uint32_t sender_euid;
    uint64_t data_size;
    uint64_t offsets_size;
    union {
        struct {
            uint64_t buffer;
            uint64_t offsets;
        } ptr;
        uint8_t buf[8];
    } data;
};

struct flat_binder_object {
    uint32_t type;
    uint32_t flags;
    union {
        uint64_t binder;
        uint32_t handle;
    };
    uint64_t cookie;
};

#define BINDER_WRITE_READ IOC(IOC_W | IOC_R, 'b', 1, sizeof(struct binder_write_read))
#define BINDER_SET_MAX_THREADS IOC(IOC_W, 'b', 5, 4)
#define BINDER_SET_CONTEXT_MGR IOC(IOC_W, 'b', 7, 4)
#define BINDER_THREAD_EXIT IOC(IOC_W, 'b', 8, 4)
#define BINDER_VERSION IOC(IOC_W | IOC_R, 'b', 9, sizeof(struct binder_version))
#define BINDER_SET_CONTEXT_MGR_EXT IOC(IOC_W, 'b', 13, sizeof(struct flat_binder_object))

#define BC_TRANSACTION IOC(IOC_W, 'c', 0, sizeof(struct binder_transaction_data))
#define BC_REPLY IOC(IOC_W, 'c', 1, sizeof(struct binder_transaction_data))
#define BC_FREE_BUFFER IOC(IOC_W, 'c', 3, 8)
#define BC_INCREFS IOC(IOC_W, 'c', 4, 4)
#define BC_ACQUIRE IOC(IOC_W, 'c', 5, 4)
#define BC_RELEASE IOC(IOC_W, 'c', 6, 4)
#define BC_DECREFS IOC(IOC_W, 'c', 7, 4)
#define BC_INCREFS_DONE IOC(IOC_W, 'c', 8, 16)
#define BC_ACQUIRE_DONE IOC(IOC_W, 'c', 9, 16)
#define BC_REGISTER_LOOPER IOC(0, 'c', 11, 0)
#define BC_ENTER_LOOPER IOC(0, 'c', 12, 0)
#define BC_EXIT_LOOPER IOC(0, 'c', 13, 0)
#define BC_REQUEST_DEATH_NOTIFICATION IOC(IOC_W, 'c', 14, 16)
#define BC_CLEAR_DEATH_NOTIFICATION IOC(IOC_W, 'c', 15, 16)
#define BC_DEAD_BINDER_DONE IOC(IOC_W, 'c', 16, 8)
#define BC_TRANSACTION_SG IOC(IOC_W, 'c', 17, sizeof(struct binder_transaction_data) + 8)
#define BC_REPLY_SG IOC(IOC_W, 'c', 18, sizeof(struct binder_transaction_data) + 8)

#define BR_ERROR IOC(IOC_R, 'r', 0, 4)
#define BR_OK IOC(0, 'r', 1, 0)
#define BR_TRANSACTION IOC(IOC_R, 'r', 2, sizeof(struct binder_transaction_data))
#define BR_REPLY IOC(IOC_R, 'r', 3, sizeof(struct binder_transaction_data))
#define BR_DEAD_REPLY IOC(0, 'r', 5, 0)
#define BR_TRANSACTION_COMPLETE IOC(0, 'r', 6, 0)
#define BR_INCREFS IOC(IOC_R, 'r', 7, 16)
#define BR_ACQUIRE IOC(IOC_R, 'r', 8, 16)
#define BR_RELEASE IOC(IOC_R, 'r', 9, 16)
#define BR_DECREFS IOC(IOC_R, 'r', 10, 16)
#define BR_NOOP IOC(0, 'r', 12, 0)
#define BR_SPAWN_LOOPER IOC(0, 'r', 13, 0)
#define BR_FAILED_REPLY IOC(0, 'r', 17, 0)

struct msg_hdr {
    uint32_t magic;
    uint32_t op;
    uint32_t seq;
    uint32_t len;
};

static int write_full(int fd, const void *buf, size_t n) {
    const uint8_t *p = buf;
    while (n) {
        ssize_t w = write(fd, p, n);
        if (w < 0) { if (errno == EINTR) continue; return -1; }
        if (w == 0) return -1;
        p += w; n -= (size_t)w;
    }
    return 0;
}

static int read_full(int fd, void *buf, size_t n) {
    uint8_t *p = buf;
    while (n) {
        ssize_t r = read(fd, p, n);
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) return -1;
        p += r; n -= (size_t)r;
    }
    return 0;
}

static int send_msg(int fd, uint32_t op, uint32_t seq, const void *payload, uint32_t len) {
    struct msg_hdr h = { MAGIC, op, seq, len };
    if (write_full(fd, &h, sizeof(h))) return -1;
    if (len && write_full(fd, payload, len)) return -1;
    return 0;
}

static int recv_msg(int fd, struct msg_hdr *h, uint8_t **payload) {
    if (read_full(fd, h, sizeof(*h)) || h->magic != MAGIC || h->len > 16u * 1024u * 1024u) return -1;
    *payload = NULL;
    if (h->len) {
        *payload = malloc(h->len);
        if (!*payload || read_full(fd, *payload, h->len)) { free(*payload); return -1; }
    }
    return 0;
}

/* ---------------- broker ---------------- */

typedef struct node {
    uint32_t id;
    int owner; /* client index */
    uint64_t ptr;
    uint64_t cookie;
    int refs;
    struct node *next;
} node_t;

typedef struct client {
    int fd;
    int alive;
    int domain;
    uint32_t next_handle;
    node_t **handles; /* index = handle, [0] context manager */
    int handle_cap;
    /* queued incoming transactions, raw payload already translated for this client */
    uint8_t **inq;
    uint32_t *inq_len;
    int in_n, in_cap;
    int waiting; /* fd wants work */
    pthread_mutex_t mu;
} client_t;

static client_t *g_clients;
static int g_nclients;
static int g_capclients;
static node_t *g_nodes;
static uint32_t g_next_node = 1;
static int g_ctx[3] = {-1, -1, -1}; /* client index per domain */
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static int domain_of(const char *path) {
    if (strstr(path, "hwbinder")) return 1;
    if (strstr(path, "vndbinder")) return 2;
    return 0;
}

static node_t *find_node(int owner, uint64_t ptr) {
    for (node_t *n = g_nodes; n; n = n->next) {
        if (n->owner == owner && n->ptr == ptr) return n;
    }
    return NULL;
}

static node_t *node_by_id(uint32_t id) {
    for (node_t *n = g_nodes; n; n = n->next) if (n->id == id) return n;
    return NULL;
}

static uint32_t handle_for(client_t *c, node_t *n) {
    if (!c->handles) {
        c->handle_cap = 16;
        c->handles = calloc((size_t)c->handle_cap, sizeof(node_t *));
        c->next_handle = 1;
    }
    for (int i = 1; i < c->handle_cap; i++) {
        if (c->handles[i] == n) return (uint32_t)i;
    }
    if ((int)c->next_handle >= c->handle_cap) {
        int nc = c->handle_cap * 2;
        node_t **nh = realloc(c->handles, (size_t)nc * sizeof(node_t *));
        if (!nh) return 0;
        memset(nh + c->handle_cap, 0, (size_t)(nc - c->handle_cap) * sizeof(node_t *));
        c->handles = nh;
        c->handle_cap = nc;
    }
    uint32_t h = c->next_handle++;
    c->handles[h] = n;
    n->refs++;
    return h;
}

static void queue_in(client_t *c, uint8_t *payload, uint32_t len) {
    if (c->in_n == c->in_cap) {
        int nc = c->in_cap ? c->in_cap * 2 : 4;
        c->inq = realloc(c->inq, (size_t)nc * sizeof(uint8_t *));
        c->inq_len = realloc(c->inq_len, (size_t)nc * sizeof(uint32_t));
        c->in_cap = nc;
    }
    c->inq[c->in_n] = payload;
    c->inq_len[c->in_n] = len;
    c->in_n++;
}

static int translate_parcel(client_t *from, client_t *to, uint8_t *data, uint32_t data_size,
                            const uint8_t *offsets, uint32_t offsets_size) {
    if (offsets_size % 8) return -1;
    uint32_t n = offsets_size / 8;
    for (uint32_t i = 0; i < n; i++) {
        uint64_t off;
        memcpy(&off, offsets + i * 8, 8);
        if (off + sizeof(struct flat_binder_object) > data_size) return -1;
        struct flat_binder_object obj;
        memcpy(&obj, data + off, sizeof(obj));
        if (obj.type == BINDER_TYPE_BINDER || obj.type == BINDER_TYPE_WEAK_BINDER) {
            node_t *nd = find_node((int)(from - g_clients), obj.binder);
            if (!nd) {
                nd = calloc(1, sizeof(node_t));
                if (!nd) return -1;
                nd->id = g_next_node++;
                nd->owner = (int)(from - g_clients);
                nd->ptr = obj.binder;
                nd->cookie = obj.cookie;
                nd->next = g_nodes;
                g_nodes = nd;
            }
            if (to == from) {
                obj.type = obj.type; /* stays local */
            } else {
                uint32_t h = handle_for(to, nd);
                obj.type = (obj.type == BINDER_TYPE_WEAK_BINDER) ? BINDER_TYPE_WEAK_HANDLE : BINDER_TYPE_HANDLE;
                obj.binder = 0;
                obj.handle = h;
                obj.cookie = 0;
            }
            memcpy(data + off, &obj, sizeof(obj));
        } else if (obj.type == BINDER_TYPE_HANDLE || obj.type == BINDER_TYPE_WEAK_HANDLE) {
            uint32_t h = obj.handle;
            node_t *nd = NULL;
            if (h == 0) {
                int d = from->domain;
                if (g_ctx[d] >= 0) {
                    /* context manager node 0 is synthetic: owner is ctx client, ptr 0 */
                    nd = find_node(g_ctx[d], 0);
                    if (!nd) {
                        nd = calloc(1, sizeof(node_t));
                        nd->id = g_next_node++;
                        nd->owner = g_ctx[d];
                        nd->ptr = 0;
                        nd->next = g_nodes;
                        g_nodes = nd;
                    }
                }
            } else if (from->handles && (int)h < from->handle_cap) {
                nd = from->handles[h];
            }
            if (!nd) return -1;
            if (nd->owner == (int)(to - g_clients)) {
                obj.type = (obj.type == BINDER_TYPE_WEAK_HANDLE) ? BINDER_TYPE_WEAK_BINDER : BINDER_TYPE_BINDER;
                obj.binder = nd->ptr;
                obj.cookie = nd->cookie;
            } else {
                obj.handle = handle_for(to, nd);
                obj.cookie = 0;
            }
            memcpy(data + off, &obj, sizeof(obj));
        } else if (obj.type == BINDER_TYPE_FD) {
            /* File descriptors are not forwarded in this milestone. */
            return -1;
        }
    }
    return 0;
}

static client_t *target_client(client_t *from, uint32_t handle) {
    node_t *nd = NULL;
    if (handle == 0) {
        int idx = g_ctx[from->domain];
        if (idx < 0) return NULL;
        return &g_clients[idx];
    }
    if (!from->handles || (int)handle >= from->handle_cap) return NULL;
    nd = from->handles[handle];
    if (!nd || nd->owner < 0 || nd->owner >= g_nclients) return NULL;
    return &g_clients[nd->owner];
}

static void broker_handle(client_t *c, struct msg_hdr *h, uint8_t *payload) {
    if (h->op == OP_HELLO) {
        char path[128] = {0};
        if (h->len < sizeof(path)) memcpy(path, payload, h->len);
        c->domain = domain_of(path);
        send_msg(c->fd, OP_OK, h->seq, NULL, 0);
        return;
    }
    if (h->op == OP_SET_CTX) {
        g_ctx[c->domain] = (int)(c - g_clients);
        send_msg(c->fd, OP_OK, h->seq, NULL, 0);
        return;
    }
    if (h->op == OP_ACQUIRE || h->op == OP_RELEASE) {
        send_msg(c->fd, OP_OK, h->seq, NULL, 0);
        return;
    }
    if (h->op == OP_WAIT) {
        pthread_mutex_lock(&c->mu);
        if (c->in_n > 0) {
            uint8_t *p = c->inq[0];
            uint32_t ln = c->inq_len[0];
            memmove(c->inq, c->inq + 1, (size_t)(c->in_n - 1) * sizeof(uint8_t *));
            memmove(c->inq_len, c->inq_len + 1, (size_t)(c->in_n - 1) * sizeof(uint32_t));
            c->in_n--;
            pthread_mutex_unlock(&c->mu);
            send_msg(c->fd, OP_INCOMING, h->seq, p, ln);
            free(p);
        } else {
            pthread_mutex_unlock(&c->mu);
            send_msg(c->fd, OP_IDLE, h->seq, NULL, 0);
        }
        return;
    }
    if (h->op == OP_TXN || h->op == OP_REPLY) {
        if (h->len < 16) { send_msg(c->fd, OP_ERR, h->seq, NULL, 0); return; }
        uint32_t handle, code, flags, data_size, offsets_size;
        memcpy(&handle, payload + 0, 4);
        memcpy(&code, payload + 4, 4);
        memcpy(&flags, payload + 8, 4);
        memcpy(&data_size, payload + 12, 4);
        if (h->len < 20) { send_msg(c->fd, OP_ERR, h->seq, NULL, 0); return; }
        memcpy(&offsets_size, payload + 16, 4);
        if (20u + data_size + offsets_size > h->len) { send_msg(c->fd, OP_ERR, h->seq, NULL, 0); return; }
        uint8_t *data = payload + 20;
        uint8_t *offsets = payload + 20 + data_size;
        client_t *to = NULL;
        if (h->op == OP_REPLY) {
            /* Reply goes back to the client that is waiting; stored as handle field = client index. */
            if ((int)handle < g_nclients) to = &g_clients[handle];
        } else {
            to = target_client(c, handle);
        }
        if (!to || !to->alive) {
            send_msg(c->fd, OP_ERR, h->seq, NULL, 0);
            return;
        }
        uint8_t *copy = malloc(data_size ? data_size : 1);
        if (!copy) { send_msg(c->fd, OP_ERR, h->seq, NULL, 0); return; }
        memcpy(copy, data, data_size);
        if (translate_parcel(c, to, copy, data_size, offsets, offsets_size)) {
            free(copy);
            send_msg(c->fd, OP_ERR, h->seq, NULL, 0);
            return;
        }
        /* incoming payload: code, flags, sender client, data_size, offsets_size, data, offsets */
        uint32_t out_len = 20 + data_size + offsets_size;
        uint8_t *out = malloc(out_len);
        uint32_t sender = (uint32_t)(c - g_clients);
        memcpy(out + 0, &code, 4);
        memcpy(out + 4, &flags, 4);
        memcpy(out + 8, &sender, 4);
        memcpy(out + 12, &data_size, 4);
        memcpy(out + 16, &offsets_size, 4);
        memcpy(out + 20, copy, data_size);
        memcpy(out + 20 + data_size, offsets, offsets_size);
        free(copy);
        if (h->op == OP_REPLY || (flags & TF_ONE_WAY)) {
            pthread_mutex_lock(&to->mu);
            queue_in(to, out, out_len);
            pthread_mutex_unlock(&to->mu);
            send_msg(c->fd, OP_OK, h->seq, NULL, 0);
            return;
        }
        /* synchronous: deliver and wait until target replies by queueing onto sender.
         * The target's WAIT picks this up. Sender blocks in the client until OP_REPLY_DATA.
         * Broker marks the sender as waiting for reply by not answering yet — client
         * uses a second request. Simpler: queue to target and answer sender with OK;
         * sender client then WAITs for the reply payload tagged as reply.
         * To distinguish, set flags high bit on queued reply items. */
        pthread_mutex_lock(&to->mu);
        queue_in(to, out, out_len);
        pthread_mutex_unlock(&to->mu);
        send_msg(c->fd, OP_OK, h->seq, NULL, 0);
        return;
    }
    send_msg(c->fd, OP_ERR, h->seq, NULL, 0);
}

static void *client_thread(void *arg) {
    client_t *c = arg;
    for (;;) {
        struct msg_hdr h;
        uint8_t *payload = NULL;
        if (recv_msg(c->fd, &h, &payload)) break;
        pthread_mutex_lock(&g_mu);
        broker_handle(c, &h, payload);
        pthread_mutex_unlock(&g_mu);
        free(payload);
    }
    pthread_mutex_lock(&g_mu);
    c->alive = 0;
    for (int d = 0; d < 3; d++) if (g_ctx[d] == (int)(c - g_clients)) g_ctx[d] = -1;
    pthread_mutex_unlock(&g_mu);
    close(c->fd);
    return NULL;
}

int fd_binderd_main(const char *root) {
    char path[512];
    snprintf(path, sizeof(path), "%s/fly/binder.sock", root);
    unlink(path);
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0) return 1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) || listen(s, 64)) return 1;
    chmod(path, 0666);
    g_capclients = 32;
    g_clients = calloc((size_t)g_capclients, sizeof(client_t));
    for (;;) {
        int fd = accept(s, NULL, NULL);
        if (fd < 0) continue;
        pthread_mutex_lock(&g_mu);
        if (g_nclients == g_capclients) {
            g_capclients *= 2;
            g_clients = realloc(g_clients, (size_t)g_capclients * sizeof(client_t));
        }
        client_t *c = &g_clients[g_nclients++];
        memset(c, 0, sizeof(*c));
        c->fd = fd;
        c->alive = 1;
        pthread_mutex_init(&c->mu, NULL);
        pthread_mutex_unlock(&g_mu);
        pthread_t th;
        pthread_create(&th, NULL, client_thread, c);
        pthread_detach(th);
    }
}

/* ---------------- client, used inside the guest runtime ---------------- */

typedef struct bfd {
    int fd;
    int sock;
    void *map;
    size_t map_len;
    pthread_mutex_t mu;
    /* last reply parcel for the calling thread, simple single slot */
    uint8_t *reply;
    uint32_t reply_len;
    int has_reply;
    uint8_t *incoming;
    uint32_t incoming_len;
    int has_incoming;
} bfd_t;

static bfd_t g_bfds[32];
static int g_nbfd;
static pthread_mutex_t g_bfd_mu = PTHREAD_MUTEX_INITIALIZER;
static uint32_t g_seq = 1;
static char g_binder_root[512];

static bfd_t *find_bfd(int fd) {
    for (int i = 0; i < g_nbfd; i++) if (g_bfds[i].fd == fd) return &g_bfds[i];
    return NULL;
}

int fd_binder_is_fd(int fd) {
    pthread_mutex_lock(&g_bfd_mu);
    int yes = find_bfd(fd) != NULL;
    pthread_mutex_unlock(&g_bfd_mu);
    return yes;
}

int fd_binder_open(const char *root, const char *guest_path) {
    snprintf(g_binder_root, sizeof(g_binder_root), "%s", root);
    int sock = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sock < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/fly/binder.sock", root);
    if (connect(sock, (struct sockaddr *)&addr, sizeof(addr))) { close(sock); return -1; }
    uint32_t seq = __sync_fetch_and_add(&g_seq, 1);
    size_t n = strlen(guest_path) + 1;
    if (send_msg(sock, OP_HELLO, seq, guest_path, (uint32_t)n)) { close(sock); return -1; }
    struct msg_hdr h;
    uint8_t *payload = NULL;
    if (recv_msg(sock, &h, &payload) || h.op != OP_OK) { free(payload); close(sock); return -1; }
    free(payload);
    /* The guest fd must be distinct from the socket so mmap can be recognized.
     * dup the socket and use that as the binder fd. */
    int fd = dup(sock);
    close(sock);
    if (fd < 0) return -1;
    pthread_mutex_lock(&g_bfd_mu);
    if (g_nbfd >= 32) { pthread_mutex_unlock(&g_bfd_mu); close(fd); return -1; }
    bfd_t *b = &g_bfds[g_nbfd++];
    memset(b, 0, sizeof(*b));
    b->fd = fd;
    b->sock = fd;
    pthread_mutex_init(&b->mu, NULL);
    pthread_mutex_unlock(&g_bfd_mu);
    return fd;
}

void *fd_binder_mmap(int fd, unsigned long len) {
    bfd_t *b = find_bfd(fd);
    if (!b) return MAP_FAILED;
    if (len == 0) len = 1024 * 1024;
    void *m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m != MAP_FAILED) {
        b->map = m;
        b->map_len = len;
    }
    return m;
}

void fd_binder_close(int fd) {
    pthread_mutex_lock(&g_bfd_mu);
    bfd_t *b = find_bfd(fd);
    if (b) {
        close(b->sock);
        if (b->map) munmap(b->map, b->map_len);
        free(b->reply);
        free(b->incoming);
        b->fd = -1;
    }
    pthread_mutex_unlock(&g_bfd_mu);
}

static int rpc(bfd_t *b, uint32_t op, const void *payload, uint32_t len, struct msg_hdr *h, uint8_t **out) {
    uint32_t seq = __sync_fetch_and_add(&g_seq, 1);
    if (send_msg(b->sock, op, seq, payload, len)) return -1;
    if (recv_msg(b->sock, h, out)) return -1;
    return 0;
}

static int append_u32(uint8_t **buf, size_t *n, size_t *cap, uint32_t v) {
    if (*n + 4 > *cap) {
        size_t nc = (*cap ? *cap * 2 : 64);
        while (nc < *n + 4) nc *= 2;
        uint8_t *nb = realloc(*buf, nc);
        if (!nb) return -1;
        *buf = nb; *cap = nc;
    }
    memcpy(*buf + *n, &v, 4);
    *n += 4;
    return 0;
}

static size_t bc_payload_size(uint32_t cmd) {
    return (cmd >> IOC_SIZESHIFT) & 0x3fff;
}

static int pull_work(bfd_t *b) {
    struct msg_hdr h;
    uint8_t *payload = NULL;
    if (rpc(b, OP_WAIT, NULL, 0, &h, &payload)) return -1;
    if (h.op == OP_INCOMING && payload) {
        free(b->incoming);
        b->incoming = payload;
        b->incoming_len = h.len;
        b->has_incoming = 1;
        return 1;
    }
    free(payload);
    return 0;
}

static int fill_transaction(bfd_t *b, uint8_t *incoming, uint32_t incoming_len, int is_reply,
                            uint8_t *read_buf, size_t read_size, size_t *consumed) {
    if (incoming_len < 20) return -1;
    uint32_t code, flags, sender, data_size, offsets_size;
    memcpy(&code, incoming + 0, 4);
    memcpy(&flags, incoming + 4, 4);
    memcpy(&sender, incoming + 8, 4);
    memcpy(&data_size, incoming + 12, 4);
    memcpy(&offsets_size, incoming + 16, 4);
    if (20u + data_size + offsets_size > incoming_len) return -1;
    size_t need = 4 + sizeof(struct binder_transaction_data);
    if (*consumed + need > read_size) return -1;
    /* Copy parcel into the binder mmap so the guest reads it from the mapping. */
    if (!b->map || data_size + offsets_size + 64 > b->map_len) return -1;
    uint8_t *slot = (uint8_t *)b->map + 256; /* leave a header area */
    memcpy(slot, incoming + 20, data_size);
    uint8_t *offp = slot + ((data_size + 7u) & ~7u);
    memcpy(offp, incoming + 20 + data_size, offsets_size);
    uint32_t br = is_reply ? BR_REPLY : BR_TRANSACTION;
    memcpy(read_buf + *consumed, &br, 4);
    *consumed += 4;
    struct binder_transaction_data tr;
    memset(&tr, 0, sizeof(tr));
    tr.target.ptr = 0;
    tr.cookie = 0;
    tr.code = code;
    tr.flags = flags;
    tr.sender_pid = 0;
    tr.sender_euid = 0;
    tr.data_size = data_size;
    tr.offsets_size = offsets_size;
    tr.data.ptr.buffer = (uint64_t)(uintptr_t)slot;
    tr.data.ptr.offsets = (uint64_t)(uintptr_t)offp;
    /* Stash sender client index in target.handle so BC_REPLY can route back.
     * For BR_TRANSACTION the guest ignores target and replies with BC_REPLY. */
    tr.target.handle = sender;
    memcpy(read_buf + *consumed, &tr, sizeof(tr));
    *consumed += sizeof(tr);
    b->has_incoming = 0;
    /* Remember who to reply to. */
    b->reply_len = sender; /* reuse as sender id until reply is sent */
    return 0;
}

long fd_binder_ioctl(int fd, unsigned long cmd, unsigned long arg) {
    bfd_t *b = find_bfd(fd);
    if (!b) return -EBADF;
    if (cmd == BINDER_VERSION) {
        if (arg) ((struct binder_version *)arg)->protocol_version = 8;
        return 0;
    }
    if (cmd == BINDER_SET_MAX_THREADS || cmd == BINDER_THREAD_EXIT) return 0;
    if (cmd != BINDER_WRITE_READ && cmd != BINDER_SET_CONTEXT_MGR && cmd != BINDER_SET_CONTEXT_MGR_EXT
        && cmd != BINDER_VERSION) {
        /* ENABLE_ONEWAY_SPAM_DETECTION and similar setup ioctls. */
        return 0;
    }
    if (cmd == BINDER_SET_CONTEXT_MGR || cmd == BINDER_SET_CONTEXT_MGR_EXT) {
        pthread_mutex_lock(&b->mu);
        struct msg_hdr h;
        uint8_t *payload = NULL;
        int rc = rpc(b, OP_SET_CTX, NULL, 0, &h, &payload);
        free(payload);
        pthread_mutex_unlock(&b->mu);
        return rc || h.op != OP_OK ? -EINVAL : 0;
    }
    if (cmd != BINDER_WRITE_READ) return -EINVAL;
    struct binder_write_read *bwr = (struct binder_write_read *)arg;
    if (!bwr) return -EINVAL;
    pthread_mutex_lock(&b->mu);

    const uint8_t *wp = (const uint8_t *)(uintptr_t)bwr->write_buffer;
    uint64_t wleft = bwr->write_size;
    int want_reply_wait = 0;
    uint32_t reply_to = 0;
    size_t rcons = 0;
    uint8_t *rb = (uint8_t *)(uintptr_t)bwr->read_buffer;

    while (wleft >= 4) {
        uint32_t bc;
        memcpy(&bc, wp, 4);
        wp += 4; wleft -= 4;
        size_t psz = bc_payload_size(bc);
        if (wleft < psz) break;
        if (bc == BC_TRANSACTION || bc == BC_TRANSACTION_SG || bc == BC_REPLY || bc == BC_REPLY_SG) {
            struct binder_transaction_data tr;
            memcpy(&tr, wp, sizeof(tr));
            const uint8_t *data = (const uint8_t *)(uintptr_t)tr.data.ptr.buffer;
            const uint8_t *offsets = (const uint8_t *)(uintptr_t)tr.data.ptr.offsets;
            uint32_t data_size = (uint32_t)tr.data_size;
            uint32_t offsets_size = (uint32_t)tr.offsets_size;
            uint32_t hdr_len = 20 + data_size + offsets_size;
            uint8_t *msg = malloc(hdr_len);
            if (!msg) { pthread_mutex_unlock(&b->mu); return -ENOMEM; }
            uint32_t handle = (bc == BC_REPLY || bc == BC_REPLY_SG) ? (uint32_t)b->reply_len : tr.target.handle;
            uint32_t code = tr.code, flags = tr.flags;
            memcpy(msg + 0, &handle, 4);
            memcpy(msg + 4, &code, 4);
            memcpy(msg + 8, &flags, 4);
            memcpy(msg + 12, &data_size, 4);
            memcpy(msg + 16, &offsets_size, 4);
            if (data_size && data) memcpy(msg + 20, data, data_size);
            if (offsets_size && offsets) memcpy(msg + 20 + data_size, offsets, offsets_size);
            struct msg_hdr h;
            uint8_t *resp = NULL;
            uint32_t op = (bc == BC_REPLY || bc == BC_REPLY_SG) ? OP_REPLY : OP_TXN;
            int rc = rpc(b, op, msg, hdr_len, &h, &resp);
            free(msg); free(resp);
            if (rc || h.op != OP_OK) {
                if (rb && rcons + 4 <= bwr->read_size) {
                    uint32_t br = BR_FAILED_REPLY;
                    memcpy(rb + rcons, &br, 4);
                    rcons += 4;
                }
            } else if (rb && rcons + 4 <= bwr->read_size) {
                uint32_t br = BR_TRANSACTION_COMPLETE;
                memcpy(rb + rcons, &br, 4);
                rcons += 4;
                if (op == OP_TXN && !(flags & TF_ONE_WAY)) want_reply_wait = 1;
            }
            (void)reply_to;
        } else if (bc == BC_ENTER_LOOPER || bc == BC_REGISTER_LOOPER || bc == BC_EXIT_LOOPER
                   || bc == BC_FREE_BUFFER || bc == BC_INCREFS || bc == BC_ACQUIRE
                   || bc == BC_RELEASE || bc == BC_DECREFS || bc == BC_INCREFS_DONE
                   || bc == BC_ACQUIRE_DONE || bc == BC_REQUEST_DEATH_NOTIFICATION
                   || bc == BC_CLEAR_DEATH_NOTIFICATION || bc == BC_DEAD_BINDER_DONE) {
            /* accepted */
        }
        wp += psz;
        wleft -= psz;
    }
    bwr->write_consumed = bwr->write_size;

    if (bwr->read_size && rb) {
        int spins = 0;
        while (rcons + 4 <= bwr->read_size) {
            if (b->has_incoming) {
                /* reply vs transaction: if we are waiting for our own reply, treat as reply */
                int is_reply = want_reply_wait;
                if (fill_transaction(b, b->incoming, b->incoming_len, is_reply, rb, (size_t)bwr->read_size, &rcons)) break;
                free(b->incoming);
                b->incoming = NULL;
                want_reply_wait = 0;
                break;
            }
            int got = pull_work(b);
            if (got > 0) continue;
            if (!want_reply_wait) {
                if (rcons == 0) {
                    uint32_t br = BR_NOOP;
                    memcpy(rb + rcons, &br, 4);
                    rcons += 4;
                }
                break;
            }
            /* wait for reply or incoming call */
            if (++spins > 5000) {
                uint32_t br = BR_FAILED_REPLY;
                if (rcons + 4 <= bwr->read_size) { memcpy(rb + rcons, &br, 4); rcons += 4; }
                break;
            }
            pthread_mutex_unlock(&b->mu);
            usleep(1000);
            pthread_mutex_lock(&b->mu);
        }
        bwr->read_consumed = rcons;
    } else {
        bwr->read_consumed = 0;
    }
    pthread_mutex_unlock(&b->mu);
    return 0;
}
