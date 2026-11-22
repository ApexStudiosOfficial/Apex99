/*
 * firewall.c - Apex Firewall (Milestone 38): what other computers may reach.
 *
 * On by default, like Windows Firewall since XP SP2. Checked as packets arrive (with the stack's
 * lock held):
 *   - a TCP SYN to a local port: allowed when a rule allows that port (TCP or both); connections
 *     this computer makes are never blocked, since their packets are replies, not SYNs;
 *   - a UDP datagram: allowed to a port this computer sent from in the last two minutes (DNS,
 *     NTP and DHCP replies), to the DHCP client port, or when a rule allows the port;
 *   - a ping: only when "Answer pings" is on;
 *   - everything from this computer itself (127.x or its own address) always.
 * The rules, the switch and the settings file are the Control Panel's (apexwin/firewall.c).
 */
#include "netp.h"

extern NET_CONFIG NetCfg;

BOOLEAN NetFwEnabled = TRUE;
BOOLEAN NetFwAllowPing;
ULONG NetFwBlocked;
NET_FW_LISTEN_HOOK NetFwListenHook;

static NET_FW_RULE Rules[NET_FW_MAX_RULES];
static ULONG RuleCount;
static struct { USHORT Port; ULONGLONG At; } UdpSent[32];

#define UDP_REPLY_MS 120000

static BOOLEAN FromSelf(ULONG Remote)
{
    if ((Remote >> 24) == 127) return TRUE;
    return NetCfg.Configured && Remote == NetCfg.Address;
}

static NET_FW_RULE *FindRule(USHORT Port, UCHAR Protocol)
{
    for (ULONG i = 0; i < RuleCount; i++)
        if (Rules[i].Port == Port && (Rules[i].Protocol == Protocol || Rules[i].Protocol == 0 || Protocol == 0)) return &Rules[i];
    return NULL;
}

static BOOLEAN Blocked(PCSTR What, ULONG Remote, USHORT Port)
{
    CHAR a[16];
    NetFwBlocked++;
    NetFormatAddress(Remote, a);
    if (NetFwBlocked <= 20 || NetFwBlocked % 100 == 0)          /* the first ones, then now and then */
        DbgPrint("Firewall: blocked %s from %s to port %u (%u so far)\n", What, a, Port, NetFwBlocked);
    return FALSE;
}

BOOLEAN NetFwAllowTcp(ULONG Remote, USHORT LocalPort)
{
    if (!NetFwEnabled || FromSelf(Remote)) return TRUE;
    NET_FW_RULE *r = FindRule(LocalPort, 6);
    if (r && r->Allow) return TRUE;
    return Blocked("a TCP connection", Remote, LocalPort);
}

VOID NetFwUdpSent(USHORT LocalPort)
{
    ULONGLONG now = KeQueryTickCount();
    ULONG oldest = 0;
    for (ULONG i = 0; i < ARRAYSIZE(UdpSent); i++) {
        if (UdpSent[i].Port == LocalPort) { UdpSent[i].At = now; return; }
        if (UdpSent[i].At < UdpSent[oldest].At) oldest = i;
    }
    UdpSent[oldest].Port = LocalPort;
    UdpSent[oldest].At = now;
}

BOOLEAN NetFwAllowUdp(ULONG Remote, USHORT LocalPort)
{
    if (!NetFwEnabled || FromSelf(Remote) || LocalPort == 68) return TRUE;     /* 68: the DHCP client */
    ULONGLONG now = KeQueryTickCount();
    for (ULONG i = 0; i < ARRAYSIZE(UdpSent); i++)
        if (UdpSent[i].Port == LocalPort && UdpSent[i].At && now - UdpSent[i].At < UDP_REPLY_MS) return TRUE;
    NET_FW_RULE *r = FindRule(LocalPort, 17);
    if (r && r->Allow) return TRUE;
    return Blocked("a UDP datagram", Remote, LocalPort);
}

BOOLEAN NetFwAllowPingFrom(ULONG Remote)
{
    if (!NetFwEnabled || NetFwAllowPing || FromSelf(Remote)) return TRUE;
    return Blocked("a ping", Remote, 0);
}

/* a program listens on a port: with no rule for it, the desktop asks whether to allow it */
VOID NetFwListening(UCHAR Protocol, USHORT Port)
{
    if (!NetFwEnabled || FindRule(Port, Protocol)) return;
    if (NetFwListenHook) NetFwListenHook(Protocol, Port);
}

ULONG NetFwRuleCount(VOID) { return RuleCount; }

BOOLEAN NetFwGetRule(ULONG Index, NET_FW_RULE *Out)
{
    if (Index >= RuleCount) return FALSE;
    *Out = Rules[Index];
    return TRUE;
}

BOOLEAN NetFwSetRule(const NET_FW_RULE *Rule)
{
    for (ULONG i = 0; i < RuleCount; i++)
        if (Rules[i].Port == Rule->Port && Rules[i].Protocol == Rule->Protocol) {
            Rules[i] = *Rule;
            Rules[i].Name[sizeof(Rules[i].Name) - 1] = 0;
            return TRUE;
        }
    if (RuleCount >= NET_FW_MAX_RULES) return FALSE;
    Rules[RuleCount] = *Rule;
    Rules[RuleCount].Name[sizeof(Rules[0].Name) - 1] = 0;
    RuleCount++;
    return TRUE;
}

BOOLEAN NetFwRemoveRule(ULONG Index)
{
    if (Index >= RuleCount) return FALSE;
    memmove(&Rules[Index], &Rules[Index + 1], (RuleCount - Index - 1) * sizeof(Rules[0]));
    RuleCount--;
    return TRUE;
}
