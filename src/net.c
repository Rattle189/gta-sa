/* Windows Sockets on top of the host's sockets. A guest SOCKET is the host
 * file descriptor. What needs translating: address family numbers, option
 * names, error codes, fd_set, and the few structures that hold pointers. */
#define _GNU_SOURCE
#include "loader.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <unistd.h>

#define SFN(name) static uint64_t name(uint32_t *a)
#define SOCK_ERR 0xffffffffu
enum { W_AF_INET6 = 23 };

static uint32_t wsa_error(int e)
{
    switch (e) {
    case EAGAIN: case EINPROGRESS: return 10035;
    case EINTR: return 10004; case EBADF: case ENOTSOCK: return 10038; case EINVAL: return 10022;
    case EMSGSIZE: return 10040; case EADDRINUSE: return 10048; case EADDRNOTAVAIL: return 10049;
    case ENETDOWN: return 10050; case ENETUNREACH: return 10051; case ECONNABORTED: return 10053;
    case ECONNRESET: case EPIPE: return 10054; case ENOBUFS: return 10055; case EISCONN: return 10056;
    case ENOTCONN: return 10057; case ETIMEDOUT: return 10060; case ECONNREFUSED: return 10061;
    case EHOSTUNREACH: return 10065; case EALREADY: return 10037; case EAFNOSUPPORT: return 10047;
    case EACCES: return 10013; case EOPNOTSUPP: return 10045; case EPROTONOSUPPORT: return 10043;
    default: return 10000 + (uint32_t)e % 100;
    }
}
static uint64_t fail(void) { set_err(wsa_error(errno)); return SOCK_ERR; }
static uint64_t done(long r) { if (r < 0) return fail(); return (uint32_t)r; }

/* Addresses: the layouts match; only the IPv6 family number differs. */
static socklen_t addr_in(uint32_t g, uint32_t len, struct sockaddr_storage *out)
{
    memset(out, 0, sizeof *out);
    if (!g) return 0;
    if (len > sizeof *out) len = sizeof *out;
    memcpy(out, P(g), len);
    if (out->ss_family == W_AF_INET6) out->ss_family = AF_INET6;
    return len;
}
static void addr_out(uint32_t g, uint32_t glen, const struct sockaddr_storage *in, socklen_t len)
{
    if (!g) return;
    uint32_t cap = glen ? *(uint32_t *)P(glen) : len;
    struct sockaddr_storage tmp = *in;
    if (tmp.ss_family == AF_INET6) tmp.ss_family = W_AF_INET6;
    memcpy(P(g), &tmp, len < cap ? len : cap);
    if (glen) *(uint32_t *)P(glen) = len;
}
static int family_in(uint32_t f) { return f == W_AF_INET6 ? AF_INET6 : (int)f; }

