/* Networking: one Ethernet card, IPv4, ARP, ICMP, UDP, TCP and a DHCP client. */
#pragma once
#include "types.h"
#include <monis/abi.h>

static inline uint16_t htons(uint16_t v) { return (uint16_t)((v >> 8) | (v << 8)); }
static inline uint16_t ntohs(uint16_t v) { return htons(v); }
static inline uint32_t htonl(uint32_t v) { return __builtin_bswap32(v); }
static inline uint32_t ntohl(uint32_t v) { return __builtin_bswap32(v); }

#define ETH_HDR    14
#define ETH_MTU    1500
#define ETH_FRAME  (ETH_HDR + ETH_MTU)
#define ETH_P_IP   0x0800
#define ETH_P_ARP  0x0806
#define IP_HDR     20
#define UDP_HDR    8
#define TCP_HDR    20
#define TCP_MSS    (ETH_MTU - IP_HDR - TCP_HDR)

#define IP4(a, b, c, d) htonl(((uint32_t)(a) << 24) | ((uint32_t)(b) << 16) | ((uint32_t)(c) << 8) | (uint32_t)(d))

struct netdev {
    char name[28];
    uint8_t mac[6];
    bool (*link_up)(struct netdev *d);
    int (*send)(struct netdev *d, const void *frame, size_t len);   /* 0 or -errno */
    void (*poll)(struct netdev *d);                                 /* hands frames to net_rx() */
};

/* net.c */
void net_init(void);
void net_register(struct netdev *d);
void net_rx(const uint8_t *frame, size_t len);
void net_poll(void);                     /* every timer tick */
void net_get_info(struct netinfo *ni);
uint32_t net_ip(void);                   /* our address in network order, 0 = none yet */
bool net_is_local(uint32_t dst);         /* 127.x.x.x or our own address: stays inside the machine */
int net_loop_tcp(uint32_t src, uint32_t dst, const void *seg, size_t len);
uint32_t net_random(void);
uint16_t net_checksum(const void *data, size_t len, uint32_t sum);   /* result in network order */
uint32_t net_pseudo(uint32_t src, uint32_t dst, uint8_t proto, size_t len);
int ip_send(uint32_t dst, uint8_t proto, const void *payload, size_t len);
int udp_send(uint16_t sport, uint32_t dst, uint16_t dport, const void *data, size_t len);

/* switching between network cards (wired or Wi-Fi) */
void net_set_active(struct netdev *d);
struct netdev *net_active(void);

/* wifi.c */
void wifi_init(void);
void wifi_poll(void);
int wifi_ctl(int op, void *arg, size_t count);
size_t wifi_log_dump(char *buf, size_t cap);   /* WP-265: the last 64 Wi-Fi link events + counters */
const char *wifi_diag(void);        /* why there is no Wi-Fi (for `wifi status`) */

/* e1000.c, jme.c, r8169.c */
void e1000_init(void);
void jme_init(void);
void r8169_init(void);
void rtl8139_init(void);
void alx_init(void);

/* tcp.c */
struct tcb;
void tcp_input(uint32_t src, uint32_t dst, const uint8_t *seg, size_t len);
void tcp_timer(uint64_t now);
struct tcb *tcp_open(uint32_t dst, uint16_t dport, uint16_t lport, void *chan);
int tcp_status(struct tcb *t);                          /* 0 connected, 1 connecting, <0 error */
ssize_t tcp_recv(struct tcb *t, void *buf, size_t n);   /* -EAGAIN: nothing yet, 0: end of stream */
ssize_t tcp_send(struct tcb *t, const void *buf, size_t n);   /* -EAGAIN: buffer full */
void tcp_close(struct tcb *t);                          /* the connection finishes on its own */
bool tcp_port_used(uint16_t port);
struct tcb *tcp_listen(uint16_t lport, int backlog, void *chan);
struct tcb *tcp_accept(struct tcb *l);                  /* an established connection from the queue, or NULL */
void tcp_set_chan(struct tcb *t, void *chan);
void tcp_addrs(const struct tcb *t, uint32_t *lip, uint32_t *rip, uint16_t *rport);
uint32_t tcp_poll(struct tcb *t);                       /* K_POLL* bits (WP-208) */
int tcp_error(struct tcb *t);                           /* sticky -errno or 0 */
uint32_t tcp_nread(struct tcb *t);
ssize_t tcp_peek(struct tcb *t, void *buf, size_t n);
int tcp_shutdown_wr(struct tcb *t);

/* socket.c */
struct socket;
struct file;
void sock_udp_input(uint32_t src, uint16_t sport, uint16_t dport, const uint8_t *data, size_t len);
void sock_icmp_input(uint32_t src, const uint8_t *data, size_t len);
int sock_create(int domain, int type, int proto, struct file **out);
int sock_connect(struct socket *s, const struct sockaddr_in *sa);
int sock_listen(struct socket *s, int backlog);
int sock_accept(struct socket *s, struct file **out, struct sockaddr_in *peer, bool nb);
int sock_bind(struct socket *s, const struct sockaddr_in *sa);
ssize_t sock_sendto(struct socket *s, const void *buf, size_t n, const struct sockaddr_in *sa);
ssize_t sock_recvfrom(struct socket *s, void *buf, size_t n, struct sockaddr_in *sa);
int sock_setopt(struct socket *s, int opt, uint64_t val);
void sock_close(struct socket *s);
/* WP-208: Linux personality hooks */
#define LSO_REUSEADDR 1u
#define LSO_KEEPALIVE 2u
#define LSO_NODELAY   4u
#define LSO_BROADCAST 8u
uint32_t sock_poll(struct socket *s);
int sock_type(struct socket *s);
void sock_set_fnb(struct socket *s, bool nb);           /* O_NONBLOCK of the open file */
int sock_connect_lx(struct socket *s, const struct sockaddr_in *sa);
int sock_getname(struct socket *s, bool peer, struct sockaddr_in *sa);
int sock_shutdown(struct socket *s, int how);
int sock_error(struct socket *s);                       /* SO_ERROR: take-and-clear */
uint32_t sock_nread(struct socket *s);
ssize_t sock_send(struct socket *s, const void *buf, size_t n, int flags, const struct sockaddr_in *sa);
ssize_t sock_recv(struct socket *s, void *buf, size_t n, int flags, struct sockaddr_in *sa);
uint32_t *sock_optbits(struct socket *s);
void net_write_resolv(void);
