// Online co-op networking core (Fase 1: Base de Red).
// Non-blocking Host/Client TCP channel over Winsock2 (-lws2_32) with coop.ini
// configuration and a 2-second ping/pong heartbeat.
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET NetSocket;
#define NET_INVALID_SOCK INVALID_SOCKET
#define net_close_sock(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int NetSocket;
#define NET_INVALID_SOCK (-1)
#define net_close_sock(s) close(s)
#endif

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../paths.h"
#include "../rt.h"
#include "net_core.h"

#define NET_PING_INTERVAL_MS      2000ull
#define NET_RECONNECT_INTERVAL_MS 2000ull
#define NET_RECV_BUF_CAP          (sizeof(NetPktHeader) + NET_MAX_PAYLOAD)

typedef struct NetPingPayload {
    uint64_t timestamp_ms;
    uint32_t seq;
    uint32_t reserved;
} NetPingPayload;

_Static_assert(sizeof(NetPingPayload) == 16, "NetPingPayload must be 16 bytes");

typedef struct NetHelloPayload {
    uint32_t role;  // NET_MODE_HOST or NET_MODE_CLIENT
    uint32_t reserved;
} NetHelloPayload;

_Static_assert(sizeof(NetHelloPayload) == 8, "NetHelloPayload must be 8 bytes");

// ---- Configuration & shared state
static NetMode g_mode = NET_MODE_OFF;
static char g_cfg_ip[64] = "127.0.0.1";
static uint16_t g_cfg_port = 7777;
static char g_peer_ip[64] = "";

static _Atomic bool g_running = false;
static _Atomic bool g_connected = false;
static bool g_thread_started = false;
static pthread_t g_net_thread;
static pthread_mutex_t g_send_lock = PTHREAD_MUTEX_INITIALIZER;

static NetSocket g_listen_sock = NET_INVALID_SOCK;
static NetSocket g_peer_sock = NET_INVALID_SOCK;
static NetPktHandler g_handlers[256];

// UDP channel (overworld 20Hz)
static NetSocket g_udp_sock = NET_INVALID_SOCK;
static struct sockaddr_in g_udp_peer_addr;
static bool g_udp_peer_known = false;
static pthread_mutex_t g_udp_lock = PTHREAD_MUTEX_INITIALIZER;
static NetUdpHandler g_udp_handler = NULL;

static uint64_t now_ms(void) {
    return plat_now_ns() / 1000000ull;
}

static void sleep_ms(unsigned ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    usleep(ms * 1000u);
#endif
}

static bool sock_would_block(void) {
#ifdef _WIN32
    int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
#else
    return errno == EWOULDBLOCK || errno == EAGAIN || errno == EINPROGRESS;
#endif
}

static int sock_set_nonblocking(NetSocket s) {
#ifdef _WIN32
    u_long mode = 1;
    return ioctlsocket(s, FIONBIO, &mode);
#else
    int flags = fcntl(s, F_GETFL, 0);
    if (flags < 0) return -1;
    return fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
}

static void sock_set_nodelay(NetSocket s) {
    int yes = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&yes, sizeof(yes));
}

static void trim_ws(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) {
        s[n - 1] = '\0';
        n--;
    }
}

static NetMode parse_mode(const char *val) {
    if (!val || !*val) return NET_MODE_OFF;
    if (strcmp(val, "host") == 0 || strcmp(val, "HOST") == 0) return NET_MODE_HOST;
    if (strcmp(val, "client") == 0 || strcmp(val, "CLIENT") == 0) return NET_MODE_CLIENT;
    return NET_MODE_OFF;
}

