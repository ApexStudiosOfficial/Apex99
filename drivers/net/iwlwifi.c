/*
 * iwlwifi.c - Intel Wi-Fi cards (Milestone 25): the first stage of a driver.
 *
 *   What it does: finds an Intel wireless card on the PCI bus (Wireless 7260 to Wi-Fi 7 BE200),
 *   names it, wakes its registers to read the hardware revision and whether the radio is
 *   switched off (the "airplane" switch or key), and looks for the card's firmware, which Intel
 *   publishes in the linux-firmware collection (iwlwifi-*.ucode) and which ApexOS may not ship:
 *   it reads C:\ApexOS\Firmware\ and the disc's \APEX\FIRMWARE\, checks the file (the "IWL"
 *   TLV format) and reports its version and sections.
 *
 *   What it doesn't do yet: start the firmware and talk to it (the transport's DMA rings, the
 *   ALIVE handshake, then scanning and joining through the firmware's commands). That part
 *   can't be tried without the card, so it comes after this stage has been run on real
 *   hardware. Until then the network chooser names the card and says what's missing, and the
 *   wireless stack (kernel/net/wlan.c) waits for a WLAN_ADAPTER.
 *
 *   Everything it finds goes to the debug log as "Iwl: ..." lines.
 */
#include "../../kernel/inc/apex.h"

typedef struct { USHORT Device; PCSTR Name; PCSTR Firmware; UCHAR MinApi, MaxApi; } IWL_CARD;

/* the card names Intel uses and the firmware file prefix Linux loads for them (subsystem IDs
   pick between relatives; the first match is close enough to name the card) */
static const IWL_CARD Cards[] = {
    { 0x08B1, "Intel Dual Band Wireless-AC 7260", "iwlwifi-7260-", 17, 17 },
    { 0x08B2, "Intel Dual Band Wireless-AC 7260", "iwlwifi-7260-", 17, 17 },
    { 0x095A, "Intel Dual Band Wireless-AC 7265", "iwlwifi-7265D-", 22, 29 },
    { 0x095B, "Intel Dual Band Wireless-AC 7265", "iwlwifi-7265D-", 22, 29 },
    { 0x3165, "Intel Dual Band Wireless-AC 3165", "iwlwifi-7265D-", 22, 29 },
    { 0x3166, "Intel Dual Band Wireless-AC 3165", "iwlwifi-7265D-", 22, 29 },
    { 0x24FB, "Intel Dual Band Wireless-AC 3168", "iwlwifi-3168-", 22, 29 },
    { 0x24F3, "Intel Dual Band Wireless-AC 8260", "iwlwifi-8000C-", 22, 36 },
    { 0x24F4, "Intel Dual Band Wireless-AC 8260", "iwlwifi-8000C-", 22, 36 },
    { 0x24FD, "Intel Dual Band Wireless-AC 8265", "iwlwifi-8265-", 22, 36 },
    { 0x2526, "Intel Wireless-AC 9260", "iwlwifi-9260-th-b0-jf-b0-", 33, 46 },
    { 0x271B, "Intel Wireless-AC 9162", "iwlwifi-9260-th-b0-jf-b0-", 33, 46 },
    { 0x271C, "Intel Wireless-AC 9560", "iwlwifi-9000-pu-b0-jf-b0-", 33, 46 },
    { 0x30DC, "Intel Wireless-AC 9560", "iwlwifi-9000-pu-b0-jf-b0-", 33, 46 },
    { 0x31DC, "Intel Wireless-AC 9560", "iwlwifi-9000-pu-b0-jf-b0-", 33, 46 },
    { 0x9DF0, "Intel Wireless-AC 9560", "iwlwifi-9000-pu-b0-jf-b0-", 33, 46 },
    { 0xA370, "Intel Wireless-AC 9560", "iwlwifi-9000-pu-b0-jf-b0-", 33, 46 },
    { 0x2723, "Intel Wi-Fi 6 AX200", "iwlwifi-cc-a0-", 46, 77 },
    { 0x02F0, "Intel Wi-Fi 6 AX201", "iwlwifi-QuZ-a0-hr-b0-", 46, 77 },
    { 0x06F0, "Intel Wi-Fi 6 AX201", "iwlwifi-QuZ-a0-hr-b0-", 46, 77 },
    { 0x34F0, "Intel Wi-Fi 6 AX201", "iwlwifi-Qu-b0-hr-b0-", 46, 77 },
    { 0x3DF0, "Intel Wi-Fi 6 AX201", "iwlwifi-Qu-b0-hr-b0-", 46, 77 },
    { 0x43F0, "Intel Wi-Fi 6 AX201", "iwlwifi-Qu-b0-hr-b0-", 46, 77 },
    { 0x4DF0, "Intel Wi-Fi 6 AX201", "iwlwifi-QuZ-a0-hr-b0-", 46, 77 },
    { 0xA0F0, "Intel Wi-Fi 6 AX201", "iwlwifi-QuZ-a0-hr-b0-", 46, 77 },
    { 0x2725, "Intel Wi-Fi 6E AX210", "iwlwifi-ty-a0-gf-a0-", 59, 89 },
    { 0x51F0, "Intel Wi-Fi 6E AX211", "iwlwifi-so-a0-gf-a0-", 64, 89 },
    { 0x51F1, "Intel Wi-Fi 6E AX211", "iwlwifi-so-a0-gf-a0-", 64, 89 },
    { 0x54F0, "Intel Wi-Fi 6E AX211", "iwlwifi-so-a0-gf-a0-", 64, 89 },
    { 0x7A70, "Intel Wi-Fi 6E AX211", "iwlwifi-so-a0-gf-a0-", 64, 89 },
    { 0x7AF0, "Intel Wi-Fi 6E AX211", "iwlwifi-so-a0-gf-a0-", 64, 89 },
    { 0x7E40, "Intel Wi-Fi 6E AX211", "iwlwifi-ma-b0-gf-a0-", 64, 89 },
    { 0x272B, "Intel Wi-Fi 7 BE200", "iwlwifi-gl-c0-fm-c0-", 83, 92 },
};

