/*
 * hda.c - Intel High Definition Audio miniport (PCI class 04, subclass 03): the sound of
 * laptops and desktops since 2004, VirtualBox's "Intel HD Audio" and QEMU's intel-hda.
 *
 *   controller  reset, then commands to the codecs through the CORB (command ring) and their
 *               answers through the RIRB (response ring)
 *   codec       in its audio function group, every output pin that something can be plugged
 *               into (line out, speaker, headphones) is followed through its connections to a
 *               DAC; each widget on the way is powered up, selected and unmuted, the pins are
 *               switched on (EAPD too: laptop speaker amplifiers need it)
 *   stream      output stream 0, 48 kHz 16-bit stereo, a 32-entry buffer descriptor list used
 *               as a ring; like ac97.c, a high-priority pump thread keeps buffers filled ahead of
 *               the DMA position (LPIB), so no interrupts are needed
 */
#include "../../kernel/inc/apex.h"

#define HDA_RATE        48000
#define HDA_ENTRIES     32
#define HDA_FRAMES      512                 /* per buffer: ~10.7 ms */
#define HDA_AHEAD       12                  /* ~128 ms queued ahead */
#define HDA_BUF_BYTES   (HDA_FRAMES * 4)

/* controller registers */
#define GCAP        0x00
#define GCTL        0x08
#define STATESTS    0x0E
#define INTCTL      0x20
#define CORBLBASE   0x40
#define CORBUBASE   0x44
#define CORBWP      0x48
#define CORBRP      0x4A
#define CORBCTL     0x4C
#define CORBSIZE    0x4E
#define RIRBLBASE   0x50
#define RIRBUBASE   0x54
#define RIRBWP      0x58
#define RINTCNT     0x5A
#define RIRBCTL     0x5C
#define RIRBSTS     0x5D
#define RIRBSIZE    0x5E
/* stream descriptor registers, from the stream's base */
#define SD_CTL      0x00
#define SD_STS      0x03
#define SD_LPIB     0x04
#define SD_CBL      0x08
#define SD_LVI      0x0C
#define SD_FMT      0x12
#define SD_BDPL     0x18
#define SD_BDPU     0x1C

/* verbs */
#define V_GET_PARAM     0xF00
#define V_GET_CONN_LIST 0xF02
#define V_SET_CONN_SEL  0x701
#define V_SET_POWER     0x705
#define V_SET_STREAM    0x706
#define V_SET_PIN_CTL   0x707
#define V_SET_EAPD      0x70C
#define V_GET_CONFIG    0xF1C
#define V4_SET_FORMAT   0x2
#define V4_SET_AMP      0x3
/* parameters */
#define P_NODE_COUNT    0x04
#define P_FG_TYPE       0x05
#define P_WIDGET_CAPS   0x09
#define P_PIN_CAPS      0x0C
#define P_IN_AMP_CAPS   0x0D
#define P_CONN_LEN      0x0E
#define P_OUT_AMP_CAPS  0x12

#define W_OUTPUT 0
#define W_INPUT  1
#define W_MIXER  2
#define W_SELECT 3
#define W_PIN    4

typedef struct { ULONG Lo, Hi, Len, Ioc; } HDA_BDL;

static volatile PUCHAR Mmio;
static volatile PULONG Corb;
static volatile PULONGLONG Rirb;
static ULONG CorbEntries, RirbEntries;
static USHORT RirbRead;
static HDA_BDL *Bdl;
static PUCHAR Buffers;
static ULONG Sd;                            /* the output stream's register base */
static ULONG NextFill;
static AUD_MINIPORT HdaMiniport;
static CHAR CodecName[48];

static UCHAR R8(ULONG o) { return *(volatile UCHAR *)(Mmio + o); }
static USHORT R16(ULONG o) { return *(volatile USHORT *)(Mmio + o); }
static ULONG R32(ULONG o) { return *(volatile ULONG *)(Mmio + o); }
static VOID W8(ULONG o, UCHAR v) { *(volatile UCHAR *)(Mmio + o) = v; }
static VOID W16(ULONG o, USHORT v) { *(volatile USHORT *)(Mmio + o) = v; }
static VOID W32(ULONG o, ULONG v) { *(volatile ULONG *)(Mmio + o) = v; }