static void load_config(void) {
    g_mode = NET_MODE_OFF;
    snprintf(g_cfg_ip, sizeof(g_cfg_ip), "%s", "127.0.0.1");
    g_cfg_port = 7777;

    char path[1100] = "";
    FILE *f = fopen("coop.ini", "r");
    if (f) {
        snprintf(path, sizeof(path), "%s", "coop.ini");
    } else if (rt_resource("coop.ini", "coop.ini", path, sizeof(path))) {
        f = fopen(path, "r");
    }

    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            char *comment = strpbrk(line, "#;");
            if (comment) *comment = '\0';
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            char *key = line;
            char *val = eq + 1;
            trim_ws(key);
            trim_ws(val);
            if (strcmp(key, "mode") == 0) {
                g_mode = parse_mode(val);
            } else if (strcmp(key, "ip") == 0 && val[0] != '\0') {
                snprintf(g_cfg_ip, sizeof(g_cfg_ip), "%s", val);
            } else if (strcmp(key, "port") == 0) {
                int p = atoi(val);
                if (p > 0 && p <= 65535) g_cfg_port = (uint16_t)p;
            }
        }
        fclose(f);
        LOG("[net] loaded config from %s\n", path);
    }

    // Environment overrides (convenient for testing 2 windows on 127.0.0.1)
    const char *env_mode = getenv("LARECOMP_COOP_MODE");
    if (env_mode && *env_mode) {
        g_mode = parse_mode(env_mode);
    }
    const char *env_ip = getenv("LARECOMP_COOP_IP");
    if (env_ip && *env_ip) {
        snprintf(g_cfg_ip, sizeof(g_cfg_ip), "%s", env_ip);
    }
    const char *env_port = getenv("LARECOMP_COOP_PORT");
    if (env_port && *env_port) {
        int p = atoi(env_port);
        if (p > 0 && p <= 65535) g_cfg_port = (uint16_t)p;
    }
}

static int send_all_locked(NetSocket s, const uint8_t *buf, uint32_t len) {
    uint32_t sent = 0;
    uint64_t deadline = now_ms() + 1000ull;
    while (sent < len) {
        int n = send(s, (const char *)(buf + sent), (int)(len - sent), 0);
        if (n > 0) {
            sent += (uint32_t)n;
            continue;
        }
        if (n == 0) return -1;
        if (!sock_would_block()) return -1;
        if (now_ms() >= deadline) return -1;
        sleep_ms(1);
    }
    return 0;
}

int net_send_reliable(uint8_t type, const void *payload, uint32_t len) {
    if (len > NET_MAX_PAYLOAD) return -1;
    if (!atomic_load(&g_connected)) return -1;

    NetPktHeader hdr;
    hdr.magic = NET_MAGIC;
    hdr.version = NET_VERSION;
    hdr.type = type;
    hdr.payload_len = len;

    pthread_mutex_lock(&g_send_lock);
    int rc = -1;
    if (g_peer_sock != NET_INVALID_SOCK) {
        rc = send_all_locked(g_peer_sock, (const uint8_t *)&hdr, sizeof(hdr));
        if (rc == 0 && len > 0 && payload != NULL) {
            rc = send_all_locked(g_peer_sock, (const uint8_t *)payload, len);
        }
    }
    pthread_mutex_unlock(&g_send_lock);
    return rc;
}

void net_register_handler(uint8_t type, NetPktHandler fn) {
    g_handlers[type] = fn;
}

void net_set_udp_handler(NetUdpHandler fn) {
    g_udp_handler = fn;
}

int net_send_udp(const void *data, uint32_t len) {
    if (!data || len == 0 || len > 1400) return -1;
    if (!atomic_load(&g_connected)) return -1;

    pthread_mutex_lock(&g_udp_lock);
    int rc = -1;
    if (g_udp_sock != NET_INVALID_SOCK && g_udp_peer_known) {
        int n = sendto(g_udp_sock, (const char *)data, (int)len, 0,
                       (const struct sockaddr *)&g_udp_peer_addr, sizeof(g_udp_peer_addr));
        rc = (n == (int)len) ? 0 : -1;
    }
    pthread_mutex_unlock(&g_udp_lock);
    return rc;
}

