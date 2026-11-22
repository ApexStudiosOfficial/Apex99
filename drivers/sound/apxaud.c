/*
 * apxaud.c - ApexOS audio class driver and software mixer (\Device\Wave0)
 *
 * Hardware miniports (AC'97, Sound Blaster 16) register with this driver and
 * pull 16-bit stereo frames from AudMixerRender() at their own sample rate.
 * Up to 8 sounds play at once; each is resampled with linear interpolation.
 */
#include "../../kernel/inc/apex.h"

#define AUD_MAX_VOICES 8
#define AUD_FEEDER_PRIORITY 11

typedef struct _AUD_VOICE {
    BOOLEAN Active;
    const UCHAR *Data;
    ULONG BitsPerSample;
    ULONG Channels;
    ULONG Frames;
    ULONG Pos;
    ULONG Frac;                 /* 16.16 fractional position */
    ULONG Step;                 /* source frames per output frame, 16.16 */
    LONG Volume;                /* 0..256 */
    ULONG StartTick;
} AUD_VOICE;

static AUD_VOICE AudVoices[AUD_MAX_VOICES];
static AUD_VOICE AudStream;                       /* Media Player's voice */
static BOOLEAN AudStreamPaused;
static ULONG AudStreamRate;
static SHORT AudTap[AUD_TAP];
static ULONG AudTapPos;
static AUD_MINIPORT *AudMiniport;
static ULONG AudMasterVolume = 230;
static ULONG AudBuffersRendered;

BOOLEAN AudIsMiniportRegistered(VOID) { return AudMiniport != NULL; }