/* ------------------------------------------------------------ commands */
static BOOLEAN Command(ULONG Verb, PULONG Response)
{
    USHORT wp = (USHORT)((R16(CORBWP) + 1) % CorbEntries);
    Corb[wp] = Verb;
    __asm__ volatile("" ::: "memory");
    W16(CORBWP, wp);
    for (int i = 0; i < 2000; i++) {                 /* up to about 20 ms */
        USHORT rp = R16(RIRBWP) & 0xFF;
        if (rp != RirbRead) {
            RirbRead = (USHORT)((RirbRead + 1) % RirbEntries);
            ULONGLONG r = Rirb[RirbRead];
            W8(RIRBSTS, 0x05);
            if (Response) *Response = (ULONG)r;
            return TRUE;
        }
        KeStallExecutionProcessor(10);
    }
    return FALSE;
}

static ULONG Verb12(ULONG Cad, ULONG Nid, ULONG Verb, ULONG Payload)
{
    ULONG r = 0;
    Command((Cad << 28) | (Nid << 20) | (Verb << 8) | (Payload & 0xFF), &r);
    return r;
}

static ULONG Verb4(ULONG Cad, ULONG Nid, ULONG Verb, ULONG Payload)
{
    ULONG r = 0;
    Command((Cad << 28) | (Nid << 20) | (Verb << 16) | (Payload & 0xFFFF), &r);
    return r;
}

static ULONG Param(ULONG Cad, ULONG Nid, ULONG P) { return Verb12(Cad, Nid, V_GET_PARAM, P); }

/* ------------------------------------------------------------ the codec's widgets */
#define MAX_NODES 128
static ULONG Caps[MAX_NODES], Cfg[MAX_NODES];
static UCHAR Conn[MAX_NODES][16], ConnCount[MAX_NODES];
static ULONG NodeFirst, NodeCount;

static ULONG Type(ULONG Nid) { return (Caps[Nid] >> 20) & 0xF; }

static VOID ReadConnections(ULONG Cad, ULONG Nid)
{
    ULONG len = Param(Cad, Nid, P_CONN_LEN);
    BOOLEAN lng = (len >> 7) & 1;
    ULONG n = MIN(len & 0x7F, 16u);
    ConnCount[Nid] = 0;
    for (ULONG i = 0; i < n; i += lng ? 2 : 4) {
        ULONG e = Verb12(Cad, Nid, V_GET_CONN_LIST, i);
        for (ULONG k = 0; k < (lng ? 2u : 4u) && i + k < n; k++) {
            ULONG v = lng ? (e >> (k * 16)) & 0xFFFF : (e >> (k * 8)) & 0xFF;
            ULONG nid = v & (lng ? 0x7FFF : 0x7F);
            if (nid < MAX_NODES && ConnCount[Nid] < 16) Conn[Nid][ConnCount[Nid]++] = (UCHAR)nid;
        }
    }
}

/* an amplifier on the way: unmuted, at its 0 dB step (or a bit louder on hardware that starts low) */
static VOID Unmute(ULONG Cad, ULONG Nid, BOOLEAN Output, ULONG Index)
{
    ULONG caps = Param(Cad, Nid, Output ? P_OUT_AMP_CAPS : P_IN_AMP_CAPS);
    if (!caps) caps = Param(Cad, 1, Output ? P_OUT_AMP_CAPS : P_IN_AMP_CAPS);   /* the function group's default */
    ULONG offset = caps & 0x7F, steps = (caps >> 8) & 0x7F;
    ULONG gain = MAX(offset, steps * 3 / 4);
    if (gain > steps) gain = steps;
    ULONG payload = (Output ? 0x8000 : 0x4000) | 0x3000 | (Index << 8) | gain;    /* left and right */
    Verb4(Cad, Nid, V4_SET_AMP, payload);
}

/* from a pin (or anything) back to a DAC, depth first; Path gets the nodes, DAC last */
static BOOLEAN FindDac(ULONG Nid, UCHAR *Path, ULONG Depth, ULONG *Len)
{
    if (Depth > 6 || Nid >= MAX_NODES) return FALSE;
    Path[Depth] = (UCHAR)Nid;
    if (Depth && Type(Nid) == W_OUTPUT) { *Len = Depth + 1; return TRUE; }
    for (ULONG i = 0; i < ConnCount[Nid]; i++) {
        ULONG next = Conn[Nid][i];
        ULONG t = Type(next);
        if (t != W_OUTPUT && t != W_MIXER && t != W_SELECT) continue;
        if (FindDac(next, Path, Depth + 1, Len)) return TRUE;
    }
    return FALSE;
}

static ULONG DacStream[MAX_NODES];          /* the DACs set up for the stream */