SFN(w_WSAStartup) { uint8_t *d = P(a[1]); memset(d, 0, 400); d[0] = (uint8_t)a[0]; d[1] = (uint8_t)(a[0] >> 8); d[2] = d[3] = 2; return 0; }   /* the version asked for, up to 2.2 */
SFN(w_zero) { (void)a; return 0; }
SFN(w_WSAGetLastError) { (void)a; return teb()[13]; }
SFN(w_socket)
{
    int fd = socket(family_in(a[0]), (int)a[1], (int)a[2]);
    if (fd < 0) return fail();
    return (uint32_t)fd;
}
SFN(w_closesocket) { return done(close((int)a[0])); }
SFN(w_bind) { struct sockaddr_storage ss; socklen_t n = addr_in(a[1], a[2], &ss); return done(bind((int)a[0], (struct sockaddr *)&ss, n)); }
SFN(w_connect) { struct sockaddr_storage ss; socklen_t n = addr_in(a[1], a[2], &ss); return done(connect((int)a[0], (struct sockaddr *)&ss, n)); }
SFN(w_listen) { return done(listen((int)a[0], (int)a[1])); }
SFN(w_accept)
{
    struct sockaddr_storage ss; socklen_t n = sizeof ss;
    int fd = accept((int)a[0], (struct sockaddr *)&ss, &n);
    if (fd < 0) return fail();
    addr_out(a[1], a[2], &ss, n);
    return (uint32_t)fd;
}
SFN(w_send) { return done(send((int)a[0], P(a[1]), a[2], (int)(a[3] & 3) | MSG_NOSIGNAL)); }
SFN(w_recv) { return done(recv((int)a[0], P(a[1]), a[2], (int)(a[3] & 3))); }
SFN(w_sendto)
{
    struct sockaddr_storage ss; socklen_t n = addr_in(a[4], a[5], &ss);
    return done(sendto((int)a[0], P(a[1]), a[2], (int)(a[3] & 3) | MSG_NOSIGNAL, a[4] ? (struct sockaddr *)&ss : NULL, n));
}
SFN(w_recvfrom)
{
    struct sockaddr_storage ss; socklen_t n = sizeof ss;
    ssize_t r = recvfrom((int)a[0], P(a[1]), a[2], (int)(a[3] & 3), (struct sockaddr *)&ss, &n);
    if (r < 0) return fail();
    addr_out(a[4], a[5], &ss, n);
    return (uint32_t)r;
}
/* WSABUF is { length, pointer }. */
static int bufs_in(uint32_t g, uint32_t count, struct iovec *v)
{
    const uint32_t *b = P(g); if (count > 16) count = 16;
    for (uint32_t i = 0; i < count; i++) { v[i].iov_len = b[2 * i]; v[i].iov_base = P(b[2 * i + 1]); }
    return (int)count;
}
SFN(w_WSASendTo)                               /* (s, bufs, count, sent*, flags, to, tolen, overlapped, completion) */
{
    struct iovec v[16]; struct sockaddr_storage ss; struct msghdr m = { 0 };
    m.msg_iov = v; m.msg_iovlen = (size_t)bufs_in(a[1], a[2], v);
    if (a[5]) { m.msg_namelen = addr_in(a[5], a[6], &ss); m.msg_name = &ss; }
    ssize_t r = sendmsg((int)a[0], &m, MSG_NOSIGNAL);
    if (r < 0) return fail();
    if (a[3]) *(uint32_t *)P(a[3]) = (uint32_t)r;
    return 0;
}
SFN(w_WSARecvFrom)                             /* (s, bufs, count, received*, flags*, from, fromlen*, overlapped, completion) */
{
    struct iovec v[16]; struct sockaddr_storage ss; struct msghdr m = { 0 };
    m.msg_iov = v; m.msg_iovlen = (size_t)bufs_in(a[1], a[2], v);
    m.msg_name = &ss; m.msg_namelen = sizeof ss;
    ssize_t r = recvmsg((int)a[0], &m, 0);
    if (r < 0) return fail();
    if (m.msg_flags & MSG_TRUNC) { set_err(10040); return SOCK_ERR; }
    addr_out(a[5], a[6], &ss, m.msg_namelen);
    if (a[3]) *(uint32_t *)P(a[3]) = (uint32_t)r;
    if (a[4]) *(uint32_t *)P(a[4]) = 0;
    return 0;
}
SFN(w_WSAIoctl)
{
    if (a[1] == 0x9800000cu) return 0;                      /* "no reset errors on UDP": already how it behaves here */
    set_err(10045);
    return SOCK_ERR;
}
SFN(w_ioctlsocket)
{
    int fd = (int)a[0]; uint32_t *arg = P(a[2]);
    if (a[1] == 0x8004667eu) {                              /* FIONBIO */
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl < 0) return fail();
        return done(fcntl(fd, F_SETFL, *arg ? fl | O_NONBLOCK : fl & ~O_NONBLOCK));
    }
    if (a[1] == 0x4004667fu) { int n = 0; if (ioctl(fd, FIONREAD, &n) < 0) return fail(); *arg = (uint32_t)n; return 0; }
    set_err(10022);
    return SOCK_ERR;
}
/* Option names: returns 0 for options that have no meaning here and are accepted silently. */
static int option_in(uint32_t level, uint32_t name, int *hl, int *hn, int *is_time)
{
    *is_time = 0;
    if (level == 0xffff) {
        *hl = SOL_SOCKET;
        switch (name) {
        case 4: *hn = SO_REUSEADDR; return 1; case 8: *hn = SO_KEEPALIVE; return 1; case 0x20: *hn = SO_BROADCAST; return 1;
        case 0x1001: *hn = SO_SNDBUF; return 1; case 0x1002: *hn = SO_RCVBUF; return 1;
        case 0x1005: *hn = SO_SNDTIMEO; *is_time = 1; return 1; case 0x1006: *hn = SO_RCVTIMEO; *is_time = 1; return 1;
        case 0x1007: *hn = SO_ERROR; return 1; case 0x1008: *hn = SO_TYPE; return 1;
        }
    } else if (level == 6 && name == 1) { *hl = IPPROTO_TCP; *hn = TCP_NODELAY; return 1; }
    else if (level == 0 && name == 4) { *hl = IPPROTO_IP; *hn = IP_TTL; return 1; }
    else if (level == 41 && name == 27) { *hl = IPPROTO_IPV6; *hn = IPV6_V6ONLY; return 1; }
    return 0;
}
SFN(w_setsockopt)
{
    int hl, hn, is_time;
    if (!option_in(a[1], a[2], &hl, &hn, &is_time)) return 0;
    if (is_time) { uint32_t ms = *(uint32_t *)P(a[3]); struct timeval tv = { ms / 1000, (ms % 1000) * 1000 }; return done(setsockopt((int)a[0], hl, hn, &tv, sizeof tv)); }
    int v = 0; memcpy(&v, P(a[3]), a[4] < 4 ? a[4] : 4);
    return done(setsockopt((int)a[0], hl, hn, &v, sizeof v));
}
SFN(w_getsockopt)
{
    int hl, hn, is_time, v = 0; socklen_t n = sizeof v;
    if (!option_in(a[1], a[2], &hl, &hn, &is_time) || is_time) { memset(P(a[3]), 0, *(uint32_t *)P(a[4])); return 0; }
    if (getsockopt((int)a[0], hl, hn, &v, &n) < 0) return fail();
    if (hn == SO_ERROR && hl == SOL_SOCKET && v) v = (int)wsa_error(v);
    if (hl == SOL_SOCKET && (hn == SO_SNDBUF || hn == SO_RCVBUF)) v /= 2;      /* Linux reports double */
    memcpy(P(a[3]), &v, 4); *(uint32_t *)P(a[4]) = 4;
    return 0;
}
SFN(w_getsockname)
{
    struct sockaddr_storage ss; socklen_t n = sizeof ss;
    if (getsockname((int)a[0], (struct sockaddr *)&ss, &n) < 0) return fail();
    addr_out(a[1], a[2], &ss, n);
    return 0;
}
SFN(w_shutdown) { return done(shutdown((int)a[0], (int)a[1])); }
/* fd_set here is { count, sockets[64] }. */
static int set_in(uint32_t g, fd_set *s, int *max)
{
    FD_ZERO(s);
    if (!g) return 0;
    const uint32_t *w = P(g);
    for (uint32_t i = 0; i < w[0] && i < 64; i++) if (w[1 + i] < FD_SETSIZE) { FD_SET((int)w[1 + i], s); if ((int)w[1 + i] > *max) *max = (int)w[1 + i]; }
    return 1;
}
static void set_out(uint32_t g, const fd_set *s)
{
    if (!g) return;
    uint32_t *w = P(g), n = 0, count = w[0] < 64 ? w[0] : 64;
    for (uint32_t i = 0; i < count; i++) if (w[1 + i] < FD_SETSIZE && FD_ISSET((int)w[1 + i], s)) w[1 + n++] = w[1 + i];
    w[0] = n;
}
SFN(w_select)
{
    fd_set r, w, e; int max = -1; struct timeval tv, *tp = NULL;
    int hr = set_in(a[1], &r, &max), hw = set_in(a[2], &w, &max), he = set_in(a[3], &e, &max);
    if (a[4]) { const int32_t *t = P(a[4]); tv.tv_sec = t[0]; tv.tv_usec = t[1]; tp = &tv; }
    int n = select(max + 1, hr ? &r : NULL, hw ? &w : NULL, he ? &e : NULL, tp);
    if (n < 0) return fail();
    set_out(a[1], &r); set_out(a[2], &w); set_out(a[3], &e);
    return (uint32_t)n;
}
SFN(w_FDIsSet) { const uint32_t *w = P(a[1]); for (uint32_t i = 0; i < w[0] && i < 64; i++) if (w[1 + i] == a[0]) return 1; return 0; }
SFN(w_swap32) { return htonl(a[0]); }
SFN(w_swap16) { return htons((uint16_t)a[0]); }
static __thread char *text_buf;
SFN(w_inet_ntoa) { struct in_addr in = { a[0] }; if (!text_buf) text_buf = lalloc(64, 1); inet_ntop(AF_INET, &in, text_buf, 64); return G(text_buf); }
SFN(w_inet_ntop) { if (!inet_ntop(family_in(a[0]), P(a[1]), P(a[2]), a[3])) { fail(); return 0; } return a[2]; }
SFN(w_inet_pton) { int r = inet_pton(family_in(a[0]), P(a[1]), P(a[2])); if (r < 0) { fail(); return SOCK_ERR; } return (uint32_t)r; }
SFN(w_gethostname) { if (gethostname(P(a[0]), a[1]) < 0) return fail(); return 0; }
/* hostent: { name*, aliases**, short type, short length, addr_list** }; rebuilt for each call, per thread. */
static uint32_t hostent_out(const char *name, const uint32_t *addrs, int count)
{
    static __thread uint32_t *block;
    if (!block) block = lalloc(512, 1);
    if (count > 16) count = 16;
    uint32_t *lists = block + 4, *data = block + 4 + 18 + 1; char *text = (char *)(block + 64);
    snprintf(text, 256, "%s", name);
    for (int i = 0; i < count; i++) { data[i] = addrs[i]; lists[i] = G(&data[i]); }
    lists[count] = 0; lists[17] = 0;
    block[0] = G(text); block[1] = G(&lists[17]); block[2] = 2 | 4 << 16; block[3] = G(lists);
    return G(block);
}
SFN(w_gethostbyname)
{
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_STREAM }, *res, *p; uint32_t addrs[16]; int n = 0;
    if (getaddrinfo(P(a[0]), NULL, &hints, &res)) { set_err(11001); return 0; }
    for (p = res; p && n < 16; p = p->ai_next) addrs[n++] = ((struct sockaddr_in *)p->ai_addr)->sin_addr.s_addr;
    freeaddrinfo(res);
    return hostent_out(P(a[0]), addrs, n);
}
SFN(w_gethostbyaddr)
{
    struct sockaddr_in sa = { .sin_family = AF_INET }; char host[256];
    if (a[2] != 2 || a[1] < 4) { set_err(10047); return 0; }
    memcpy(&sa.sin_addr, P(a[0]), 4);
    if (getnameinfo((struct sockaddr *)&sa, sizeof sa, host, sizeof host, NULL, 0, NI_NAMEREQD)) { set_err(11001); return 0; }
    return hostent_out(host, &sa.sin_addr.s_addr, 1);
}
/* addrinfo here: { flags, family, socktype, protocol, addrlen, canonname*, addr*, next* }. */
SFN(w_getaddrinfo)
{
    struct addrinfo hints = { 0 }, *res, *p;
    if (a[2]) { const int32_t *h = P(a[2]); hints.ai_flags = h[0] & 7; hints.ai_family = family_in((uint32_t)h[1]); hints.ai_socktype = h[2]; hints.ai_protocol = h[3]; }
    int r = getaddrinfo(a[0] ? P(a[0]) : NULL, a[1] ? P(a[1]) : NULL, a[2] ? &hints : NULL, &res);
    if (r) { uint32_t e = r == EAI_NONAME ? 11001 : r == EAI_AGAIN ? 11002 : r == EAI_FAMILY ? 10047 : 11003; set_err(e); return e; }
    uint32_t first = 0, *prev = NULL;
    for (p = res; p; p = p->ai_next) {
        uint32_t *g = lalloc(32 + 128 + 256, 1);
        struct sockaddr_storage ss; memset(&ss, 0, sizeof ss); memcpy(&ss, p->ai_addr, p->ai_addrlen);
        if (ss.ss_family == AF_INET6) ss.ss_family = W_AF_INET6;
        memcpy(g + 8, &ss, p->ai_addrlen);
        g[0] = (uint32_t)p->ai_flags; g[1] = p->ai_family == AF_INET6 ? W_AF_INET6 : (uint32_t)p->ai_family;
        g[2] = (uint32_t)p->ai_socktype; g[3] = (uint32_t)p->ai_protocol; g[4] = p->ai_addrlen; g[6] = G(g + 8);
        if (p->ai_canonname) { snprintf((char *)(g + 40), 256, "%s", p->ai_canonname); g[5] = G(g + 40); }
        if (prev) prev[7] = G(g); else first = G(g);
        prev = g;
    }
    freeaddrinfo(res);
    *(uint32_t *)P(a[3]) = first;
    return 0;
}
SFN(w_freeaddrinfo) { for (uint32_t g = a[0]; g;) { uint32_t next = ((uint32_t *)P(g))[7]; lfree(P(g)); g = next; } return 0; }