NTSTATUS AudRegisterMiniport(AUD_MINIPORT *Miniport)
{
    if (AudMiniport) return STATUS_OBJECT_NAME_COLLISION;
    AudMiniport = Miniport;
    DbgPrint("ApxAudio: using %s at %u Hz\n", Miniport->Name, Miniport->SampleRate);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ app streams
   Programs (games, emulators) push 16-bit stereo PCM at their own rate; the mixer
   resamples it to the hardware's. */
#define AUD_APP_STREAMS 16
#define AUD_APP_FRAMES  131072                      /* ring size, in stereo frames: ~3 s at 44.1 kHz (a game's music comes a second at a time) */
typedef struct _AUD_APP_STREAM {
    BOOLEAN Used;
    ULONG Rate;
    PSHORT Ring;                                    /* stereo frames */
    ULONG Head, Tail;                               /* Tail: next frame to play; Head: next to write */
    ULONG Frac, Step;
    LONG Volume;
    SHORT Last[2];
    ULONG Pid;                                      /* the POSIX process that owns it */
    BOOLEAN WasPlaying;
    ULONG Underruns;                                /* times it ran dry while playing */
} AUD_APP_STREAM;
static AUD_APP_STREAM AudApp[AUD_APP_STREAMS];
static volatile ULONG AudUnderrunReport;            /* a stream (+1) whose underruns are worth logging */

static ULONG AudAppQueued(AUD_APP_STREAM *a) { return (a->Head - a->Tail) & (AUD_APP_FRAMES - 1); }

LONG AudStreamOpen(ULONG Rate, ULONG Channels)
{
    UNREFERENCED_PARAMETER(Channels);
    if (!Rate || Rate > 192000) return -1;
    for (int i = 0; i < AUD_APP_STREAMS; i++) {
        AUD_APP_STREAM *a = &AudApp[i];
        if (a->Used) continue;
        PSHORT ring = ExAllocatePoolZero(NonPagedPool, AUD_APP_FRAMES * 4, 'pApA');
        if (!ring) return -1;
        ULONG f = KiDisableInterrupts();
        a->Ring = ring;
        a->Rate = Rate;
        a->Head = a->Tail = a->Frac = 0;
        a->Step = (ULONG)(((ULONGLONG)Rate << 16) / (AudMiniport ? AudMiniport->SampleRate : 44100));
        a->Volume = 256;
        a->Last[0] = a->Last[1] = 0;
        a->WasPlaying = FALSE;
        a->Underruns = 0;
        a->Pid = PxCurrentProcessId();
        a->Used = TRUE;
        KiRestoreInterrupts(f);
        DbgPrint("ApxAudio: stream %d opened at %u Hz\n", i, Rate);
        return i;
    }
    return -1;
}

/* Frames are 16-bit; Channels 1 or 2. Blocks while the ring is full unless NoWait.
   Returns how many frames were taken. */
ULONG AudStreamWrite(LONG Stream, const SHORT *Data, ULONG Frames, ULONG Channels, BOOLEAN NoWait)
{
    if (Stream < 0 || Stream >= AUD_APP_STREAMS || !AudApp[Stream].Used) return 0;
    AUD_APP_STREAM *a = &AudApp[Stream];
    /* the thread that feeds the sound card runs above ordinary program threads (like
       Windows' multimedia class scheduler), so a busy game can't starve its own sound */
    PKTHREAD me = KeGetCurrentThread();
    if (me->BasePriority < AUD_FEEDER_PRIORITY) KeSetPriorityThread(me, AUD_FEEDER_PRIORITY);
    if (AudUnderrunReport) {
        ULONG k = AudUnderrunReport - 1;
        AudUnderrunReport = 0;
        DbgPrint("ApxAudio: stream %u ran dry %u times\n", k, AudApp[k].Underruns);
    }
    ULONG done = 0;
    ULONG lastTail = a->Tail, stalled = 0;
    while (done < Frames) {
        ULONG room = AUD_APP_FRAMES - 1 - AudAppQueued(a);
        if (!room) {
            if (NoWait || !AudMiniport) break;
            /* Milestone 33: never wait for a program that is ending (its music thread used to sit
               here, so the program never finished and its window stayed), nor on a sound card that
               has stopped taking sound (two seconds with no progress) */
            if (a->Pid && !PxIsProcessRunning(a->Pid)) break;
            if (a->Tail != lastTail) { lastTail = a->Tail; stalled = 0; }
            else if ((stalled += 5) >= 2000) break;
            KeSleepMs(5);
            continue;
        }
        ULONG n = MIN(room, Frames - done);
        for (ULONG i = 0; i < n; i++) {
            const SHORT *src = Data + (done + i) * Channels;
            ULONG at = (a->Head + i) & (AUD_APP_FRAMES - 1);
            a->Ring[at * 2] = src[0];
            a->Ring[at * 2 + 1] = Channels > 1 ? src[1] : src[0];
        }
        a->Head = (a->Head + n) & (AUD_APP_FRAMES - 1);
        done += n;
    }
    return done;
}

ULONG AudStreamQueued(LONG Stream)
{
    if (Stream < 0 || Stream >= AUD_APP_STREAMS || !AudApp[Stream].Used) return 0;
    return AudAppQueued(&AudApp[Stream]);
}

ULONG AudStreamOutputRate(VOID) { return AudMiniport ? AudMiniport->SampleRate : 0; }

VOID AudStreamSetVolume(LONG Stream, ULONG Volume)
{
    if (Stream >= 0 && Stream < AUD_APP_STREAMS) AudApp[Stream].Volume = (LONG)MIN(Volume, 256u);
}

VOID AudStreamClose(LONG Stream);
/* a program ended: its streams go too */
static VOID AudProcessEnded(PVOID Ctx, ULONG Pid)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (int i = 0; i < AUD_APP_STREAMS; i++) if (AudApp[i].Used && AudApp[i].Pid == Pid) AudStreamClose(i);
}

VOID AudStreamInitialize(VOID) { PxRegisterExitCallback(AudProcessEnded, NULL); }

VOID AudStreamClose(LONG Stream)
{
    if (Stream < 0 || Stream >= AUD_APP_STREAMS || !AudApp[Stream].Used) return;
    AUD_APP_STREAM *a = &AudApp[Stream];
    DbgPrint("ApxAudio: stream %d closed (%u underruns)\n", Stream, a->Underruns);
    ULONG f = KiDisableInterrupts();
    PSHORT ring = a->Ring;
    a->Used = FALSE;
    a->Ring = NULL;
    KiRestoreInterrupts(f);
    ExFreePool(ring);
}

static inline LONG AudSample(AUD_VOICE *v, ULONG Frame, ULONG Ch)
{
    if (Frame >= v->Frames) Frame = v->Frames - 1;
    if (Ch >= v->Channels) Ch = 0;
    ULONG idx = Frame * v->Channels + Ch;
    if (v->BitsPerSample == 16)
        return ((const SHORT *)v->Data)[idx];
    return ((LONG)v->Data[idx] - 128) << 8;
}