/* every output pin with something attachable: line out, speaker, headphones (and "other" outputs) */
static ULONG SetUpOutputs(ULONG Cad)
{
    ULONG pins = 0;
    for (ULONG nid = NodeFirst; nid < NodeFirst + NodeCount && nid < MAX_NODES; nid++) {
        if (Type(nid) != W_PIN) continue;
        ULONG cfg = Cfg[nid], conn = cfg >> 30, dev = (cfg >> 20) & 0xF;
        ULONG pcaps = Param(Cad, nid, P_PIN_CAPS);
        if (!(pcaps & 0x10)) continue;                             /* can't output */
        if (conn == 1) continue;                                   /* nothing connected to it */
        if (dev != 0 && dev != 1 && dev != 2 && dev != 0xF && cfg) continue;   /* line out, speaker, HP (or unset) */
        UCHAR path[8];
        ULONG len = 0;
        if (!FindDac(nid, path, 0, &len)) continue;
        /* power up, select, unmute along the way (pin first, DAC last) */
        for (ULONG i = 0; i < len; i++) {
            ULONG n = path[i];
            Verb12(Cad, n, V_SET_POWER, 0);                        /* D0 */
            if (i + 1 < len) {
                ULONG want = path[i + 1], idx = 0;
                for (ULONG k = 0; k < ConnCount[n]; k++) if (Conn[n][k] == want) idx = k;
                if (Type(n) != W_MIXER) Verb12(Cad, n, V_SET_CONN_SEL, idx);
                if (Caps[n] & 0x2) Unmute(Cad, n, FALSE, idx);    /* input amp */
            }
            if (Caps[n] & 0x4) Unmute(Cad, n, TRUE, 0);           /* output amp */
        }
        Verb12(Cad, nid, V_SET_PIN_CTL, dev == 2 ? 0xC0 : 0x40);  /* out enable (+ headphone amp) */
        if (pcaps & 0x10000) Verb12(Cad, nid, V_SET_EAPD, 0x02);  /* external amplifier on */
        DacStream[path[len - 1]] = 1;
        pins++;
        DbgPrint("Hda: pin %u (%s) -> DAC %u (%u widgets)\n", nid, dev == 1 ? "speaker" : dev == 2 ? "headphones" : "line out",
                 path[len - 1], len);
    }
    /* the DACs: the stream (tag 1, channel 0) and its format */
    for (ULONG n = 0; n < MAX_NODES; n++) {
        if (!DacStream[n]) continue;
        Verb12(Cad, n, V_SET_POWER, 0);
        Verb4(Cad, n, V4_SET_FORMAT, 0x0011);                      /* 48 kHz, 16-bit, 2 channels */
        Verb12(Cad, n, V_SET_STREAM, 0x10);
        if (Caps[n] & 0x4) Unmute(Cad, n, TRUE, 0);
    }
    return pins;
}