static void setup_udp_socket(void) {
    NetSocket s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == NET_INVALID_SOCK) {
        LOG("[net] udp socket() failed\n");
        return;
    }
    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
    if (sock_set_nonblocking(s) != 0) {
        net_close_sock(s);
        return;
    }

    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    // Host binds fixed port; Client binds ephemeral port 0 so 2 instances on 127.0.0.1 never collide
    bind_addr.sin_port = (g_mode == NET_MODE_HOST) ? htons(g_cfg_port) : htons(0);

    if (bind(s, (struct sockaddr *)&bind_addr, sizeof(bind_addr)) != 0) {
        LOG("[net] udp bind() failed on port %u\n",
            (unsigned)((g_mode == NET_MODE_HOST) ? g_cfg_port : 0));
        net_close_sock(s);
        return;
    }

    pthread_mutex_lock(&g_udp_lock);
    g_udp_sock = s;
    g_udp_peer_known = false;
    if (g_mode == NET_MODE_CLIENT) {
        memset(&g_udp_peer_addr, 0, sizeof(g_udp_peer_addr));
        g_udp_peer_addr.sin_family = AF_INET;
        g_udp_peer_addr.sin_port = htons(g_cfg_port);
        if (inet_pton(AF_INET, g_cfg_ip, &g_udp_peer_addr.sin_addr) == 1) {
            g_udp_peer_known = true;
        }
    }
    pthread_mutex_unlock(&g_udp_lock);
    LOG("[net] udp ready (%s)\n", (g_mode == NET_MODE_HOST) ? "host bound" : "client ephemeral");
}

static void drain_udp_packets(void) {
    if (g_udp_sock == NET_INVALID_SOCK) return;
    uint8_t buf[1500];
    for (;;) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int n = recvfrom(g_udp_sock, (char *)buf, (int)sizeof(buf), 0,
                         (struct sockaddr *)&from, &from_len);
        if (n <= 0) break;

        if (g_mode == NET_MODE_HOST) {
            pthread_mutex_lock(&g_udp_lock);
            g_udp_peer_addr = from;
            g_udp_peer_known = true;
            pthread_mutex_unlock(&g_udp_lock);
        }

        NetUdpHandler h = g_udp_handler;
        if (h != NULL) {
            h(buf, (uint32_t)n);
        }
    }
}

static void close_peer(const char *reason) {
    pthread_mutex_lock(&g_send_lock);
    bool was_open = (g_peer_sock != NET_INVALID_SOCK);
    if (was_open) {
        net_close_sock(g_peer_sock);
        g_peer_sock = NET_INVALID_SOCK;
    }
    pthread_mutex_unlock(&g_send_lock);

    bool was_conn = atomic_exchange(&g_connected, false);
    if (was_conn || was_open) {
        LOG("[net] disconnected (%s)\n", reason ? reason : "closed");
    }
    g_peer_ip[0] = '\0';
}