VOID AudMixerRender(PSHORT Stereo, ULONG Frames)
{
    ULONG f = KiDisableInterrupts();
    for (ULONG i = 0; i < Frames; i++) {
        LONG l = 0, r = 0;
        for (int k = 0; k < AUD_MAX_VOICES; k++) {
            AUD_VOICE *v = &AudVoices[k];
            if (!v->Active) continue;
            LONG a0 = AudSample(v, v->Pos, 0), a1 = AudSample(v, v->Pos + 1, 0);
            LONG b0 = AudSample(v, v->Pos, 1), b1 = AudSample(v, v->Pos + 1, 1);
            LONG fr = (LONG)(v->Frac >> 4);                      /* 12-bit fraction */
            LONG sl = a0 + (((a1 - a0) * fr) >> 12);
            LONG sr = b0 + (((b1 - b0) * fr) >> 12);
            l += (sl * v->Volume) >> 8;
            r += (sr * v->Volume) >> 8;
            v->Frac += v->Step;
            v->Pos += v->Frac >> 16;
            v->Frac &= 0xFFFF;
            if (v->Pos >= v->Frames) v->Active = FALSE;
        }
        AUD_VOICE *v = &AudStream;
        if (v->Active && !AudStreamPaused) {
            LONG a0 = AudSample(v, v->Pos, 0), a1 = AudSample(v, v->Pos + 1, 0);
            LONG b0 = AudSample(v, v->Pos, 1), b1 = AudSample(v, v->Pos + 1, 1);
            LONG fr = (LONG)(v->Frac >> 4);
            LONG sl = a0 + (((a1 - a0) * fr) >> 12), sr = b0 + (((b1 - b0) * fr) >> 12);
            AudTap[AudTapPos++ % AUD_TAP] = (SHORT)((sl + sr) / 2);
            l += (sl * v->Volume) >> 8;
            r += (sr * v->Volume) >> 8;
            v->Frac += v->Step;
            v->Pos += v->Frac >> 16;
            v->Frac &= 0xFFFF;
            if (v->Pos >= v->Frames) v->Active = FALSE;
        }
        for (int k = 0; k < AUD_APP_STREAMS; k++) {
            AUD_APP_STREAM *a = &AudApp[k];
            if (!a->Used) continue;
            ULONG q = AudAppQueued(a);
            if (!q) {
                /* ran dry: fade out from the last sample instead of dropping to silence
                   (a sudden step is the click and crackle of an underrun) */
                a->Last[0] = (SHORT)(a->Last[0] * 15 / 16);
                a->Last[1] = (SHORT)(a->Last[1] * 15 / 16);
                l += (a->Last[0] * a->Volume) >> 8;
                r += (a->Last[1] * a->Volume) >> 8;
                if (a->WasPlaying && (++a->Underruns == 1 || a->Underruns == 10 || a->Underruns == 100 || a->Underruns % 1000 == 0))
                    AudUnderrunReport = (ULONG)k + 1;
                a->WasPlaying = FALSE;
                continue;
            }
            a->WasPlaying = TRUE;
            ULONG t0 = a->Tail, t1 = q > 1 ? (a->Tail + 1) & (AUD_APP_FRAMES - 1) : a->Tail;
            LONG fr = (LONG)(a->Frac >> 4);
            LONG sl = a->Ring[t0 * 2] + (((a->Ring[t1 * 2] - a->Ring[t0 * 2]) * fr) >> 12);
            LONG sr = a->Ring[t0 * 2 + 1] + (((a->Ring[t1 * 2 + 1] - a->Ring[t0 * 2 + 1]) * fr) >> 12);
            a->Last[0] = (SHORT)CLAMP(sl, -32768, 32767);
            a->Last[1] = (SHORT)CLAMP(sr, -32768, 32767);
            l += (sl * a->Volume) >> 8;
            r += (sr * a->Volume) >> 8;
            a->Frac += a->Step;
            ULONG adv = MIN(a->Frac >> 16, q);
            a->Tail = (a->Tail + adv) & (AUD_APP_FRAMES - 1);
            a->Frac &= 0xFFFF;
        }
        l = (l * (LONG)AudMasterVolume) >> 8;
        r = (r * (LONG)AudMasterVolume) >> 8;
        Stereo[i * 2 + 0] = (SHORT)CLAMP(l, -32768, 32767);
        Stereo[i * 2 + 1] = (SHORT)CLAMP(r, -32768, 32767);
    }
    AudBuffersRendered++;
    KiRestoreInterrupts(f);
}

