/*
 * sb16.c - Creative Sound Blaster 16 miniport (ISA, port 0x220)
 *
 * 16-bit stereo auto-init DMA over a two-half ring buffer; the card raises an
 * interrupt after each half and a DPC refills the half that just finished.
 */
#include "../../kernel/inc/apex.h"

#define SB_BASE         0x220
#define SB_MIXER_ADDR   (SB_BASE + 0x4)
#define SB_MIXER_DATA   (SB_BASE + 0x5)
#define SB_RESET        (SB_BASE + 0x6)
#define SB_READ         (SB_BASE + 0xA)
#define SB_WRITE        (SB_BASE + 0xC)
#define SB_READ_STATUS  (SB_BASE + 0xE)
#define SB_ACK16        (SB_BASE + 0xF)

#define SB_RATE         44100
#define SB_BLOCK_FRAMES 1024                    /* ~23 ms per block */
#define SB_BLOCKS       4                       /* the DMA ring: 3 blocks (~70 ms) mixed ahead */

static AUD_MINIPORT Sb16Miniport;
static PUCHAR SbBuffer;
static ULONG SbDone;                     /* the block the card just finished */
static ULONG SbIrq = 5, SbDma16 = 5;
static KDPC SbDpc;

static BOOLEAN SbWrite(UCHAR v)
{
    for (int i = 0; i < 100000; i++)
        if (!(READ_PORT_UCHAR(SB_WRITE) & 0x80)) { WRITE_PORT_UCHAR(SB_WRITE, v); return TRUE; }
    return FALSE;
}

static int SbRead(VOID)
{
    for (int i = 0; i < 100000; i++)
        if (READ_PORT_UCHAR(SB_READ_STATUS) & 0x80) return READ_PORT_UCHAR(SB_READ);
    return -1;
}

static BOOLEAN SbReset(VOID)
{
    WRITE_PORT_UCHAR(SB_RESET, 1);
    KeStallExecutionProcessor(10);
    WRITE_PORT_UCHAR(SB_RESET, 0);
    for (int i = 0; i < 100; i++) {
        if (SbRead() == 0xAA) return TRUE;
        KeStallExecutionProcessor(100);
    }
    return FALSE;
}

static UCHAR SbMixerRead(UCHAR r) { WRITE_PORT_UCHAR(SB_MIXER_ADDR, r); return READ_PORT_UCHAR(SB_MIXER_DATA); }
static VOID SbMixerWrite(UCHAR r, UCHAR v) { WRITE_PORT_UCHAR(SB_MIXER_ADDR, r); WRITE_PORT_UCHAR(SB_MIXER_DATA, v); }

static VOID SbFillDpc(PKDPC Dpc, PVOID Ctx, PVOID A1, PVOID A2)
{
    UNREFERENCED_PARAMETER(Dpc); UNREFERENCED_PARAMETER(Ctx);
    UNREFERENCED_PARAMETER(A1); UNREFERENCED_PARAMETER(A2);
    /* the card moved on to the next block; the one it finished plays again after the
       other three, so mix into it now */
    AudMixerRender((PSHORT)(SbBuffer + SbDone * SB_BLOCK_FRAMES * 4), SB_BLOCK_FRAMES);
    SbDone = (SbDone + 1) % SB_BLOCKS;
}

static BOOLEAN SbIsr(PKINTERRUPT Interrupt, PVOID Context)
{
    UNREFERENCED_PARAMETER(Interrupt); UNREFERENCED_PARAMETER(Context);
    UCHAR status = SbMixerRead(0x82);
    if (status & 0x02) {
        (void)READ_PORT_UCHAR(SB_ACK16);
        KeInsertQueueDpc(&SbDpc, NULL, NULL);
        return TRUE;
    }
    if (status & 0x01) {
        (void)READ_PORT_UCHAR(SB_READ_STATUS);   /* 8-bit ack */
        return TRUE;
    }
    return FALSE;
}