/* the card's registers (CSR) */
#define CSR_HW_IF_CONFIG   0x000
#define CSR_RESET          0x020
#define CSR_GP_CNTRL       0x024
#define CSR_HW_REV         0x028
#define GP_MAC_CLOCK_READY (1u << 0)
#define GP_INIT_DONE       (1u << 2)
#define GP_MAC_ACCESS_REQ  (1u << 3)
#define GP_HW_RF_KILL_SW   (1u << 27)       /* set: the radio switch is on */

/* the firmware file: a header, then type-length-value records */
#define IWL_TLV_MAGIC      0x0A4C5749       /* "IWL\n" */
#define TLV_SEC_RT         19
#define TLV_SEC_INIT       20
#define TLV_SEC_WOWLAN     21
#define TLV_FW_VERSION     36

static volatile ULONG *Csr;

static ULONG Rd(ULONG Off) { return Csr[Off / 4]; }
static VOID Wr(ULONG Off, ULONG V) { Csr[Off / 4] = V; }

/* look for the firmware, newest API first; returns the pool buffer */
static PUCHAR FindFirmware(const IWL_CARD *c, PCHAR Found, ULONG FoundSize, PULONG Size)
{
    static PCWSTR const dirs[] = { L"C:\\ApexOS\\Firmware\\", L"\\SystemRoot\\FIRMWARE\\" };
    for (int api = c->MaxApi + 3; api >= c->MinApi; api--)               /* a little newer than we know, too */
        for (int d = 0; d < 2; d++) {
            WCHAR path[160];
            CHAR name[64];
            _snprintf(name, sizeof(name), "%s%d.ucode", c->Firmware, api);
            ULONG n = 0;
            for (PCWSTR p = dirs[d]; *p && n < 100; p++) path[n++] = *p;
            for (PCSTR p = name; *p && n < 158; p++) path[n++] = (WCHAR)*p;
            path[n] = 0;
            PVOID data;
            if (NT_SUCCESS(IoReadWholeFile(path, &data, Size))) {
                strncpy(Found, name, FoundSize - 1);
                Found[FoundSize - 1] = 0;
                DbgPrint("Iwl: firmware %S (%u bytes)\n", path, *Size);
                return data;
            }
        }
    return NULL;
}

/* check the file and say what's in it */
static BOOLEAN CheckFirmware(PUCHAR f, ULONG n, PCHAR Version, ULONG VersionSize)
{
    if (n < 88 || *(PULONG)f != 0 || *(PULONG)(f + 4) != IWL_TLV_MAGIC) return FALSE;
    CHAR human[65];
    memcpy(human, f + 8, 64);
    human[64] = 0;
    ULONG ver = *(PULONG)(f + 72);
    _snprintf(Version, VersionSize, "%u.%u.%u", (ver >> 24) & 0xFF, (ver >> 16) & 0xFF, (ver >> 8) & 0xFF);
    ULONG rt = 0, init = 0, wowlan = 0, other = 0;
    for (ULONG p = 88; p + 8 <= n;) {
        ULONG type = *(PULONG)(f + p), len = *(PULONG)(f + p + 4);
        if (p + 8 + len > n) return FALSE;
        if (type == TLV_SEC_RT) rt++;
        else if (type == TLV_SEC_INIT) init++;
        else if (type == TLV_SEC_WOWLAN) wowlan++;
        else if (type == TLV_FW_VERSION && len >= 12) {
            PULONG v = (PULONG)(f + p + 8);
            _snprintf(Version, VersionSize, "%u.%08x.%u", v[0], v[1], v[2]);
        } else other++;
        p += 8 + ((len + 3) & ~3u);
    }
    DbgPrint("Iwl: firmware \"%s\", version %s: %u runtime, %u init, %u WoWLAN sections, %u other records\n",
             human, Version, rt, init, wowlan, other);
    return rt > 0;
}