/* Parse a RIFF/WAVE image and start a voice (Stream: the media voice, from StartFrame). */
static NTSTATUS AudStartWave(const UCHAR *Wave, ULONG Size, ULONG Volume, BOOLEAN Stream, ULONG StartFrame);
static NTSTATUS AudPlayWave(const UCHAR *Wave, ULONG Size, ULONG Volume) { return AudStartWave(Wave, Size, Volume, FALSE, 0); }

static NTSTATUS AudStartWave(const UCHAR *Wave, ULONG Size, ULONG Volume, BOOLEAN Stream, ULONG StartFrame)
{
    if (!AudMiniport) return STATUS_DEVICE_NOT_READY;
    if (Size < 44 || memcmp(Wave, "RIFF", 4) || memcmp(Wave + 8, "WAVE", 4))
        return STATUS_INVALID_PARAMETER;
    ULONG off = 12, rate = 0, ch = 0, bits = 0, dataLen = 0;
    const UCHAR *data = NULL;
    while (off + 8 <= Size) {
        ULONG len = *(const ULONG *)(Wave + off + 4);
        if (!memcmp(Wave + off, "fmt ", 4) && len >= 16) {
            USHORT fmt = *(const USHORT *)(Wave + off + 8);
            if (fmt != 1) return STATUS_NOT_SUPPORTED;          /* PCM only */
            ch = *(const USHORT *)(Wave + off + 10);
            rate = *(const ULONG *)(Wave + off + 12);
            bits = *(const USHORT *)(Wave + off + 22);
        } else if (!memcmp(Wave + off, "data", 4)) {
            data = Wave + off + 8;
            dataLen = MIN(len, Size - off - 8);
            break;
        }
        off += 8 + ALIGN_UP(len, 2);
    }
    if (!data || !rate || (ch != 1 && ch != 2) || (bits != 8 && bits != 16))
        return STATUS_INVALID_PARAMETER;
    ULONG frames = dataLen / (ch * bits / 8);
    if (!frames) return STATUS_INVALID_PARAMETER;

    ULONG f = KiDisableInterrupts();
    AUD_VOICE *v = NULL;
    if (Stream) {
        v = &AudStream;
        v->Data = data; v->BitsPerSample = bits; v->Channels = ch; v->Frames = frames;
        v->Pos = MIN(StartFrame, frames - 1); v->Frac = 0;
        v->Step = (ULONG)(((ULONGLONG)rate << 16) / AudMiniport->SampleRate);
        v->Volume = (LONG)MIN(Volume, 256u);
        v->StartTick = (ULONG)KeTickCount;
        v->Active = TRUE;
        AudStreamPaused = FALSE;
        AudStreamRate = rate;
        KiRestoreInterrupts(f);
        return STATUS_SUCCESS;
    }
    for (int k = 0; k < AUD_MAX_VOICES; k++)
        if (!AudVoices[k].Active) { v = &AudVoices[k]; break; }
    if (!v) {                                    /* steal the oldest voice */
        v = &AudVoices[0];
        for (int k = 1; k < AUD_MAX_VOICES; k++)
            if (AudVoices[k].StartTick < v->StartTick) v = &AudVoices[k];
    }
    v->Data = data;
    v->BitsPerSample = bits;
    v->Channels = ch;
    v->Frames = frames;
    v->Pos = 0;
    v->Frac = 0;
    v->Step = (ULONG)(((ULONGLONG)rate << 16) / AudMiniport->SampleRate);
    v->Volume = (LONG)MIN(Volume, 256u);
    v->StartTick = (ULONG)KeTickCount;
    v->Active = TRUE;
    KiRestoreInterrupts(f);
    return STATUS_SUCCESS;
}

