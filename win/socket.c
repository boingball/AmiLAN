/* Winsock adapter: the Windows desktop build's (host/socket.c is POSIX's).
 * Handles are kept as int, as the interface has them: Windows guarantees
 * that a handle's value fits in 32 bits. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <string.h>
#include "amilan/socket.h"
#include "amilan/protocol.h"

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR,12)
#endif

int amilan_socket_open(struct amilan_socket_api *api)
{
    WSADATA data;
    api->base = 0;
    if (WSAStartup(MAKEWORD(2, 2), &data)) return 0;   /* counted: one WSACleanup each */
    api->base = api;
    return 1;
}
void amilan_socket_shutdown(struct amilan_socket_api *api)
{
    if (api->base) WSACleanup();
    api->base = 0;
}
void amilan_socket_close(struct amilan_socket_api *api, int fd)
{ if (api->base && fd >= 0) closesocket((SOCKET)fd); }

static int again(void)
{
    int e = WSAGetLastError();
    return e == WSAEWOULDBLOCK || e == WSAEINTR ? AMILAN_AGAIN : -1;
}
static int setup(SOCKET s, int tcp)
{
    u_long nonblocking = 1;
    int n = AMILAN_SOCKET_BUFFER;
    BOOL one = TRUE;
    if (s == INVALID_SOCKET) return -1;
    if (s > 0x7fffffff || ioctlsocket(s, FIONBIO, &nonblocking) ||
        setsockopt(s, SOL_SOCKET, SO_SNDBUF, (const char *)&n, sizeof(n)) ||
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&n, sizeof(n))) { closesocket(s); return -1; }
    /* Small control frames should not wait for a delayed TCP acknowledgement. */
    if (tcp) setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one));
    return (int)s;
}
static struct sockaddr_in address(const uint8_t ip[4], uint16_t port)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a)); a.sin_family = AF_INET; a.sin_port = htons(port);
    if (ip) memcpy(&a.sin_addr, ip, 4);
    return a;
}
int amilan_socket_listen(struct amilan_socket_api *api, uint16_t port)
{
    int fd;
    struct sockaddr_in a = address(0, port);
    if (!api->base) return -1;
    fd = setup(socket(AF_INET, SOCK_STREAM, 0), 1);
    if (fd < 0) return -1;
    /* No SO_REUSEADDR: on Windows that shares a port that is in use, and a
     * port in TIME_WAIT can be bound again without it. */
    if (bind((SOCKET)fd, (struct sockaddr *)&a, sizeof(a)) || listen((SOCKET)fd, AMILAN_CONNECTIONS)) {
        closesocket((SOCKET)fd); return -1;
    }
    return fd;
}
int amilan_socket_accept(struct amilan_socket_api *api, int fd)
{
    SOCKET s;
    if (!api->base) return -1;
    s = accept((SOCKET)fd, 0, 0);
    if (s == INVALID_SOCKET) {
        /* (a caller that gave up before it was accepted is not our failure) */
        return WSAGetLastError() == WSAECONNRESET ? AMILAN_AGAIN : again();
    }
    return setup(s, 1);
}
int amilan_socket_connect(struct amilan_socket_api *api, const uint8_t ip[4], uint16_t port)
{
    int fd;
    struct sockaddr_in a = address(ip, port);
    if (!api->base) return -1;
    fd = setup(socket(AF_INET, SOCK_STREAM, 0), 1);
    if (fd < 0) return -1;
    if (connect((SOCKET)fd, (struct sockaddr *)&a, sizeof(a)) && WSAGetLastError() != WSAEWOULDBLOCK) {
        closesocket((SOCKET)fd); return -1;
    }
    return fd;
}
int amilan_socket_connect_ready(struct amilan_socket_api *api, int fd)
{
    fd_set w, e;
    struct timeval tv = { 0, 0 };
    int n, error = 0, size = sizeof(error);
    if (!api->base || fd < 0) return -1;
    FD_ZERO(&w); FD_ZERO(&e); FD_SET((SOCKET)fd, &w); FD_SET((SOCKET)fd, &e);
    n = select(0, 0, &w, &e, &tv);
    if (n == SOCKET_ERROR) return -1;
    if (!n) return 0;
    /* Windows reports a refused connection as an exception, not writable. */
    if (FD_ISSET((SOCKET)fd, &e)) return -1;
    if (getsockopt((SOCKET)fd, SOL_SOCKET, SO_ERROR, (char *)&error, &size) || error) return -1;
    return 1;
}
int amilan_socket_recv(struct amilan_socket_api *api, int fd, uint8_t *buf, unsigned size)
{
    int n;
    if (!api->base) return -1;
    n = recv((SOCKET)fd, (char *)buf, (int)size, 0);
    return n == SOCKET_ERROR ? again() : n;
}
int amilan_socket_send(struct amilan_socket_api *api, int fd, const uint8_t *buf, unsigned size)
{
    int n;
    if (!api->base) return -1;
    n = send((SOCKET)fd, (const char *)buf, (int)size, 0);
    return n == SOCKET_ERROR ? again() : n;
}
int amilan_socket_udp(struct amilan_socket_api *api, uint16_t port)
{
    int fd;
    BOOL one = TRUE, off = FALSE;
    DWORD got = 0;
    struct sockaddr_in a = address(0, port);
    if (!api->base) return -1;
    fd = setup(socket(AF_INET, SOCK_DGRAM, 0), 0);
    if (fd < 0) return -1;
    /* A machine that answers "no such port" must not fail our next receive. */
    WSAIoctl((SOCKET)fd, SIO_UDP_CONNRESET, &off, sizeof(off), 0, 0, &got, 0, 0);
    if (setsockopt((SOCKET)fd, SOL_SOCKET, SO_BROADCAST, (const char *)&one, sizeof(one)) ||
        bind((SOCKET)fd, (struct sockaddr *)&a, sizeof(a))) { closesocket((SOCKET)fd); return -1; }
    return fd;
}
int amilan_socket_sendto(struct amilan_socket_api *api, int fd, const uint8_t ip[4], uint16_t port, const uint8_t *buf, unsigned size)
{
    struct sockaddr_in a = address(ip, port);
    int n;
    if (!api->base) return -1;
    n = sendto((SOCKET)fd, (const char *)buf, (int)size, 0, (struct sockaddr *)&a, sizeof(a));
    return n == SOCKET_ERROR ? again() : n;
}
int amilan_socket_recvfrom(struct amilan_socket_api *api, int fd, uint8_t ip[4], uint16_t *port, uint8_t *buf, unsigned size)
{
    struct sockaddr_in a;
    int n, len = sizeof(a);
    if (!api->base) return -1;
    memset(&a, 0, sizeof(a));
    n = recvfrom((SOCKET)fd, (char *)buf, (int)size, 0, (struct sockaddr *)&a, &len);
    if (n == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e == WSAECONNRESET || e == WSAENETRESET) return AMILAN_AGAIN;
        /* Longer than the buffer: an error here, where the others return its
         * length. The buffer is a byte longer than any valid datagram, so a
         * full one is refused by the caller. */
        if (e != WSAEMSGSIZE) return again();
        n = (int)size;
    }
    if (a.sin_family != AF_INET) return -1;
    memcpy(ip, &a.sin_addr, 4); *port = ntohs(a.sin_port);
    return n;
}
int amilan_socket_interfaces(struct amilan_socket_api *api, int fd, struct amilan_interface out[AMILAN_INTERFACES])
{
    INTERFACE_INFO list[32];
    DWORD got = 0;
    int i, j, k, n = 0;
    if (!api->base || fd < 0 ||
        WSAIoctl((SOCKET)fd, SIO_GET_INTERFACE_LIST, 0, 0, list, sizeof(list), &got, 0, 0)) return 0;
    for (i = 0; i < (int)(got / sizeof(list[0])) && n < AMILAN_INTERFACES; i++) {
        uint8_t ip[4], mask[4];
        if (!(list[i].iiFlags & IFF_UP) || (list[i].iiFlags & IFF_LOOPBACK) ||
            list[i].iiAddress.Address.sa_family != AF_INET) continue;
        memcpy(ip, &list[i].iiAddress.AddressIn.sin_addr, 4);
        memcpy(mask, &list[i].iiNetmask.AddressIn.sin_addr, 4);
        if (!ip[0] || ip[0] == 127 || ip[0] >= 224) continue;
        for (j = 0; j < n; j++) if (!memcmp(out[j].ip, ip, 4)) break;
        if (j < n) continue;
        memcpy(out[n].ip, ip, 4); memset(out[n].broadcast, 0, 4);
        /* The list's own broadcast address is always 255.255.255.255, which
         * Windows sends out of one adapter only: work out the subnet's. */
        if ((list[i].iiFlags & IFF_BROADCAST) && mask[0])
            for (k = 0; k < 4; k++) out[n].broadcast[k] = (uint8_t)(ip[k] | ~mask[k]);
        n++;
    }
    return n;
}