/* called by the Wlan thread once the disks are up */
VOID IwlProbe(VOID)
{
    static PCI_DEVICE_INFO pci[64];
    ULONG n = HalPciEnumerate(pci, 64);
    for (ULONG i = 0; i < n; i++) {
        PPCI_DEVICE_INFO d = &pci[i];
        if (d->VendorId != 0x8086 || d->ClassCode != 0x02 || d->SubClass != 0x80) continue;   /* Intel, network, "other" */
        const IWL_CARD *c = NULL;
        for (ULONG k = 0; k < ARRAYSIZE(Cards); k++) if (Cards[k].Device == d->DeviceId) c = &Cards[k];
        if (!c) {
            CHAR name[64];
            _snprintf(name, sizeof(name), "Intel wireless adapter (%04X)", d->DeviceId);
            DbgPrint("Iwl: unknown Intel wireless card 8086:%04x\n", d->DeviceId);
            WlanNoteHardware(name, "This Intel card isn't one ApexOS knows yet.");
            return;
        }
        ULONG sub = HalPciReadConfig(d->Bus, d->Device, d->Function, 0x2C);
        DbgPrint("Iwl: %s (8086:%04x, subsystem %04x:%04x, revision %02x) at %u:%u.%u\n", c->Name, d->DeviceId,
                 sub & 0xFFFF, sub >> 16, d->RevisionId, d->Bus, d->Device, d->Function);

        /* its registers: memory BAR 0 (64-bit on these cards) */
        ULONGLONG bar = d->Bar[0] & ~0xFull;
        if ((d->Bar[0] & 6) == 4) bar |= (ULONGLONG)d->Bar[1] << 32;
        BOOLEAN rfOff = FALSE, regs = FALSE;
        ULONG rev = 0;
        if (bar && !(d->Bar[0] & 1) && (sizeof(PVOID) == 8 || bar < 0x100000000ull)) {
            ULONG cmd = HalPciReadConfig(d->Bus, d->Device, d->Function, 0x04);
            HalPciWriteConfig(d->Bus, d->Device, d->Function, 0x04, cmd | 0x6);   /* memory space and bus mastering */
            Csr = MmMapIoSpace((PHYSICAL_ADDRESS)bar, 0x2000, MmNonCached);
            if (Csr) {
                rev = Rd(CSR_HW_REV);
                if (rev != 0xFFFFFFFF) {
                    regs = TRUE;
                    /* ask for the MAC's clock so the switch bit is current, then give it back */
                    Wr(CSR_GP_CNTRL, Rd(CSR_GP_CNTRL) | GP_MAC_ACCESS_REQ);
                    for (int t = 0; t < 100 && !(Rd(CSR_GP_CNTRL) & GP_MAC_CLOCK_READY); t++) KeSleepMs(1);
                    ULONG gp = Rd(CSR_GP_CNTRL);
                    rfOff = !(gp & GP_HW_RF_KILL_SW);
                    Wr(CSR_GP_CNTRL, Rd(CSR_GP_CNTRL) & ~GP_MAC_ACCESS_REQ);
                    DbgPrint("Iwl: hardware revision %08x, GP_CNTRL %08x: the radio switch is %s\n", rev, gp, rfOff ? "off" : "on");
                } else DbgPrint("Iwl: the card's registers read as all ones (asleep or powered off)\n");
            }
        }

        CHAR fw[64], ver[48], note[160];
        ULONG size = 0;
        PUCHAR data = FindFirmware(c, fw, sizeof(fw), &size);
        if (!data) {
            _snprintf(note, sizeof(note), "Its firmware is missing: copy %s<version>.ucode from linux-firmware to C:\\ApexOS\\Firmware.", c->Firmware);
            DbgPrint("Iwl: no firmware (%s%u..%u.ucode) in C:\\ApexOS\\Firmware or \\APEX\\FIRMWARE\n", c->Firmware, c->MinApi, c->MaxApi);
        } else if (!CheckFirmware(data, size, ver, sizeof(ver))) {
            _snprintf(note, sizeof(note), "%s isn't an Intel firmware file (or it's damaged).", fw);
            DbgPrint("Iwl: %s isn't a valid IWL firmware file\n", fw);
        } else if (rfOff) {
            _snprintf(note, sizeof(note), "Wireless is turned off with the computer's switch or key.");
        } else {
            _snprintf(note, sizeof(note), "Found%s, firmware %s ready. ApexOS can't start this chip yet: use a cable for now.",
                      regs ? "" : " (registers unreadable)", ver);
        }
        if (data) ExFreePool(data);
        WlanNoteHardware(c->Name, note);
        return;
    }
}