static NTSTATUS AudDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0;
    if (sp->MajorFunction == IRP_MJ_DEVICE_CONTROL) {
        switch (sp->Parameters.DeviceIoControl.IoControlCode) {
        case IOCTL_AUD_PLAY_WAVE: {
            AUD_PLAY_REQUEST *rq = Irp->SystemBuffer;
            if (!rq || sp->Parameters.DeviceIoControl.InputBufferLength < sizeof(*rq))
                st = STATUS_INVALID_PARAMETER;
            else
                st = AudPlayWave(rq->WaveFile, rq->WaveFileSize, rq->Volume);
            break;
        }
        case IOCTL_AUD_STREAM_START: {
            AUD_STREAM_START *rq = Irp->SystemBuffer;
            if (!rq || sp->Parameters.DeviceIoControl.InputBufferLength < sizeof(*rq)) st = STATUS_INVALID_PARAMETER;
            else st = AudStartWave(rq->WaveFile, rq->WaveFileSize, rq->Volume, TRUE, rq->StartFrame);
            break;
        }
        case IOCTL_AUD_STREAM_CONTROL: {
            AUD_STREAM_CONTROL *rq = Irp->SystemBuffer;
            if (!rq || sp->Parameters.DeviceIoControl.InputBufferLength < sizeof(*rq)) { st = STATUS_INVALID_PARAMETER; break; }
            ULONG f = KiDisableInterrupts();
            switch (rq->Op) {
            case AUD_STREAM_STOP: AudStream.Active = FALSE; break;
            case AUD_STREAM_PAUSE: AudStreamPaused = TRUE; break;
            case AUD_STREAM_RESUME: AudStreamPaused = FALSE; break;
            case AUD_STREAM_SEEK: if (AudStream.Frames) { AudStream.Pos = MIN(rq->Value, AudStream.Frames - 1); AudStream.Frac = 0; } break;
            case AUD_STREAM_VOLUME: AudStream.Volume = (LONG)MIN(rq->Value, 256u); break;
            }
            KiRestoreInterrupts(f);
            break;
        }
        case IOCTL_AUD_STREAM_QUERY: {
            AUD_STREAM_STATUS *o = Irp->UserBuffer;
            if (!o || sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(*o)) { st = STATUS_BUFFER_TOO_SMALL; break; }
            ULONG f = KiDisableInterrupts();
            o->Active = AudStream.Active;
            o->Paused = AudStreamPaused;
            o->Position = AudStream.Pos;
            o->Frames = AudStream.Frames;
            o->Rate = AudStreamRate;
            for (ULONG k = 0; k < AUD_TAP; k++) o->Tap[k] = AudTap[(AudTapPos + k) % AUD_TAP];
            KiRestoreInterrupts(f);
            info = sizeof(*o);
            break;
        }
        case IOCTL_AUD_STOP_ALL: {
            ULONG f = KiDisableInterrupts();
            for (int k = 0; k < AUD_MAX_VOICES; k++) AudVoices[k].Active = FALSE;
            KiRestoreInterrupts(f);
            break;
        }
        case IOCTL_AUD_SET_VOLUME:
            if (Irp->SystemBuffer && sp->Parameters.DeviceIoControl.InputBufferLength >= sizeof(ULONG))
                AudMasterVolume = MIN(*(PULONG)Irp->SystemBuffer, 256u);
            break;
        case IOCTL_AUD_QUERY_INFO: {
            AUD_DEVICE_INFO *di = Irp->UserBuffer;
            if (!di || sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(*di)) {
                st = STATUS_BUFFER_TOO_SMALL;
                break;
            }
            memset(di, 0, sizeof(*di));
            di->Present = AudMiniport != NULL;
            strcpy(di->HardwareName, AudMiniport ? AudMiniport->Name : "No sound device");
            di->SampleRate = AudMiniport ? AudMiniport->SampleRate : 0;
            di->Channels = 2;
            di->MasterVolume = AudMasterVolume;
            for (int k = 0; k < AUD_MAX_VOICES; k++) di->ActiveVoices += AudVoices[k].Active;
            di->BuffersPlayed = AudBuffersRendered;
            info = sizeof(*di);
            break;
        }
        default:
            st = STATUS_INVALID_DEVICE_REQUEST;
        }
    } else if (sp->MajorFunction != IRP_MJ_CREATE && sp->MajorFunction != IRP_MJ_CLOSE) {
        st = STATUS_INVALID_DEVICE_REQUEST;
    }
    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_SOUND_INCREMENT);
    return st;
}

NTSTATUS ApxAudDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    PDEVICE_OBJECT dev;
    NTSTATUS st = IoCreateDevice(Drv, 0, L"\\Device\\Wave0", FILE_DEVICE_SOUND, 0, FALSE, &dev);
    if (!NT_SUCCESS(st)) return st;
    strcpy(dev->Description, "ApexOS wave mixer");
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        Drv->MajorFunction[i] = AudDispatch;
    return STATUS_SUCCESS;
}