static VOID SbProgramDma(ULONG Phys, ULONG Bytes)
{
    static const UCHAR addrPort[4] = { 0, 0xC4, 0xC8, 0xCC };
    static const UCHAR countPort[4] = { 0, 0xC6, 0xCA, 0xCE };
    static const UCHAR pagePort[4] = { 0, 0x8B, 0x89, 0x8A };
    ULONG ch = SbDma16 - 4;
    ULONG words = Bytes / 2;
    WRITE_PORT_UCHAR(0xD4, 0x04 | ch);                 /* mask */
    WRITE_PORT_UCHAR(0xD8, 0x00);                      /* clear flip-flop */
    WRITE_PORT_UCHAR(0xD6, 0x58 | ch);                 /* single, auto-init, memory->device */
    WRITE_PORT_UCHAR(pagePort[ch], (Phys >> 16) & 0xFF);
    WRITE_PORT_UCHAR(addrPort[ch], (Phys >> 1) & 0xFF);
    WRITE_PORT_UCHAR(addrPort[ch], (Phys >> 9) & 0xFF);
    WRITE_PORT_UCHAR(countPort[ch], (words - 1) & 0xFF);
    WRITE_PORT_UCHAR(countPort[ch], ((words - 1) >> 8) & 0xFF);
    WRITE_PORT_UCHAR(0xD4, ch);                        /* unmask */
}

NTSTATUS Sb16DriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    if (AudIsMiniportRegistered())
        return STATUS_NO_SUCH_DEVICE;            /* AC'97 already won */
    if (!SbReset())
        return STATUS_NO_SUCH_DEVICE;
    SbWrite(0xE1);
    int major = SbRead(), minor = SbRead();
    if (major < 4) {
        DbgPrint("Sb16: DSP %d.%d is not a Sound Blaster 16\n", major, minor);
        return STATUS_NO_SUCH_DEVICE;
    }

    UCHAR irqSel = SbMixerRead(0x80), dmaSel = SbMixerRead(0x81);
    if (irqSel & 0x02) SbIrq = 5;
    else if (irqSel & 0x04) SbIrq = 7;
    else if (irqSel & 0x08) SbIrq = 10;
    else if (irqSel & 0x01) SbIrq = 9;
    else { SbIrq = 5; SbMixerWrite(0x80, 0x02); }
    if (dmaSel & 0x20) SbDma16 = 5;
    else if (dmaSel & 0x40) SbDma16 = 6;
    else if (dmaSel & 0x80) SbDma16 = 7;
    else { SbDma16 = 5; SbMixerWrite(0x81, (dmaSel & 0x0F) | 0x20); }

    ULONG bytes = SB_BLOCK_FRAMES * 4 * SB_BLOCKS;
    SbBuffer = MmAllocateContiguousMemorySpecifyCache(bytes, 0, 0x00FFFFFF, 0x20000, MmCached);
    if (!SbBuffer) return STATUS_INSUFFICIENT_RESOURCES;

    strcpy(Sb16Miniport.Name, "Creative Sound Blaster 16");
    Sb16Miniport.SampleRate = SB_RATE;
    if (!NT_SUCCESS(AudRegisterMiniport(&Sb16Miniport)))
        return STATUS_UNSUCCESSFUL;

    KeInitializeDpc(&SbDpc, SbFillDpc, NULL);
    AudMixerRender((PSHORT)SbBuffer, SB_BLOCK_FRAMES * SB_BLOCKS);
    SbDone = 0;
    IoConnectInterrupt(NULL, SbIsr, NULL, SbIrq);

    SbMixerWrite(0x22, 0xFF);                    /* master volume */
    SbMixerWrite(0x04, 0xFF);                    /* voice volume */
    SbWrite(0xD1);                               /* speaker on */
    SbProgramDma((ULONG)MmGetPhysicalAddress(SbBuffer), bytes);
    SbWrite(0x41);                               /* output sample rate */
    SbWrite((SB_RATE >> 8) & 0xFF);
    SbWrite(SB_RATE & 0xFF);
    SbWrite(0xB6);                               /* 16-bit DAC, auto-init, FIFO */
    SbWrite(0x30);                               /* stereo, signed */
    ULONG count = SB_BLOCK_FRAMES * 2 - 1;       /* samples per block (an interrupt each) - 1 */
    SbWrite(count & 0xFF);
    SbWrite((count >> 8) & 0xFF);

    PDEVICE_OBJECT dev;
    if (NT_SUCCESS(IoCreateDevice(Drv, 0, L"\\Device\\Sb16Wave", FILE_DEVICE_SOUND, 0, FALSE, &dev)))
        strcpy(dev->Description, "Creative Sound Blaster 16");
    DbgPrint("Sb16: DSP %d.%02d, IRQ %u, DMA16 %u\n", major, minor, SbIrq, SbDma16);
    return STATUS_SUCCESS;
}