/* Adapter lists, routing and ping (iphlpapi), and HTTP requests (winhttp) are declined. */
SFN(i_not_supported) { (void)a; return 50; }
SFN(i_invalid) { (void)a; return INVALID; }
SFN(i_one) { (void)a; return 1; }
SFN(h_fail) { (void)a; set_err(12029); return 0; }

#define W "WS2_32.dll"
#define I "IPHLPAPI.DLL"
#define H "WINHTTP.dll"
const struct import_def net_defs[] = {
    {W,"WSAStartup",2,w_WSAStartup}, {W,"WSACleanup",0,w_zero}, {W,"WSAGetLastError",0,w_WSAGetLastError},
    {W,"socket",3,w_socket}, {W,"closesocket",1,w_closesocket}, {W,"bind",3,w_bind}, {W,"connect",3,w_connect},
    {W,"listen",2,w_listen}, {W,"accept",3,w_accept}, {W,"send",4,w_send}, {W,"recv",4,w_recv},
    {W,"sendto",6,w_sendto}, {W,"recvfrom",6,w_recvfrom}, {W,"WSASendTo",9,w_WSASendTo}, {W,"WSARecvFrom",9,w_WSARecvFrom},
    {W,"WSAIoctl",9,w_WSAIoctl}, {W,"ioctlsocket",3,w_ioctlsocket}, {W,"setsockopt",5,w_setsockopt}, {W,"getsockopt",5,w_getsockopt},
    {W,"getsockname",3,w_getsockname}, {W,"shutdown",2,w_shutdown}, {W,"select",5,w_select}, {W,"__WSAFDIsSet",2,w_FDIsSet},
    {W,"htonl",1,w_swap32}, {W,"ntohl",1,w_swap32}, {W,"htons",1,w_swap16}, {W,"ntohs",1,w_swap16},
    {W,"inet_ntoa",1,w_inet_ntoa}, {W,"inet_ntop",4,w_inet_ntop}, {W,"inet_pton",3,w_inet_pton},
    {W,"gethostname",2,w_gethostname}, {W,"gethostbyname",1,w_gethostbyname}, {W,"gethostbyaddr",3,w_gethostbyaddr},
    {W,"getaddrinfo",4,w_getaddrinfo}, {W,"freeaddrinfo",1,w_freeaddrinfo},
    {I,"GetAdaptersAddresses",5,i_not_supported}, {I,"GetBestInterfaceEx",2,i_not_supported},
    {I,"IcmpCreateFile",0,i_invalid}, {I,"IcmpCloseHandle",1,i_one}, {I,"IcmpSendEcho",8,w_zero},
    {H,"WinHttpOpen",5,h_fail}, {H,"WinHttpConnect",4,h_fail}, {H,"WinHttpOpenRequest",7,h_fail}, {H,"WinHttpSendRequest",7,h_fail},
    {H,"WinHttpReceiveResponse",2,h_fail}, {H,"WinHttpQueryHeaders",6,h_fail}, {H,"WinHttpQueryDataAvailable",2,h_fail},
    {H,"WinHttpReadData",4,h_fail}, {H,"WinHttpCloseHandle",1,i_one}, {H,"WinHttpSetTimeouts",5,h_fail}, {H,"WinHttpCrackUrl",4,h_fail},
};
const int net_def_count = sizeof net_defs / sizeof net_defs[0];
