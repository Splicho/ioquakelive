// SPDX-License-Identifier: GPL-2.0-or-later
// Optional local source-port comparison. All packets go to the already
// established game endpoint. Never edit net_port or restart the network.
#include "pp_portcore.h"

static struct {
    int mode, active, swapped;
    pc_state core;
    struct sockaddr_in peer;
    SOCKET candidates[PC_MAX_CAND], original;
} ppPort;

static void PP_CloseCandidates(void) {
    int i;
    for (i = 0; i < ppPort.core.ncand; ++i) {
        if (ppPort.candidates[i] != INVALID_SOCKET) closesocket(ppPort.candidates[i]);
        ppPort.candidates[i] = INVALID_SOCKET;
    }
}

static void PP_RestorePort(void) {
    if (!ppPort.swapped) return;
    closesocket(ip_socket);
    ip_socket = ppPort.original;
    ppPort.swapped = 0;
}

void NET_PPPortReset(void) {
    if (!ppPort.mode) return;
    PP_CloseCandidates();
    PP_RestorePort();
    ppPort.mode = ppPort.active = 0;
}

void NET_PPPortSnapshot(int serverTime) {
    if (ppPort.active) pc_on_snapshot(&ppPort.core, Sys_Microseconds(), serverTime);
}

static int PP_LocalPort(SOCKET fd) {
    struct sockaddr_in addr;
    socklen_t len = sizeof(addr);
    if (getsockname(fd, (struct sockaddr *)&addr, &len)) return 0;
    return ntohs(addr.sin_port);
}

static void PP_OpenCandidates(netadr_t peer, int mode, int64_t now) {
    static const unsigned short local[] = {27961, 27962, 27963, 40001, 50503, 61234, 0, 0};
    int i, current = PP_LocalPort(ip_socket);
    pc_state *s = &ppPort.core;
    ppPort.mode = mode;
    pc_init(s, NULL, 1000000, (uint32_t)now);
    NetadrToSockadr(&peer, (struct sockaddr *)&ppPort.peer);
    if (!current || !pc_begin(s, ntohl(ppPort.peer.sin_addr.s_addr), ntohs(peer.port), current, now)) return;
    for (i = 0; i < ARRAY_LEN(local); i++) {
        int err, idx;
        SOCKET fd;
        if (local[i] == current) continue;
        fd = NET_IPSocket(net_ip->string, local[i] ? local[i] : PORT_ANY, &err);
        if (fd == INVALID_SOCKET) continue;
#ifndef _WIN32
        if (fd >= FD_SETSIZE) {
            closesocket(fd);
            continue;
        }
#endif
        idx = pc_add_candidate(s, PP_LocalPort(fd), local[i] ? 0 : PC_C_PICKED);
        if (idx < 0) closesocket(fd);
        else ppPort.candidates[idx] = fd;
    }
    if (s->ncand < s->cfg.min_cands) {
        PP_CloseCandidates();
        Com_Printf("++ port check needs more available local ports\n");
        return;
    }
    ppPort.active = 1;
}

// Called at the client service cadence. Only poll candidates with a pending
// reply, and bound the work per tick. No reader thread or global socket locks.
static void PP_ReceiveReplies(int64_t now) {
    pc_state *s = &ppPort.core;
    int i;
    for (i = 0; i < s->ncand; i++) {
        unsigned char buf[64];
        struct sockaddr_in from;
        socklen_t len = sizeof(from);
        int n;
        if (!s->cand[i].out_q || now - s->cand[i].out_q > s->cfg.reply_max_ms * 1000LL) continue;
        n = recvfrom(ppPort.candidates[i], (char *)buf, sizeof(buf), 0, (struct sockaddr *)&from, &len);
        if (n == 9 && len >= sizeof(from) && from.sin_family == AF_INET &&
            from.sin_addr.s_addr == ppPort.peer.sin_addr.s_addr && from.sin_port == ppPort.peer.sin_port &&
            !memcmp(buf, "\xff\xff\xff\xff" "A", 5))
            pc_on_reply(s, i, now);
    }
}

void NET_PPPortFrame(netadr_t peer, int mode) {
    static const char query[] = "\xff\xff\xff\xff" "TSource Engine Query";
    pc_state *s = &ppPort.core;
    int idx, act;
    int64_t now;
    if (!mode && !ppPort.mode) return;
    if (!mode || peer.type != NA_IP || usingSocks || net_socksEnabled->integer ||
        ip_socket == INVALID_SOCKET || Sys_IsLANAddress(peer) || Cvar_VariableIntegerValue("net_strict")) {
        NET_PPPortReset();
        return;
    }
    if (mode != ppPort.mode || peer.port != ppPort.peer.sin_port ||
        memcmp(peer.ip, &ppPort.peer.sin_addr.s_addr, 4)) NET_PPPortReset();
    if (ppPort.mode && !ppPort.active) return;
    now = Sys_Microseconds();
    if (!ppPort.mode) PP_OpenCandidates(peer, mode, now);
    if (!ppPort.active) return;
    if (s->phase == PC_MEASURE) PP_ReceiveReplies(now);
    act = pc_poll(s, now, &idx);
    switch (act) {
    case PC_ACT_SEND:
        sendto(ppPort.candidates[idx], query, sizeof(query), 0,
               (struct sockaddr *)&ppPort.peer, sizeof(ppPort.peer));
        pc_on_send(s, idx, now);
        break;
    case PC_ACT_SWITCH:
        if (mode == 2 && s->chosen >= 0 && s->chosen < s->ncand) {
            ppPort.original = ip_socket;
            ip_socket = ppPort.candidates[s->chosen];
            ppPort.candidates[s->chosen] = INVALID_SOCKET;
            ppPort.swapped = 1;
            pc_switched(s, now);
            Com_Printf("++ trying local UDP port %i\n", s->res.port_to);
        } else {
            Com_Printf("++ suggested local UDP port %i (measure only)\n", s->res.port_to);
            ppPort.active = 0;
        }
        PP_CloseCandidates();
        break;
    case PC_ACT_REVERT:
        PP_RestorePort();
        pc_reverted(s, now);
        Com_Printf("++ restored original UDP port (%s)\n", pc_why_text(s->res.why));
        ppPort.active = 0;
        break;
    case PC_ACT_STOP:
        PP_CloseCandidates();
        Com_Printf("++ port check ended on local UDP port %i (%s)\n", PP_LocalPort(ip_socket), pc_why_text(s->res.why));
        ppPort.active = 0;
        break;
    }
}