static bool setup_host_listener(void) {
    NetSocket s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == NET_INVALID_SOCK) {
        LOG("[net] host socket() failed\n");
        return false;
    }
    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));
    if (sock_set_nonblocking(s) != 0) {
        net_close_sock(s);
        return false;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(g_cfg_port);

    if (bind(s, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        LOG("[net] host bind() on port %u failed\n", (unsigned)g_cfg_port);
        net_close_sock(s);
        return false;
    }
    if (listen(s, 1) != 0) {
        LOG("[net] host listen() on port %u failed\n", (unsigned)g_cfg_port);
        net_close_sock(s);
        return false;
    }

    g_listen_sock = s;
    LOG("[net] host listening on 0.0.0.0:%u (waiting for client...)\n", (unsigned)g_cfg_port);
    return true;
}

typedef struct NetSeedPayload {
    char seed_code[48];
} NetSeedPayload;

static pthread_mutex_t g_seed_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_local_seed[48];
static char g_remote_seed[48];
static uint64_t g_seed_mismatch_until_ms = 0;

static void init_local_seed(void) {
    const char *env = getenv("LARECOMP_RANDO_SEED");
    pthread_mutex_lock(&g_seed_lock);
    snprintf(g_local_seed, sizeof g_local_seed, "%s", (env && *env) ? env : "");
    g_remote_seed[0] = '\0';
    g_seed_mismatch_until_ms = 0;
    pthread_mutex_unlock(&g_seed_lock);
}

static void send_hello(void) {
    NetHelloPayload hello;
    hello.role = (uint32_t)g_mode;
    hello.reserved = 0;
    net_send_reliable(PKT_HELLO, &hello, sizeof(hello));

    NetSeedPayload sp;
    memset(&sp, 0, sizeof(sp));
    pthread_mutex_lock(&g_seed_lock);
    snprintf(sp.seed_code, sizeof sp.seed_code, "%s", g_local_seed);
    pthread_mutex_unlock(&g_seed_lock);
    net_send_reliable(PKT_SEED_CHECK, &sp, sizeof(sp));
}

bool net_get_seed_mismatch(char *local_out, size_t lcap, char *remote_out, size_t rcap) {
    if (!atomic_load(&g_connected)) return false;
    uint64_t now = now_ms();
    pthread_mutex_lock(&g_seed_lock);
    bool active = (g_seed_mismatch_until_ms > now);
    if (active) {
        if (local_out && lcap) snprintf(local_out, lcap, "%s", g_local_seed[0] ? g_local_seed : "Normal");
        if (remote_out && rcap) snprintf(remote_out, rcap, "%s", g_remote_seed[0] ? g_remote_seed : "Normal");
    }
    pthread_mutex_unlock(&g_seed_lock);
    return active;
}

static void handle_packet(const NetPktHeader *hdr, const uint8_t *payload) {
    if (hdr->type == PKT_HELLO) {
        if (hdr->payload_len == sizeof(NetHelloPayload)) {
            NetHelloPayload h;
            memcpy(&h, payload, sizeof(h));
            const char *remote_role = (h.role == NET_MODE_HOST) ? "host" : "client";
            LOG("[net] handshake ok: remote is %s (%s:%u)\n",
                remote_role, g_peer_ip, (unsigned)g_cfg_port);
        }
        return;
    }

    if (hdr->type == PKT_SEED_CHECK) {
        if (hdr->payload_len == sizeof(NetSeedPayload)) {
            NetSeedPayload sp;
            memcpy(&sp, payload, sizeof(sp));
            sp.seed_code[sizeof(sp.seed_code) - 1] = '\0';
            pthread_mutex_lock(&g_seed_lock);
            snprintf(g_remote_seed, sizeof g_remote_seed, "%s", sp.seed_code);
            if (strcmp(g_local_seed, g_remote_seed) != 0) {
                g_seed_mismatch_until_ms = now_ms() + 15000ull;
                LOG("[net] WARNING: Randomizer seed mismatch! local='%s' remote='%s'\n",
                    g_local_seed[0] ? g_local_seed : "Normal",
                    g_remote_seed[0] ? g_remote_seed : "Normal");
            } else {
                g_seed_mismatch_until_ms = 0;
                if (g_local_seed[0]) {
                    LOG("[net] Randomizer seed verified match: %s\n", g_local_seed);
                }
            }
            pthread_mutex_unlock(&g_seed_lock);
        }
        return;
    }

    if (hdr->type == PKT_PING) {
        if (hdr->payload_len == sizeof(NetPingPayload)) {
            net_send_reliable(PKT_PONG, payload, sizeof(NetPingPayload));
        }
        return;
    }

    if (hdr->type == PKT_PONG) {
        if (hdr->payload_len == sizeof(NetPingPayload)) {
            NetPingPayload p;
            memcpy(&p, payload, sizeof(p));
            uint64_t now = now_ms();
            uint64_t rtt = (now >= p.timestamp_ms) ? (now - p.timestamp_ms) : 0;
            const char *local_role = (g_mode == NET_MODE_HOST) ? "host" : "client";
            LOG("[net] connected (%s <-> %s:%u) seq=%u rtt=%llums\n",
                local_role, g_peer_ip, (unsigned)g_cfg_port,
                p.seq, (unsigned long long)rtt);
        }
        return;
    }

    if (g_handlers[hdr->type] != NULL) {
        g_handlers[hdr->type](hdr->type, payload, hdr->payload_len);
    } else {
        LOG("[net] unhandled packet type=%u len=%u\n", (unsigned)hdr->type, hdr->payload_len);
    }
}

static void *net_thread_main(void *arg) {
    (void)arg;

    uint8_t *rx_buf = (uint8_t *)malloc(NET_RECV_BUF_CAP);
    if (!rx_buf) {
        LOG("[net] failed to allocate receive buffer\n");
        return NULL;
    }
    uint32_t rx_len = 0;

    NetSocket connecting_sock = NET_INVALID_SOCK;
    uint64_t last_connect_try_ms = 0;
    uint64_t last_ping_ms = 0;
    uint32_t ping_seq = 0;
    bool logged_waiting_host = false;

    if (g_mode == NET_MODE_HOST) {
        if (!setup_host_listener()) {
            free(rx_buf);
            atomic_store(&g_running, false);
            return NULL;
        }
    }
    setup_udp_socket();

    while (atomic_load(&g_running)) {
        uint64_t now = now_ms();

        // ---- 1. Establish connection if not connected
        if (!atomic_load(&g_connected)) {
            rx_len = 0;

            if (g_mode == NET_MODE_HOST) {
                fd_set rfds;
                FD_ZERO(&rfds);
                FD_SET(g_listen_sock, &rfds);
                struct timeval tv;
                tv.tv_sec = 0;
                tv.tv_usec = 50000;  // 50 ms

                int ready = select((int)g_listen_sock + 1, &rfds, NULL, NULL, &tv);
                if (ready > 0 && FD_ISSET(g_listen_sock, &rfds)) {
                    struct sockaddr_in cli;
                    socklen_t cli_len = sizeof(cli);
                    NetSocket cs = accept(g_listen_sock, (struct sockaddr *)&cli, &cli_len);
                    if (cs != NET_INVALID_SOCK) {
                        sock_set_nonblocking(cs);
                        sock_set_nodelay(cs);
                        inet_ntop(AF_INET, &cli.sin_addr, g_peer_ip, sizeof(g_peer_ip));

                        pthread_mutex_lock(&g_send_lock);
                        g_peer_sock = cs;
                        pthread_mutex_unlock(&g_send_lock);

                        atomic_store(&g_connected, true);
                        last_ping_ms = now;
                        ping_seq = 0;
                        LOG("[net] client connected from %s\n", g_peer_ip);
                        send_hello();
                    }
                }
                continue;
            }

            if (g_mode == NET_MODE_CLIENT) {
                if (connecting_sock == NET_INVALID_SOCK) {
                    if (now - last_connect_try_ms < NET_RECONNECT_INTERVAL_MS) {
                        sleep_ms(50);
                        continue;
                    }
                    last_connect_try_ms = now;

                    struct sockaddr_in addr;
                    memset(&addr, 0, sizeof(addr));
                    addr.sin_family = AF_INET;
                    addr.sin_port = htons(g_cfg_port);
                    if (inet_pton(AF_INET, g_cfg_ip, &addr.sin_addr) != 1) {
                        if (!logged_waiting_host) {
                            LOG("[net] invalid ip in coop.ini: %s\n", g_cfg_ip);
                            logged_waiting_host = true;
                        }
                        continue;
                    }

                    NetSocket cs = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                    if (cs == NET_INVALID_SOCK) continue;
                    sock_set_nonblocking(cs);

                    int rc = connect(cs, (struct sockaddr *)&addr, sizeof(addr));
                    if (rc == 0) {
                        sock_set_nodelay(cs);
                        snprintf(g_peer_ip, sizeof(g_peer_ip), "%s", g_cfg_ip);
                        pthread_mutex_lock(&g_send_lock);
                        g_peer_sock = cs;
                        pthread_mutex_unlock(&g_send_lock);
                        atomic_store(&g_connected, true);
                        last_ping_ms = now;
                        ping_seq = 0;
                        logged_waiting_host = false;
                        LOG("[net] connected to host %s:%u\n", g_peer_ip, (unsigned)g_cfg_port);
                        send_hello();
                    } else if (sock_would_block()) {
                        connecting_sock = cs;
                        if (!logged_waiting_host) {
                            LOG("[net] client connecting to %s:%u...\n", g_cfg_ip, (unsigned)g_cfg_port);
                            logged_waiting_host = true;
                        }
                    } else {
                        net_close_sock(cs);
                    }
                    continue;
                }

                // Poll non-blocking connect() completion
                fd_set wfds, efds;
                FD_ZERO(&wfds);
                FD_ZERO(&efds);
                FD_SET(connecting_sock, &wfds);
                FD_SET(connecting_sock, &efds);
                struct timeval tv;
                tv.tv_sec = 0;
                tv.tv_usec = 50000;  // 50 ms

                int ready = select((int)connecting_sock + 1, NULL, &wfds, &efds, &tv);
                if (ready > 0) {
                    int so_err = 0;
                    socklen_t so_len = sizeof(so_err);
                    getsockopt(connecting_sock, SOL_SOCKET, SO_ERROR, (char *)&so_err, &so_len);
                    if (so_err == 0 && FD_ISSET(connecting_sock, &wfds)) {
                        sock_set_nodelay(connecting_sock);
                        snprintf(g_peer_ip, sizeof(g_peer_ip), "%s", g_cfg_ip);
                        pthread_mutex_lock(&g_send_lock);
                        g_peer_sock = connecting_sock;
                        pthread_mutex_unlock(&g_send_lock);
                        connecting_sock = NET_INVALID_SOCK;
                        atomic_store(&g_connected, true);
                        last_ping_ms = now;
                        ping_seq = 0;
                        logged_waiting_host = false;
                        LOG("[net] connected to host %s:%u\n", g_peer_ip, (unsigned)g_cfg_port);
                        send_hello();
                    } else {
                        net_close_sock(connecting_sock);
                        connecting_sock = NET_INVALID_SOCK;
                    }
                } else if (now - last_connect_try_ms >= NET_RECONNECT_INTERVAL_MS) {
                    net_close_sock(connecting_sock);
                    connecting_sock = NET_INVALID_SOCK;
                }
                continue;
            }
        }

        // ---- 2. Connected loop: send 2-second ping and read framed packets
        if (now - last_ping_ms >= NET_PING_INTERVAL_MS) {
            last_ping_ms = now;
            NetPingPayload ping;
            ping.timestamp_ms = now;
            ping.seq = ++ping_seq;
            ping.reserved = 0;
            if (net_send_reliable(PKT_PING, &ping, sizeof(ping)) != 0) {
                close_peer("ping send failed");
                continue;
            }
        }

        NetSocket ps = g_peer_sock;
        if (ps == NET_INVALID_SOCK) {
            close_peer("invalid socket");
            continue;
        }

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(ps, &rfds);
        NetSocket max_fd = ps;
        if (g_udp_sock != NET_INVALID_SOCK) {
            FD_SET(g_udp_sock, &rfds);
            if (g_udp_sock > max_fd) max_fd = g_udp_sock;
        }
        struct timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 10000;  // 10 ms for low-latency 20Hz UDP

        int ready = select((int)max_fd + 1, &rfds, NULL, NULL, &tv);
        if (ready < 0) {
            close_peer("select error");
            continue;
        }
        if (ready == 0) {
            continue;
        }
        if (g_udp_sock != NET_INVALID_SOCK && FD_ISSET(g_udp_sock, &rfds)) {
            drain_udp_packets();
        }
        if (!FD_ISSET(ps, &rfds)) {
            continue;
        }

        int n = recv(ps, (char *)(rx_buf + rx_len), (int)(NET_RECV_BUF_CAP - rx_len), 0);
        if (n == 0) {
            close_peer("remote closed");
            continue;
        }
        if (n < 0) {
            if (!sock_would_block()) {
                close_peer("recv error");
            }
            continue;
        }

        rx_len += (uint32_t)n;

        // Parse all complete packets in rx_buf
        while (rx_len >= sizeof(NetPktHeader)) {
            NetPktHeader hdr;
            memcpy(&hdr, rx_buf, sizeof(hdr));

            if (hdr.magic != NET_MAGIC || hdr.version != NET_VERSION || hdr.payload_len > NET_MAX_PAYLOAD) {
                LOG("[net] protocol error (magic=%#x ver=%u len=%u)\n",
                    (unsigned)hdr.magic, (unsigned)hdr.version, hdr.payload_len);
                close_peer("protocol error");
                rx_len = 0;
                break;
            }

            uint32_t total = (uint32_t)sizeof(NetPktHeader) + hdr.payload_len;
            if (rx_len < total) {
                break;  // wait for remaining bytes
            }

            handle_packet(&hdr, rx_buf + sizeof(NetPktHeader));

            uint32_t remain = rx_len - total;
            if (remain > 0) {
                memmove(rx_buf, rx_buf + total, remain);
            }
            rx_len = remain;
        }
    }

    if (connecting_sock != NET_INVALID_SOCK) {
        net_close_sock(connecting_sock);
    }
    close_peer("shutdown");
    pthread_mutex_lock(&g_udp_lock);
    if (g_udp_sock != NET_INVALID_SOCK) {
        net_close_sock(g_udp_sock);
        g_udp_sock = NET_INVALID_SOCK;
    }
    g_udp_peer_known = false;
    pthread_mutex_unlock(&g_udp_lock);
    if (g_listen_sock != NET_INVALID_SOCK) {
        net_close_sock(g_listen_sock);
        g_listen_sock = NET_INVALID_SOCK;
    }
    free(rx_buf);
    return NULL;
}

void net_core_init(void) {
    if (g_thread_started) return;

    load_config();
    if (g_mode == NET_MODE_OFF) {
        LOG("[net] coop disabled (no coop.ini or mode=off)\n");
        return;
    }

#ifdef _WIN32
    WSADATA wsa;
    int wsa_rc = WSAStartup(MAKEWORD(2, 2), &wsa);
    if (wsa_rc != 0) {
        LOG("[net] WSAStartup failed: %d\n", wsa_rc);
        g_mode = NET_MODE_OFF;
        return;
    }
#endif

    atomic_store(&g_running, true);
    atomic_store(&g_connected, false);
    init_local_seed();
    if (pthread_create(&g_net_thread, NULL, net_thread_main, NULL) != 0) {
        LOG("[net] failed to start network thread\n");
        atomic_store(&g_running, false);
        g_mode = NET_MODE_OFF;
        return;
    }
    g_thread_started = true;
    LOG("[net] started in %s mode (ip=%s, port=%u)\n",
        (g_mode == NET_MODE_HOST) ? "host" : "client",
        g_cfg_ip, (unsigned)g_cfg_port);
}

void net_core_shutdown(void) {
    if (!g_thread_started) return;
    atomic_store(&g_running, false);
    pthread_join(g_net_thread, NULL);
    g_thread_started = false;
#ifdef _WIN32
    WSACleanup();
#endif
}

NetMode net_get_mode(void) { return g_mode; }
bool net_is_enabled(void) { return g_mode != NET_MODE_OFF; }
bool net_is_host(void) { return g_mode == NET_MODE_HOST; }
bool net_is_connected(void) { return atomic_load(&g_connected); }
uint16_t net_get_port(void) { return g_cfg_port; }
const char *net_get_peer_ip(void) { return g_peer_ip; }
