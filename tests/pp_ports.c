// SPDX-License-Identifier: GPL-2.0-or-later
// No real sockets. Exercise the engine adapter against a deterministic peer.
#include "../code/qcommon/q_shared.h"
#include "../code/qcommon/qcommon.h"
#include <assert.h>
#include <stdio.h>
#ifdef _WIN32
#include <winsock2.h>
typedef int socklen_t;
#else
#include <arpa/inet.h>
#include <sys/select.h>
typedef int SOCKET;
#define INVALID_SOCKET (-1)
#endif
static SOCKET ip_socket = 9;
static int usingSocks, strict, sends, opened;
static int64_t now = 100;
static cvar_t cv;
static cvar_t *net_ip = &cv, *net_socksEnabled = &cv;
static int live[32];
static struct sockaddr_in expected;
static void NetadrToSockadr(netadr_t *addr, struct sockaddr *sa) {
    struct sockaddr_in *dst = (struct sockaddr_in*)sa;
    dst->sin_family = AF_INET;
    dst->sin_port = addr->port;
    memcpy(&dst->sin_addr.s_addr, addr->ip, 4);
}
static SOCKET NET_IPSocket(char *name, int port, int *err) {
    int i;
    (void)name; (void)port; (void)err;
    for (i = 10; i < 32; ++i) if (!live[i]) { live[i] = 1; ++opened; return i; }
    return INVALID_SOCKET;
}
static int fake_get(SOCKET fd, struct sockaddr *addr, socklen_t *len) {
    (void)len;
    ((struct sockaddr_in*)addr)->sin_port = htons(40000 + fd);
    return 0;
}
static void fake_close(SOCKET fd) {
    assert(fd >= 10 && fd < 32 && live[fd]);
    live[fd] = 0;
    --opened;
}
static void fake_send(SOCKET fd, const char *data, int n, int flags, struct sockaddr *addr, int len) {
    struct sockaddr_in *dst = (struct sockaddr_in *)addr;
    (void)flags;
    assert(live[fd] && n == 25 && data[4] == 'T' && len == sizeof(expected));
    assert(dst->sin_port == expected.sin_port && dst->sin_addr.s_addr == expected.sin_addr.s_addr);
    ++sends;
}
static int fake_recv(SOCKET fd, char *data, int n, int flags, struct sockaddr *addr, socklen_t *len) {
    (void)fd; (void)data; (void)n; (void)flags; (void)addr; (void)len;
    return -1;
}
qboolean Sys_IsLANAddress(netadr_t a) { return a.ip[0] == 10; }
int Cvar_VariableIntegerValue(const char *name) { (void)name; return strict; }
int64_t Sys_Microseconds(void) { return now; }
void QDECL Com_Printf(const char *fmt, ...) { (void)fmt; }
#define sendto fake_send
#define recvfrom fake_recv
#define getsockname fake_get
#define closesocket fake_close
#include "../code/qcommon/pp_port.h"

int main(void) {
    netadr_t peer = {0};
    int run;
    peer.type = NA_IP;
    peer.ip[0] = 10;
    peer.port = htons(27960);
    NET_PPPortFrame(peer, 2);
    assert(!sends && !opened);
    peer.ip[0] = 203; peer.ip[2] = 113; peer.ip[3] = 9;
    NetadrToSockadr(&peer, (struct sockaddr *)&expected);
    NET_PPPortFrame(peer, 0);
    strict = 1;
    NET_PPPortFrame(peer, 2);
    strict = 0;
    assert(!sends && !opened);
    for (run = 0; run < 3; ++run) {
        int mode = run ? 2 : 1;
        NET_PPPortFrame(peer, mode);
        assert(opened == 8 && sends == run + 1);
        // Exercise successful selection, failed verification and disconnect.
        ppPort.core.chosen = 0;
        ppPort.core.phase = PC_SWITCH;
        NET_PPPortFrame(peer, mode);
        if (!run) {
            assert(ip_socket == 9 && !opened);
        } else {
            assert(ip_socket != 9 && opened == 1);
            if (run == 1) {
                now += 3000000;
                NET_PPPortFrame(peer, mode);
                assert(ip_socket == 9 && !opened);
            }
        }
        NET_PPPortReset();
        assert(ip_socket == 9 && !opened);
    }
    puts("PASS: disabled, LAN, strict, measurement, peer, trial, timeout and disconnect rollback");
    return 0;
}