static BOOLEAN SetUpCodec(ULONG Cad)
{
    ULONG vendor = Param(Cad, 0, 0x00);
    ULONG sub = Param(Cad, 0, P_NODE_COUNT);
    ULONG fgStart = (sub >> 16) & 0xFF, fgCount = sub & 0xFF;
    for (ULONG fg = fgStart; fg < fgStart + fgCount; fg++) {
        if ((Param(Cad, fg, P_FG_TYPE) & 0xFF) != 1) continue;   /* the audio function group */
        Verb12(Cad, fg, V_SET_POWER, 0);
        KeSleepMs(5);
        ULONG nodes = Param(Cad, fg, P_NODE_COUNT);
        NodeFirst = (nodes >> 16) & 0xFF;
        NodeCount = nodes & 0xFF;
        memset(DacStream, 0, sizeof(DacStream));
        for (ULONG n = NodeFirst; n < NodeFirst + NodeCount && n < MAX_NODES; n++) {
            Caps[n] = Param(Cad, n, P_WIDGET_CAPS);
            Cfg[n] = Type(n) == W_PIN ? Verb12(Cad, n, V_GET_CONFIG, 0) : 0;
            ConnCount[n] = 0;
            if (Caps[n] & 0x100) ReadConnections(Cad, n);       /* has a connection list */
        }
        ULONG pins = SetUpOutputs(Cad);
        _snprintf(CodecName, sizeof(CodecName), "codec %04x:%04x", vendor >> 16, vendor & 0xFFFF);
        DbgPrint("Hda: codec %u (%04x:%04x): %u nodes from %u, %u output pins\n", Cad, vendor >> 16, vendor & 0xFFFF,
                 NodeCount, NodeFirst, pins);
        if (pins) return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------ the stream */
static VOID Fill(ULONG Index) { AudMixerRender((PSHORT)(Buffers + Index * HDA_BUF_BYTES), HDA_FRAMES); }

static VOID PumpThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    for (;;) {
        ULONG cur = (R32(Sd + SD_LPIB) / HDA_BUF_BYTES) % HDA_ENTRIES;
        while (((NextFill - cur) & (HDA_ENTRIES - 1)) < HDA_AHEAD) {
            Fill(NextFill);
            NextFill = (NextFill + 1) & (HDA_ENTRIES - 1);
        }
        UCHAR st = R8(Sd + SD_STS);
        if (st & 0x1C) W8(Sd + SD_STS, st & 0x1C);
        KeSleepMs(4);
    }
}

static BOOLEAN ResetController(VOID)
{
    W32(GCTL, R32(GCTL) & ~1u);
    for (int i = 0; i < 100 && (R32(GCTL) & 1); i++) KeSleepMs(1);
    W32(GCTL, R32(GCTL) | 1);
    for (int i = 0; i < 100 && !(R32(GCTL) & 1); i++) KeSleepMs(1);
    if (!(R32(GCTL) & 1)) return FALSE;
    KeSleepMs(2);                                              /* codecs announce themselves (521 us) */
    return TRUE;
}

static ULONG RingEntries(UCHAR SizeReg)
{
    if (SizeReg & 0x40) return 256;
    if (SizeReg & 0x20) return 16;
    return 2;
}

static BOOLEAN SetUpRings(VOID)
{
    PUCHAR mem = MmAllocateContiguousMemorySpecifyCache(4096, 0, 0xFFFFFFFFull, 0, MmNonCached);
    if (!mem) return FALSE;
    memset(mem, 0, 4096);
    Corb = (PULONG)mem;
    Rirb = (PULONGLONG)(mem + 2048);
    /* stop both, size, base, reset the pointers, start */
    W8(CORBCTL, 0);
    W8(RIRBCTL, 0);
    for (int i = 0; i < 50 && ((R8(CORBCTL) & 2) || (R8(RIRBCTL) & 2)); i++) KeSleepMs(1);
    UCHAR cs = R8(CORBSIZE), rs = R8(RIRBSIZE);
    CorbEntries = RingEntries(cs);
    RirbEntries = RingEntries(rs);
    W8(CORBSIZE, (cs & ~3) | (CorbEntries == 256 ? 2 : CorbEntries == 16 ? 1 : 0));
    W8(RIRBSIZE, (rs & ~3) | (RirbEntries == 256 ? 2 : RirbEntries == 16 ? 1 : 0));
    ULONGLONG pc = MmGetPhysicalAddress((PVOID)Corb), pr = MmGetPhysicalAddress((PVOID)Rirb);
    W32(CORBLBASE, (ULONG)pc); W32(CORBUBASE, (ULONG)(pc >> 32));
    W32(RIRBLBASE, (ULONG)pr); W32(RIRBUBASE, (ULONG)(pr >> 32));
    /* CORB read pointer reset: set bit 15, wait for it, clear it, wait for it to clear */
    W16(CORBRP, 0x8000);
    for (int i = 0; i < 50 && !(R16(CORBRP) & 0x8000); i++) KeStallExecutionProcessor(20);
    W16(CORBRP, 0);
    for (int i = 0; i < 50 && (R16(CORBRP) & 0x8000); i++) KeStallExecutionProcessor(20);
    W16(CORBWP, 0);
    W16(RIRBWP, 0x8000);
    RirbRead = 0;
    W16(RINTCNT, 0xFF);
    W8(CORBCTL, 2);
    W8(RIRBCTL, 3);                                            /* DMA on, response-count status on (INTCTL keeps the IRQ off) */
    for (int i = 0; i < 50 && !(R8(CORBCTL) & 2); i++) KeSleepMs(1);
    return TRUE;
}

static BOOLEAN SetUpStream(VOID)
{
    ULONG iss = (R16(GCAP) >> 8) & 0xF;
    Sd = 0x80 + iss * 0x20;                                    /* the first output stream */
    PUCHAR mem = MmAllocateContiguousMemorySpecifyCache(HDA_ENTRIES * sizeof(HDA_BDL) + HDA_ENTRIES * HDA_BUF_BYTES, 0, 0xFFFFFFFFull, 0, MmCached);
    if (!mem) return FALSE;
    Bdl = (HDA_BDL *)mem;
    Buffers = mem + 4096;                                      /* the BDL fits in the first page (it must be 128-byte aligned) */
    memset(mem, 0, 4096 + HDA_ENTRIES * HDA_BUF_BYTES);
    for (ULONG i = 0; i < HDA_ENTRIES; i++) {
        ULONGLONG p = MmGetPhysicalAddress(Buffers + i * HDA_BUF_BYTES);
        Bdl[i].Lo = (ULONG)p;
        Bdl[i].Hi = (ULONG)(p >> 32);
        Bdl[i].Len = HDA_BUF_BYTES;
        Bdl[i].Ioc = 0;
    }
    /* reset the stream, then set it up: tag 1, the format, the ring */
    W8(Sd + SD_CTL, R8(Sd + SD_CTL) | 1);
    for (int i = 0; i < 50 && !(R8(Sd + SD_CTL) & 1); i++) KeStallExecutionProcessor(20);
    W8(Sd + SD_CTL, R8(Sd + SD_CTL) & ~1);
    for (int i = 0; i < 50 && (R8(Sd + SD_CTL) & 1); i++) KeStallExecutionProcessor(20);
    ULONGLONG pb = MmGetPhysicalAddress(Bdl);
    W32(Sd + SD_BDPL, (ULONG)pb);
    W32(Sd + SD_BDPU, (ULONG)(pb >> 32));
    W32(Sd + SD_CBL, HDA_ENTRIES * HDA_BUF_BYTES);
    W16(Sd + SD_LVI, HDA_ENTRIES - 1);
    W16(Sd + SD_FMT, 0x0011);
    W8(Sd + SD_CTL + 2, (UCHAR)((R8(Sd + SD_CTL + 2) & 0x0F) | (1 << 4)));   /* stream tag 1 */
    for (NextFill = 0; NextFill < HDA_AHEAD; NextFill++) Fill(NextFill);
    W8(Sd + SD_CTL, R8(Sd + SD_CTL) | 2);                     /* run */
    return TRUE;
}

NTSTATUS HdaDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    extern PCI_DEVICE_INFO PciDevices[];
    extern ULONG PciDeviceCount;
    PPCI_DEVICE_INFO pci = NULL;
    for (ULONG i = 0; i < PciDeviceCount && !pci; i++)
        if (PciDevices[i].ClassCode == 0x04 && PciDevices[i].SubClass == 0x03 && !(PciDevices[i].Bar[0] & 1)) pci = &PciDevices[i];
    if (!pci) return STATUS_NO_SUCH_DEVICE;
    if (AudIsMiniportRegistered()) return STATUS_OBJECT_NAME_COLLISION;
    ULONGLONG phys = pci->Bar[0] & ~0xFull;
    if (((pci->Bar[0] >> 1) & 3) == 2) phys |= (ULONGLONG)pci->Bar[1] << 32;    /* 64-bit BAR */
    if (!phys) return STATUS_NO_SUCH_DEVICE;
    HalPciEnableBusMaster(pci);
    Mmio = MmMapIoSpace(phys, 0x4000, MmNonCached);
    if (!Mmio) return STATUS_INSUFFICIENT_RESOURCES;
    if (!ResetController()) { DbgPrint("Hda: the controller didn't come out of reset\n"); return STATUS_DEVICE_NOT_READY; }
    W32(INTCTL, 0);                                            /* no interrupts: the pump polls */
    USHORT codecs = R16(STATESTS);
    if (!codecs) { KeSleepMs(20); codecs = R16(STATESTS); }
    W16(STATESTS, codecs);
    if (!SetUpRings()) return STATUS_INSUFFICIENT_RESOURCES;
    BOOLEAN ok = FALSE;
    for (ULONG cad = 0; cad < 15 && !ok; cad++) if (codecs & (1u << cad)) ok = SetUpCodec(cad);
    if (!ok) { DbgPrint("Hda: no codec with an output (codecs %04x)\n", codecs); return STATUS_NO_SUCH_DEVICE; }
    if (!SetUpStream()) return STATUS_INSUFFICIENT_RESOURCES;

    _snprintf(HdaMiniport.Name, sizeof(HdaMiniport.Name), "Intel High Definition Audio");
    HdaMiniport.SampleRate = HDA_RATE;
    if (!NT_SUCCESS(AudRegisterMiniport(&HdaMiniport))) return STATUS_UNSUCCESSFUL;
    PDEVICE_OBJECT dev;
    if (NT_SUCCESS(IoCreateDevice(Drv, 0, L"\\Device\\HdaWave", FILE_DEVICE_SOUND, 0, FALSE, &dev)))
        _snprintf(dev->Description, sizeof(dev->Description), "High Definition Audio (%s)", CodecName);
    DbgPrint("Hda: %04x:%04x at %llx, %u output stream(s), stream registers at %x\n", pci->VendorId, pci->DeviceId,
             phys, (R16(GCAP) >> 12) & 0xF, Sd);
    return PsCreateSystemThread(NULL, PumpThread, NULL, 24, "HdaPump");
}
