/*
 * wlan.c - Wi-Fi: networks, WPA2-Personal and a simulated adapter (Milestone 25; DHCP on the
 * simulated network Milestone 27)
 *
 * The stack, for any wireless adapter that registers (WLAN_ADAPTER):
 *   - scanning, and the list the network chooser shows (signal bars, security, saved or not);
 *   - joining: open networks straight away; WPA2-Personal with the 802.11i 4-way handshake: the
 *     pre-shared key (PBKDF2-HMAC-SHA1 of the password and the network name), the pairwise keys
 *     from the PRF, the MICs (HMAC-SHA1) and the group key unwrapped with AES key wrap; group key
 *     renewals later on. WEP, WPA3 and Enterprise networks are listed but can't be joined yet;
 *   - saved networks in C:\ApexOS\wlan.ini: the name, the key derived from the password (never
 *     the password itself) and whether to connect automatically;
 *   - once joined, net.c moves the traffic to the Wi-Fi adapter if the cable has no address.
 *
 * /WLANSIM (F8: "Start with simulated Wi-Fi") adds a pretend adapter with a few networks in range.
 * Its access point runs the other side of the handshake, with its own copy of the keys (so a
 * wrong password really fails), renews the group key every few minutes and lends 192.168.77.50
 * by DHCP. It goes no further than that: there's no internet behind it.
 */
#include "netp.h"
#include "../../ext/bearssl/bearssl.h"

PCSTR const WlanSecurityNames[5] = { "Open", "WEP", "WPA2-Personal", "WPA3-Personal", "WPA2-Enterprise" };
ULONG WlanGeneration;

#define MAX_NETS      24
#define MAX_PROFILES  16
#define EAPOL_MAX     512
#define HS_TIMEOUT_MS 6000
#define SCAN_EVERY_MS 30000

typedef struct { CHAR Ssid[33]; UCHAR Pmk[32]; BOOLEAN Open, Auto; } WLAN_PROFILE;

static FAST_MUTEX WlanLock;
static KEVENT WlanWake;
static PWLAN_ADAPTER Adapter;
static WLAN_STATE State = WLAN_NO_ADAPTER;
static CHAR HwName[64], HwNote[160];
static WLAN_NETWORK Nets[MAX_NETS], ScanNew[MAX_NETS];
static ULONG NetCount, ScanNewCount;
static BOOLEAN Scanning;
static ULONGLONG LastScan;
static WLAN_PROFILE Profiles[MAX_PROFILES];
static ULONG ProfileCount;
static BOOLEAN ProfilesLoaded;
static NTSTATUS LastError;
static CHAR Message[96];

/* the connection being made or kept */
static struct {
    BOOLEAN Want, Leave;
    WLAN_NETWORK Net;
    UCHAR Pmk[32];
    BOOLEAN Remember;
    UCHAR Aa[6];                    /* the access point */
    UCHAR ANonce[32], SNonce[32];
    UCHAR Ptk[48];                  /* KCK 16, KEK 16, TK 16 */
    ULONGLONG Replay;
    BOOLEAN ReplaySet, PtkSet;
    ULONGLONG Deadline;
} C;

/* EAPOL frames waiting for the Wlan thread */
static struct { UCHAR Data[EAPOL_MAX]; ULONG Length; } RxQ[8];
static ULONG RxHead, RxTail;

static VOID SaveProfiles(VOID);

static VOID SetState(WLAN_STATE S, NTSTATUS Error, PCSTR Why)
{
    State = S;
    if (Error || Why) { LastError = Error; strncpy(Message, Why ? Why : "", sizeof(Message) - 1); }
    WlanGeneration++;
}

/* ------------------------------------------------------------ crypto */
static VOID HmacSha1(const UCHAR *Key, ULONG KeyLength, const VOID *D1, ULONG L1, const VOID *D2, ULONG L2, UCHAR Out[20])
{
    br_hmac_key_context kc;
    br_hmac_context hc;
    br_hmac_key_init(&kc, &br_sha1_vtable, Key, KeyLength);
    br_hmac_init(&hc, &kc, 0);
    if (L1) br_hmac_update(&hc, D1, L1);
    if (L2) br_hmac_update(&hc, D2, L2);
    br_hmac_out(&hc, Out);
}

/* PBKDF2-HMAC-SHA1, 4096 rounds, 32 bytes (IEEE 802.11i H.4) */
VOID WlanPassphraseToPmk(PCSTR Passphrase, PCSTR Ssid, UCHAR Pmk[32])
{
    ULONG pl = (ULONG)strlen(Passphrase), sl = (ULONG)strlen(Ssid);
    for (ULONG block = 1; block <= 2; block++) {
        UCHAR salt[36], u[20], t[20];
        memcpy(salt, Ssid, sl);
        salt[sl] = (UCHAR)(block >> 24); salt[sl + 1] = (UCHAR)(block >> 16); salt[sl + 2] = (UCHAR)(block >> 8); salt[sl + 3] = (UCHAR)block;
        HmacSha1((const UCHAR *)Passphrase, pl, salt, sl + 4, NULL, 0, u);
        memcpy(t, u, 20);
        for (ULONG i = 1; i < 4096; i++) {
            HmacSha1((const UCHAR *)Passphrase, pl, u, 20, NULL, 0, u);
            for (ULONG k = 0; k < 20; k++) t[k] ^= u[k];
        }
        memcpy(Pmk + (block - 1) * 20, t, block == 1 ? 20 : 12);
    }
}

/* the 802.11i PRF: HMAC-SHA1(Key, Label || 0 || Data || i) */
VOID WlanPrf(const UCHAR *Key, ULONG KeyLength, PCSTR Label, const UCHAR *Data, ULONG DataLength, PUCHAR Out, ULONG OutLength)
{
    UCHAR in[128], h[20];
    ULONG ll = (ULONG)strlen(Label);
    if (ll + 1 + DataLength + 1 > sizeof(in)) return;
    memcpy(in, Label, ll);
    in[ll] = 0;
    memcpy(in + ll + 1, Data, DataLength);
    for (ULONG i = 0, done = 0; done < OutLength; i++) {
        in[ll + 1 + DataLength] = (UCHAR)i;
        HmacSha1(Key, KeyLength, in, ll + 2 + DataLength, NULL, 0, h);
        ULONG n = MIN(20u, OutLength - done);
        memcpy(Out + done, h, n);
        done += n;
    }
}

static VOID AesBlock(const UCHAR Key[16], const UCHAR In[16], UCHAR Out[16], BOOLEAN Decrypt)
{
    UCHAR iv[16] = { 0 };
    memcpy(Out, In, 16);
    if (Decrypt) { br_aes_small_cbcdec_keys k; br_aes_small_cbcdec_init(&k, Key, 16); br_aes_small_cbcdec_run(&k, iv, Out, 16); }
    else { br_aes_small_cbcenc_keys k; br_aes_small_cbcenc_init(&k, Key, 16); br_aes_small_cbcenc_run(&k, iv, Out, 16); }
}

/* RFC 3394 AES key wrap with a 128-bit key encryption key; Length (of In) a multiple of 8 */
BOOLEAN WlanAesWrap(const UCHAR *Kek, const UCHAR *In, ULONG Length, PUCHAR Out)
{
    if (Length % 8 || Length < 16 || Length > 256) return FALSE;
    ULONG n = Length / 8;
    UCHAR a[8], b[16];
    memset(a, 0xA6, 8);
    memcpy(Out + 8, In, Length);
    for (ULONG j = 0; j < 6; j++)
        for (ULONG i = 1; i <= n; i++) {
            memcpy(b, a, 8);
            memcpy(b + 8, Out + i * 8, 8);
            AesBlock(Kek, b, b, FALSE);
            ULONG t = n * j + i;
            memcpy(a, b, 8);
            a[7] ^= (UCHAR)t; a[6] ^= (UCHAR)(t >> 8); a[5] ^= (UCHAR)(t >> 16); a[4] ^= (UCHAR)(t >> 24);
            memcpy(Out + i * 8, b + 8, 8);
        }
    memcpy(Out, a, 8);
    return TRUE;
}

BOOLEAN WlanAesUnwrap(const UCHAR *Kek, const UCHAR *In, ULONG Length, PUCHAR Out)
{
    if (Length % 8 || Length < 24 || Length > 264) return FALSE;
    ULONG n = Length / 8 - 1;
    UCHAR a[8], b[16], r[264];
    memcpy(a, In, 8);
    memcpy(r, In + 8, n * 8);
    for (LONG j = 5; j >= 0; j--)
        for (ULONG i = n; i >= 1; i--) {
            ULONG t = n * (ULONG)j + i;
            memcpy(b, a, 8);
            b[7] ^= (UCHAR)t; b[6] ^= (UCHAR)(t >> 8); b[5] ^= (UCHAR)(t >> 16); b[4] ^= (UCHAR)(t >> 24);
            memcpy(b + 8, r + (i - 1) * 8, 8);
            AesBlock(Kek, b, b, TRUE);
            memcpy(a, b, 8);
            memcpy(r + (i - 1) * 8, b + 8, 8);
        }
    for (int k = 0; k < 8; k++) if (a[k] != 0xA6) return FALSE;
    memcpy(Out, r, n * 8);
    return TRUE;
}

static VOID Random(PUCHAR Out, ULONG Length)
{
    UCHAR seed[32], data[16];
    for (int i = 0; i < 8; i++) ((PULONG)seed)[i] = NetRandom() ^ (ULONG)__builtin_ia32_rdtsc();
    ULONGLONG now = KeQueryInterruptTimeNs();
    memcpy(data, &now, 8);
    memcpy(data + 8, Adapter && Adapter->Net ? Adapter->Net->Mac : seed, 6);
    data[14] = data[15] = 0;
    WlanPrf(seed, 32, "ApexOS Wi-Fi nonce", data, 16, Out, Length);
}

static int Cmp(const UCHAR *A, const UCHAR *B, ULONG N) { return memcmp(A, B, N); }

/* PTK = PRF-384(PMK, "Pairwise key expansion", min(AA,SPA) || max(AA,SPA) || min(ANonce,SNonce) || max(...)) */
VOID WlanDerivePtk(const UCHAR Pmk[32], const UCHAR *Aa, const UCHAR *Spa, const UCHAR *ANonce, const UCHAR *SNonce, UCHAR Ptk[48])
{
    UCHAR d[76];
    BOOLEAN a = Cmp(Aa, Spa, 6) < 0, n = Cmp(ANonce, SNonce, 32) < 0;
    memcpy(d, a ? Aa : Spa, 6);
    memcpy(d + 6, a ? Spa : Aa, 6);
    memcpy(d + 12, n ? ANonce : SNonce, 32);
    memcpy(d + 44, n ? SNonce : ANonce, 32);
    WlanPrf(Pmk, 32, "Pairwise key expansion", d, 76, Ptk, 48);
}

/* ------------------------------------------------------------ EAPOL-Key frames (802.11i, descriptor type 2)
   0 version, 1 type 3, 2 length; 4 descriptor 2, 5 key info, 7 key length, 9 replay counter,
   17 nonce, 49 IV, 65 RSC, 73 reserved, 81 MIC, 97 key data length, 99 key data */
#define KI_VERSION   0x0007
#define KI_PAIRWISE  0x0008
#define KI_INSTALL   0x0040
#define KI_ACK       0x0080
#define KI_MIC       0x0100
#define KI_SECURE    0x0200
#define KI_ENCDATA   0x1000
#define EK_HDR       99

static const UCHAR RsnIe[] = { 0x30, 0x14, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04, 0x01, 0x00, 0x00, 0x0F, 0xAC, 0x04,
                               0x01, 0x00, 0x00, 0x0F, 0xAC, 0x02, 0x00, 0x00 };     /* CCMP, CCMP, PSK */

static VOID Mic(const UCHAR Kck[16], PUCHAR Frame, ULONG Length, UCHAR Out[16])
{
    UCHAR h[20], save[16];
    memcpy(save, Frame + 81, 16);
    memset(Frame + 81, 0, 16);
    HmacSha1(Kck, 16, Frame, Length, NULL, 0, h);
    memcpy(Frame + 81, save, 16);
    memcpy(Out, h, 16);
}

/* an EAPOL-Key frame (without the Ethernet header) */
static ULONG BuildKey(PUCHAR F, USHORT Info, ULONGLONG Replay, const UCHAR *Nonce, const UCHAR *Data, ULONG DataLength, const UCHAR *Kck)
{
    memset(F, 0, EK_HDR);
    F[0] = 2; F[1] = 3;
    PUT16(F + 2, (USHORT)(EK_HDR - 4 + DataLength));
    F[4] = 2;
    PUT16(F + 5, Info);
    PUT16(F + 7, (Info & KI_PAIRWISE) ? 16 : 0);
    for (int i = 0; i < 8; i++) F[9 + i] = (UCHAR)(Replay >> (56 - 8 * i));
    if (Nonce) memcpy(F + 17, Nonce, 32);
    PUT16(F + 97, (USHORT)DataLength);
    if (DataLength) memcpy(F + EK_HDR, Data, DataLength);
    if (Kck) Mic(Kck, F, EK_HDR + DataLength, F + 81);
    return EK_HDR + DataLength;
}

static VOID SendEapol(PUCHAR F, ULONG Length)
{
    if (Adapter && Adapter->SendEapol) Adapter->SendEapol(Adapter, F, Length);
}

static BOOLEAN DecryptKeyData(PUCHAR F, ULONG Length, PUCHAR Out, PULONG OutLength)
{
    ULONG dl = GET16(F + 97);
    if (EK_HDR + dl > Length || dl < 24 || dl > 264) return FALSE;
    if (!WlanAesUnwrap(C.Ptk + 16, F + EK_HDR, dl, Out)) return FALSE;
    *OutLength = dl - 8;
    return TRUE;
}

static VOID InstallGtk(const UCHAR *Kd, ULONG Length)
{
    /* the GTK KDE: dd len 00-0f-ac 01 keyid reserved gtk */
    for (ULONG i = 0; i + 2 <= Length;) {
        UCHAR t = Kd[i], l = Kd[i + 1];
        if (i + 2 + l > Length) break;
        if (t == 0xDD && l >= 6 + 16 && Kd[i + 2] == 0x00 && Kd[i + 3] == 0x0F && Kd[i + 4] == 0xAC && Kd[i + 5] == 1) {
            ULONG keyId = Kd[i + 6] & 3, gl = l - 6u;
            if (Adapter && Adapter->SetKey) Adapter->SetKey(Adapter, TRUE, keyId, Kd + i + 8, MIN(gl, 32u));
            return;
        }
        if (t == 0xDD && l == 0) break;
        i += 2 + l;
    }
}

/* the supplicant's side of the handshakes (Wlan thread, WlanLock not held) */
static VOID EapolInput(PUCHAR F, ULONG Length)
{
    if (Length < EK_HDR || F[1] != 3 || F[4] != 2) return;
    USHORT info = GET16(F + 5);
    if ((info & KI_VERSION) != 2) { DbgPrint("Wlan: key descriptor version %u isn't supported\n", info & KI_VERSION); return; }
    ULONGLONG replay = 0;
    for (int i = 0; i < 8; i++) replay = replay << 8 | F[9 + i];
    if (C.ReplaySet && replay <= C.Replay) return;
    if (info & KI_MIC) {
        UCHAR m[16];
        if (!C.PtkSet) return;
        Mic(C.Ptk, F, Length, m);
        if (memcmp(m, F + 81, 16)) { DbgPrint("Wlan: an EAPOL-Key frame with a wrong MIC was dropped\n"); return; }
    }
    C.Replay = replay;
    C.ReplaySet = TRUE;
    UCHAR out[EAPOL_MAX];
    PUCHAR spa = Adapter->Net->Mac;

    if ((info & KI_PAIRWISE) && (info & KI_ACK) && !(info & KI_MIC)) {             /* message 1 */
        memcpy(C.ANonce, F + 17, 32);
        Random(C.SNonce, 32);
        WlanDerivePtk(C.Pmk, C.Aa, spa, C.ANonce, C.SNonce, C.Ptk);
        C.PtkSet = TRUE;
        SetState(WLAN_AUTHENTICATING, 0, NULL);
        ULONG n = BuildKey(out, 2 | KI_PAIRWISE | KI_MIC, replay, C.SNonce, RsnIe, sizeof(RsnIe), C.Ptk);
        SendEapol(out, n);
        C.Deadline = KeQueryTickCount() + HS_TIMEOUT_MS;
    } else if ((info & KI_PAIRWISE) && (info & KI_ACK) && (info & KI_MIC) && (info & KI_INSTALL)) {   /* message 3 */
        if (memcmp(F + 17, C.ANonce, 32)) return;
        UCHAR kd[264];
        ULONG kl = 0;
        if ((info & KI_ENCDATA) && !DecryptKeyData(F, Length, kd, &kl)) { DbgPrint("Wlan: message 3's key data didn't decrypt\n"); return; }
        ULONG n = BuildKey(out, 2 | KI_PAIRWISE | KI_MIC | KI_SECURE, replay, NULL, NULL, 0, C.Ptk);
        SendEapol(out, n);
        if (Adapter->SetKey) Adapter->SetKey(Adapter, FALSE, 0, C.Ptk + 32, 16);
        if (kl) InstallGtk(kd, kl);
        ExAcquireFastMutex(&WlanLock);
        SetState(WLAN_CONNECTED, 0, NULL);
        C.Deadline = 0;
        ExReleaseFastMutex(&WlanLock);
        DbgPrint("Wlan: connected to \"%s\" (WPA2-Personal, keys installed)\n", C.Net.Ssid);
        NetSetWireless(Adapter->Net, TRUE);
        if (C.Remember) {
            ExAcquireFastMutex(&WlanLock);
            WLAN_PROFILE *p = NULL;
            for (ULONG i = 0; i < ProfileCount; i++) if (!strcmp(Profiles[i].Ssid, C.Net.Ssid)) p = &Profiles[i];
            if (!p && ProfileCount < MAX_PROFILES) p = &Profiles[ProfileCount++];
            if (p) { strcpy(p->Ssid, C.Net.Ssid); memcpy(p->Pmk, C.Pmk, 32); p->Open = FALSE; p->Auto = TRUE; }
            ExReleaseFastMutex(&WlanLock);
            SaveProfiles();
        }
    } else if (!(info & KI_PAIRWISE) && (info & KI_ACK) && (info & KI_MIC) && (info & KI_SECURE)) {   /* a group key */
        UCHAR kd[264];
        ULONG kl;
        if (!DecryptKeyData(F, Length, kd, &kl)) return;
        InstallGtk(kd, kl);
        ULONG n = BuildKey(out, 2 | KI_MIC | KI_SECURE, replay, NULL, NULL, 0, C.Ptk);
        SendEapol(out, n);
        DbgPrint("Wlan: new group key\n");
    }
}

/* ------------------------------------------------------------ saved networks (C:\ApexOS\wlan.ini) */
static VOID Hex(const UCHAR *In, ULONG N, PCHAR Out) { static const char d[] = "0123456789abcdef"; for (ULONG i = 0; i < N; i++) { Out[2 * i] = d[In[i] >> 4]; Out[2 * i + 1] = d[In[i] & 15]; } Out[2 * N] = 0; }
static int HexVal(CHAR c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

static VOID SaveProfiles(VOID)
{
    CHAR b[MAX_PROFILES * 120 + 128];
    ULONG n = (ULONG)_snprintf(b, sizeof(b), "; ApexOS Wi-Fi networks: name, pre-shared key (from the password), connect automatically\r\n");
    ExAcquireFastMutex(&WlanLock);
    for (ULONG i = 0; i < ProfileCount; i++) {
        CHAR k[65];
        if (Profiles[i].Open) strcpy(k, "-"); else Hex(Profiles[i].Pmk, 32, k);
        n += (ULONG)_snprintf(b + n, sizeof(b) - n, "%s\t%s\t%u\r\n", Profiles[i].Ssid, k, Profiles[i].Auto ? 1 : 0);
    }
    ExReleaseFastMutex(&WlanLock);
    HANDLE h;
    if (NT_SUCCESS(ZwCreateFile(&h, L"C:\\ApexOS", FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) ZwClose(h);
    IoWriteWholeFile(L"C:\\ApexOS\\wlan.ini", b, n);
}

static VOID LoadProfiles(VOID)
{
    if (ProfilesLoaded) return;
    PCHAR d;
    ULONG size;
    if (!NT_SUCCESS(IoReadWholeFile(L"C:\\ApexOS\\wlan.ini", (PVOID *)&d, &size))) return;   /* not yet: C: may come later */
    ProfilesLoaded = TRUE;
    ExAcquireFastMutex(&WlanLock);
    ProfileCount = 0;
    for (ULONG i = 0; i < size && ProfileCount < MAX_PROFILES;) {
        CHAR line[160];
        ULONG n = 0;
        while (i < size && d[i] != '\r' && d[i] != '\n') { if (n + 1 < sizeof(line)) line[n++] = d[i]; i++; }
        while (i < size && (d[i] == '\r' || d[i] == '\n')) i++;
        line[n] = 0;
        if (line[0] == ';' || !line[0]) continue;
        PCHAR k = strchr(line, '\t'), a = k ? strchr(k + 1, '\t') : NULL;
        if (!k || !a) continue;
        *k++ = 0; *a++ = 0;
        if (strlen(line) > 32) continue;
        WLAN_PROFILE *p = &Profiles[ProfileCount];
        memset(p, 0, sizeof(*p));
        strcpy(p->Ssid, line);
        p->Auto = *a == '1';
        if (!strcmp(k, "-")) p->Open = TRUE;
        else {
            if (strlen(k) != 64) continue;
            BOOLEAN ok = TRUE;
            for (int j = 0; j < 32 && ok; j++) { int hi = HexVal(k[2 * j]), lo = HexVal(k[2 * j + 1]); ok = hi >= 0 && lo >= 0; p->Pmk[j] = (UCHAR)(hi << 4 | lo); }
            if (!ok) continue;
        }
        ProfileCount++;
    }
    ExReleaseFastMutex(&WlanLock);
    ExFreePool(d);
}

static WLAN_PROFILE *FindProfile(PCSTR Ssid)
{
    for (ULONG i = 0; i < ProfileCount; i++) if (!strcmp(Profiles[i].Ssid, Ssid)) return &Profiles[i];
    return NULL;
}

/* ------------------------------------------------------------ what drivers call */
static ULONG BarsFor(LONG Rssi) { return Rssi >= -55 ? 5 : Rssi >= -65 ? 4 : Rssi >= -72 ? 3 : Rssi >= -80 ? 2 : Rssi >= -90 ? 1 : 0; }

NTSTATUS WlanRegisterAdapter(PWLAN_ADAPTER A)
{
    if (Adapter) return STATUS_OBJECT_NAME_COLLISION;
    ExAcquireFastMutex(&WlanLock);
    Adapter = A;
    SetState(WLAN_DISCONNECTED, 0, NULL);
    ExReleaseFastMutex(&WlanLock);
    DbgPrint("Wlan: wireless adapter \"%s\"\n", A->Name);
    KeSetEvent(&WlanWake, 0, FALSE);
    return STATUS_SUCCESS;
}

VOID WlanNoteHardware(PCSTR Name, PCSTR Note)
{
    strncpy(HwName, Name ? Name : "", sizeof(HwName) - 1);
    strncpy(HwNote, Note ? Note : "", sizeof(HwNote) - 1);
    DbgPrint("Wlan: %s: %s\n", HwName, HwNote);
    WlanGeneration++;
}

VOID WlanIndicateScanResult(PWLAN_ADAPTER A, const WLAN_NETWORK *Net)
{
    UNREFERENCED_PARAMETER(A);
    ExAcquireFastMutex(&WlanLock);
    for (ULONG i = 0; i < ScanNewCount; i++)
        if (!strcmp(ScanNew[i].Ssid, Net->Ssid)) { if (Net->Rssi > ScanNew[i].Rssi) ScanNew[i] = *Net; ExReleaseFastMutex(&WlanLock); return; }
    if (ScanNewCount < MAX_NETS) ScanNew[ScanNewCount++] = *Net;
    ExReleaseFastMutex(&WlanLock);
}

VOID WlanIndicateScanDone(PWLAN_ADAPTER A)
{
    UNREFERENCED_PARAMETER(A);
    ExAcquireFastMutex(&WlanLock);
    /* strongest first */
    for (ULONG i = 1; i < ScanNewCount; i++)
        for (ULONG j = i; j > 0 && ScanNew[j].Rssi > ScanNew[j - 1].Rssi; j--) { WLAN_NETWORK t = ScanNew[j]; ScanNew[j] = ScanNew[j - 1]; ScanNew[j - 1] = t; }
    memcpy(Nets, ScanNew, ScanNewCount * sizeof(WLAN_NETWORK));
    NetCount = ScanNewCount;
    for (ULONG i = 0; i < NetCount; i++) { Nets[i].Bars = BarsFor(Nets[i].Rssi); Nets[i].Saved = FindProfile(Nets[i].Ssid) != NULL; }
    ScanNewCount = 0;
    Scanning = FALSE;
    if (State == WLAN_SCANNING) State = WLAN_DISCONNECTED;
    WlanGeneration++;
    ExReleaseFastMutex(&WlanLock);
    KeSetEvent(&WlanWake, 0, FALSE);
}

VOID WlanIndicateAssociated(PWLAN_ADAPTER A, const UCHAR *Bssid)
{
    UNREFERENCED_PARAMETER(A);
    ExAcquireFastMutex(&WlanLock);
    memcpy(C.Aa, Bssid, 6);
    if (C.Net.Security == WLAN_SEC_OPEN) {
        SetState(WLAN_CONNECTED, 0, NULL);
        C.Deadline = 0;
        ExReleaseFastMutex(&WlanLock);
        DbgPrint("Wlan: connected to \"%s\" (open)\n", C.Net.Ssid);
        NetSetWireless(Adapter->Net, TRUE);
        return;
    }
    SetState(WLAN_AUTHENTICATING, 0, NULL);
    C.Deadline = KeQueryTickCount() + HS_TIMEOUT_MS;         /* message 1 should come now */
    ExReleaseFastMutex(&WlanLock);
}

VOID WlanIndicateDisconnected(PWLAN_ADAPTER A)
{
    ExAcquireFastMutex(&WlanLock);
    BOOLEAN was = State == WLAN_CONNECTED;
    if (State >= WLAN_ASSOCIATING) SetState(WLAN_DISCONNECTED, was ? 0 : STATUS_UNSUCCESSFUL, was ? NULL : "The network didn't let ApexOS join.");
    C.PtkSet = C.ReplaySet = FALSE;
    ExReleaseFastMutex(&WlanLock);
    DbgPrint("Wlan: disconnected (reason %u)\n", 0);
    if (was && A && A->Net) NetSetWireless(A->Net, FALSE);
}

VOID WlanIndicateEapol(PWLAN_ADAPTER A, PVOID Frame, ULONG Length)
{
    UNREFERENCED_PARAMETER(A);
    if (Length > EAPOL_MAX || Length < 4) return;
    ExAcquireFastMutex(&WlanLock);
    if (RxHead - RxTail < ARRAYSIZE(RxQ)) {
        memcpy(RxQ[RxHead % ARRAYSIZE(RxQ)].Data, Frame, Length);
        RxQ[RxHead % ARRAYSIZE(RxQ)].Length = Length;
        RxHead++;
    }
    ExReleaseFastMutex(&WlanLock);
    KeSetEvent(&WlanWake, 0, FALSE);
}

/* net.c: an 802.1X frame from a real adapter (with its Ethernet header) */
BOOLEAN WlanEapolFromNet(PVOID Frame, ULONG Length)
{
    if (!Adapter || Length < 18) return FALSE;
    PUCHAR f = Frame;
    ULONG n = 4 + GET16(f + 16);
    if (14 + n > Length) return FALSE;
    WlanIndicateEapol(Adapter, f + 14, n);
    return TRUE;
}

/* ------------------------------------------------------------ what the desktop calls */
VOID WlanQueryStatus(WLAN_STATUS *Out)
{
    memset(Out, 0, sizeof(*Out));
    ExAcquireFastMutex(&WlanLock);
    Out->State = State;
    if (Adapter) { strncpy(Out->AdapterName, Adapter->Name, sizeof(Out->AdapterName) - 1); Out->Simulated = Adapter->Simulated; }
    else strncpy(Out->AdapterName, HwName, sizeof(Out->AdapterName) - 1);
    strncpy(Out->HardwareNote, HwNote, sizeof(Out->HardwareNote) - 1);
    if (State >= WLAN_ASSOCIATING) { strcpy(Out->Ssid, C.Net.Ssid); Out->Bars = BarsFor(C.Net.Rssi); }
    Out->LastError = LastError;
    strcpy(Out->Message, Message);
    ExReleaseFastMutex(&WlanLock);
}

ULONG WlanGetNetworks(WLAN_NETWORK *Out, ULONG Max)
{
    ExAcquireFastMutex(&WlanLock);
    ULONG n = MIN(Max, NetCount);
    memcpy(Out, Nets, n * sizeof(WLAN_NETWORK));
    for (ULONG i = 0; i < n; i++) Out[i].Saved = FindProfile(Out[i].Ssid) != NULL;
    ExReleaseFastMutex(&WlanLock);
    return n;
}

NTSTATUS WlanScan(VOID)
{
    if (!Adapter) return STATUS_NO_SUCH_DEVICE;
    ExAcquireFastMutex(&WlanLock);
    if (Scanning) { ExReleaseFastMutex(&WlanLock); return STATUS_SUCCESS; }
    Scanning = TRUE;
    ScanNewCount = 0;
    LastScan = KeQueryTickCount();
    if (State == WLAN_DISCONNECTED) State = WLAN_SCANNING;
    WlanGeneration++;
    ExReleaseFastMutex(&WlanLock);
    NTSTATUS st = Adapter->Scan ? Adapter->Scan(Adapter) : STATUS_NOT_SUPPORTED;
    if (!NT_SUCCESS(st)) WlanIndicateScanDone(Adapter);
    return st;
}

BOOLEAN WlanHasProfile(PCSTR Ssid)
{
    LoadProfiles();
    ExAcquireFastMutex(&WlanLock);
    BOOLEAN r = FindProfile(Ssid) != NULL;
    ExReleaseFastMutex(&WlanLock);
    return r;
}

NTSTATUS WlanConnect(PCSTR Ssid, PCSTR Passphrase, BOOLEAN Remember)
{
    if (!Adapter) return STATUS_NO_SUCH_DEVICE;
    LoadProfiles();
    WLAN_NETWORK net;
    BOOLEAN found = FALSE;
    ExAcquireFastMutex(&WlanLock);
    for (ULONG i = 0; i < NetCount && !found; i++) if (!strcmp(Nets[i].Ssid, Ssid)) { net = Nets[i]; found = TRUE; }
    ExReleaseFastMutex(&WlanLock);
    if (!found) return STATUS_NOT_FOUND;
    if (net.Security == WLAN_SEC_WEP || net.Security == WLAN_SEC_WPA3 || net.Security == WLAN_SEC_ENTERPRISE) {
        ExAcquireFastMutex(&WlanLock);
        SetState(State, STATUS_NOT_SUPPORTED, "ApexOS can't join this kind of network yet.");
        ExReleaseFastMutex(&WlanLock);
        return STATUS_NOT_SUPPORTED;
    }
    UCHAR pmk[32];
    memset(pmk, 0, sizeof(pmk));
    if (net.Security == WLAN_SEC_WPA2_PSK) {
        if (Passphrase) {
            ULONG l = (ULONG)strlen(Passphrase);
            if (l < 8 || l > 63) return STATUS_WRONG_PASSWORD;
            WlanPassphraseToPmk(Passphrase, Ssid, pmk);        /* 4096 rounds: done here, not under the lock */
        } else {
            ExAcquireFastMutex(&WlanLock);
            WLAN_PROFILE *p = FindProfile(Ssid);
            if (p) memcpy(pmk, p->Pmk, 32);
            ExReleaseFastMutex(&WlanLock);
            if (!p) return STATUS_WRONG_PASSWORD;
        }
    }
    ExAcquireFastMutex(&WlanLock);
    C.Net = net;
    memcpy(C.Pmk, pmk, 32);
    C.Remember = Remember && Passphrase != NULL;
    C.Want = TRUE;
    LastError = 0;
    Message[0] = 0;
    ExReleaseFastMutex(&WlanLock);
    if (Remember && net.Security == WLAN_SEC_OPEN) WlanRememberOpen(Ssid);
    KeSetEvent(&WlanWake, 0, FALSE);
    return STATUS_PENDING;
}

VOID WlanRememberOpen(PCSTR Ssid)
{
    ExAcquireFastMutex(&WlanLock);
    WLAN_PROFILE *p = FindProfile(Ssid);
    if (!p && ProfileCount < MAX_PROFILES) p = &Profiles[ProfileCount++];
    if (p) { memset(p, 0, sizeof(*p)); strncpy(p->Ssid, Ssid, 32); p->Open = TRUE; p->Auto = TRUE; }
    ExReleaseFastMutex(&WlanLock);
    SaveProfiles();
}

VOID WlanForget(PCSTR Ssid)
{
    ExAcquireFastMutex(&WlanLock);
    for (ULONG i = 0; i < ProfileCount; i++)
        if (!strcmp(Profiles[i].Ssid, Ssid)) { memmove(&Profiles[i], &Profiles[i + 1], (ProfileCount - i - 1) * sizeof(WLAN_PROFILE)); ProfileCount--; break; }
    WlanGeneration++;
    ExReleaseFastMutex(&WlanLock);
    SaveProfiles();
}

VOID WlanDisconnect(VOID)
{
    ExAcquireFastMutex(&WlanLock);
    C.Leave = TRUE;
    C.Want = FALSE;
    ExReleaseFastMutex(&WlanLock);
    KeSetEvent(&WlanWake, 0, FALSE);
}

/* ------------------------------------------------------------ the simulated adapter (/WLANSIM)
   An access point per network below: the networks in range, the AP's half of the 4-way handshake
   with its own copy of the PMK, group key renewals and a DHCP server. */
static const struct { PCSTR Ssid; LONG Rssi; UCHAR Channel, Security; PCSTR Key; } SimNets[] = {
    { "ApexNet", -46, 6, WLAN_SEC_WPA2_PSK, "apexos-wifi" },
    { "Coffee Shop Wi-Fi", -64, 1, WLAN_SEC_OPEN, NULL },
    { "Office-Guest", -71, 11, WLAN_SEC_WPA3, NULL },
    { "Neighbour-5G", -83, 36, WLAN_SEC_WPA2_PSK, "not-yours-1" },
    { "OldRouter", -88, 3, WLAN_SEC_WEP, NULL },
};
#define SIM_REKEY_MS (5 * 60000)

static WLAN_ADAPTER SimWlan;
static NET_ADAPTER SimNet;
static struct {
    BOOLEAN ScanPending, Joined, KeysIn;
    int Net;
    ULONGLONG ScanAt, Msg1At, RekeyAt;
    UCHAR Bssid[6], Pmk[32], ANonce[32], Ptk[48], Gtk[16];
    ULONG GtkId;
    ULONGLONG Replay;
    int Step;                       /* 1 message 1 sent, 3 message 3 sent, 4 done, 5 group message sent */
    UCHAR StaTk[16], StaGtk[16];
    UCHAR Out[4][EAPOL_MAX];        /* AP -> station, waiting for the Wlan thread */
    ULONG OutLen[4], OutCount;
    UCHAR Rx[8][600];               /* frames for the IP stack (DHCP replies) */
    ULONG RxLen[8], RxCount;
} Sim;

static VOID SimMac(int Net, UCHAR Out[6]) { Out[0] = 0x02; Out[1] = 0xA9; Out[2] = 0x0E; Out[3] = 0x77; Out[4] = 0x00; Out[5] = (UCHAR)(0x10 + Net); }

static NTSTATUS SimScan(PWLAN_ADAPTER A)
{
    UNREFERENCED_PARAMETER(A);
    Sim.ScanPending = TRUE;
    Sim.ScanAt = KeQueryTickCount() + 700;                   /* the answers take a moment, like a real scan */
    return STATUS_SUCCESS;
}

static NTSTATUS SimJoin(PWLAN_ADAPTER A, const WLAN_NETWORK *Net)
{
    UNREFERENCED_PARAMETER(A);
    for (ULONG i = 0; i < ARRAYSIZE(SimNets); i++)
        if (!strcmp(SimNets[i].Ssid, Net->Ssid)) {
            Sim.Net = (int)i;
            SimMac((int)i, Sim.Bssid);
            Sim.Joined = TRUE;
            Sim.KeysIn = FALSE;
            Sim.Step = 0;
            Sim.Replay = 1;
            if (SimNets[i].Key) WlanPassphraseToPmk(SimNets[i].Key, SimNets[i].Ssid, Sim.Pmk);
            Sim.Msg1At = KeQueryTickCount() + 300;
            return STATUS_SUCCESS;
        }
    return STATUS_NOT_FOUND;
}

static VOID SimLeave(PWLAN_ADAPTER A) { UNREFERENCED_PARAMETER(A); Sim.Joined = FALSE; Sim.KeysIn = FALSE; Sim.Step = 0; }

static NTSTATUS SimSetKey(PWLAN_ADAPTER A, BOOLEAN Group, ULONG KeyIndex, const UCHAR *Key, ULONG KeyLength)
{
    UNREFERENCED_PARAMETER(A);
    BOOLEAN same = KeyLength >= 16 && !memcmp(Key, Group ? Sim.Gtk : Sim.Ptk + 32, 16);
    memcpy(Group ? Sim.StaGtk : Sim.StaTk, Key, 16);
    DbgPrint("WlanSim: %s key %u installed (%s the access point's)\n", Group ? "group" : "pairwise", KeyIndex, same ? "matches" : "DOESN'T match");
    return STATUS_SUCCESS;
}

static VOID SimQueue(PUCHAR F, ULONG Length)
{
    if (Sim.OutCount < ARRAYSIZE(Sim.Out)) { memcpy(Sim.Out[Sim.OutCount], F, Length); Sim.OutLen[Sim.OutCount++] = Length; }
}

/* the AP's message 3 or a group key message: the GTK KDE, wrapped with the KEK */
static VOID SimSendKey(BOOLEAN Pairwise)
{
    UCHAR kd[64], wrapped[72], f[EAPOL_MAX];
    ULONG n = 0;
    if (Pairwise) { memcpy(kd, RsnIe, sizeof(RsnIe)); n = sizeof(RsnIe); }
    kd[n++] = 0xDD; kd[n++] = 6 + 16; kd[n++] = 0x00; kd[n++] = 0x0F; kd[n++] = 0xAC; kd[n++] = 1;
    kd[n++] = (UCHAR)Sim.GtkId; kd[n++] = 0;
    memcpy(kd + n, Sim.Gtk, 16); n += 16;
    while (n % 8 || n < 16) kd[n++] = n % 8 == 0 ? 0 : (UCHAR)(n == 0 ? 0xDD : 0);   /* padding: dd then zeros */
    WlanAesWrap(Sim.Ptk + 16, kd, n, wrapped);
    USHORT info = Pairwise ? (2 | KI_PAIRWISE | KI_INSTALL | KI_ACK | KI_MIC | KI_SECURE | KI_ENCDATA) : (2 | KI_ACK | KI_MIC | KI_SECURE | KI_ENCDATA);
    ULONG len = BuildKey(f, info, ++Sim.Replay, Pairwise ? Sim.ANonce : NULL, wrapped, n + 8, Sim.Ptk);
    SimQueue(f, len);
    Sim.Step = Pairwise ? 3 : 5;
}

/* the station sends an EAPOL frame to the AP */
static NTSTATUS SimSendEapol(PWLAN_ADAPTER A, PVOID Frame, ULONG Length)
{
    UNREFERENCED_PARAMETER(A);
    PUCHAR f = Frame;
    if (!Sim.Joined || Length < EK_HDR) return STATUS_SUCCESS;
    USHORT info = GET16(f + 5);
    if (Sim.Step == 1 && (info & KI_PAIRWISE)) {                         /* message 2 */
        UCHAR m[16];
        WlanDerivePtk(Sim.Pmk, Sim.Bssid, SimNet.Mac, Sim.ANonce, f + 17, Sim.Ptk);
        Mic(Sim.Ptk, f, Length, m);
        if (memcmp(m, f + 81, 16)) { DbgPrint("WlanSim: message 2's MIC is wrong (wrong password): no message 3\n"); return STATUS_SUCCESS; }
        Random(Sim.Gtk, 16);
        Sim.GtkId = 1;
        SimSendKey(TRUE);
    } else if (Sim.Step == 3 && (info & KI_PAIRWISE)) {                  /* message 4 */
        UCHAR m[16];
        Mic(Sim.Ptk, f, Length, m);
        BOOLEAN ok = !memcmp(m, f + 81, 16);
        DbgPrint("WlanSim: message 4 %s\n", ok ? "received: the station is in" : "has a wrong MIC");
        if (ok) { Sim.Step = 4; Sim.KeysIn = TRUE; Sim.RekeyAt = KeQueryTickCount() + SIM_REKEY_MS; }
    } else if (Sim.Step == 5 && !(info & KI_PAIRWISE)) {
        Sim.Step = 4;                                                    /* the group key acknowledged */
        Sim.RekeyAt = KeQueryTickCount() + SIM_REKEY_MS;
    }
    return STATUS_SUCCESS;
}

/* the IP stack sends through the simulated adapter: DHCP is answered, the rest goes nowhere */
static VOID SimDhcp(const UCHAR *Frame, ULONG Length)
{
    const UCHAR *ip = Frame + 14;
    if (Length < 14 + 20 + 8 + 240 || ip[9] != 17) return;
    ULONG ihl = (ip[0] & 15) * 4;
    const UCHAR *udp = ip + ihl, *b = udp + 8;
    if (GET16(udp + 2) != 67 || b[0] != 1 || GET32(b + 236) != 0x63825363) return;
    UCHAR type = 0;
    for (ULONG o = 240; o + 2 < Length - 14 - ihl - 8 && b[o] != 255;) { if (b[o] == 0) { o++; continue; } if (b[o] == 53) type = b[o + 2]; o += 2 + b[o + 1]; }
    if (type != 1 && type != 3) return;
    if (Sim.RxCount >= ARRAYSIZE(Sim.Rx)) return;
    PUCHAR r = Sim.Rx[Sim.RxCount];
    memset(r, 0, 590);
    memcpy(r, Frame + 6, 6);                      /* to the station */
    memcpy(r + 6, Sim.Bssid, 6);
    r[12] = 0x08; r[13] = 0x00;
    PUCHAR rip = r + 14, rudp = rip + 20, rb = rudp + 8;
    rb[0] = 2; rb[1] = 1; rb[2] = 6;
    memcpy(rb + 4, b + 4, 4);                      /* xid */
    PUT32(rb + 16, 0xC0A84D32);                    /* yiaddr 192.168.77.50 */
    PUT32(rb + 20, 0xC0A84D01);
    memcpy(rb + 28, b + 28, 16);                   /* chaddr */
    PUT32(rb + 236, 0x63825363);
    ULONG o = 240;
    rb[o++] = 53; rb[o++] = 1; rb[o++] = type == 1 ? 2 : 5;
    rb[o++] = 54; rb[o++] = 4; PUT32(rb + o, 0xC0A84D01); o += 4;
    rb[o++] = 51; rb[o++] = 4; PUT32(rb + o, 86400); o += 4;
    rb[o++] = 1; rb[o++] = 4; PUT32(rb + o, 0xFFFFFF00); o += 4;
    rb[o++] = 3; rb[o++] = 4; PUT32(rb + o, 0xC0A84D01); o += 4;
    rb[o++] = 6; rb[o++] = 4; PUT32(rb + o, 0xC0A84D01); o += 4;
    rb[o++] = 255;
    ULONG udpLen = 8 + o;
    rip[0] = 0x45; PUT16(rip + 2, (USHORT)(20 + udpLen)); rip[8] = 64; rip[9] = 17;
    PUT32(rip + 12, 0xC0A84D01); PUT32(rip + 16, 0xFFFFFFFF);
    PUT16(rip + 10, NetChecksum(rip, 20, 0));
    PUT16(rudp, 67); PUT16(rudp + 2, 68); PUT16(rudp + 4, (USHORT)udpLen);
    Sim.RxLen[Sim.RxCount++] = 14 + 20 + udpLen;
    DbgPrint("WlanSim: DHCP %s: lending 192.168.77.50\n", type == 1 ? "offer" : "acknowledgement");
}

static NTSTATUS SimSend(PNET_ADAPTER A, PVOID Frame, ULONG Length)
{
    UNREFERENCED_PARAMETER(A);
    if (!Sim.Joined || (SimNets[Sim.Net].Security != WLAN_SEC_OPEN && !Sim.KeysIn)) return STATUS_SUCCESS;   /* nothing gets through without the keys */
    PUCHAR f = Frame;
    if (Length >= 14 && GET16(f + 12) == 0x0800) SimDhcp(f, Length);
    return STATUS_SUCCESS;
}

static VOID SimPoll(PNET_ADAPTER A)                                         /* NetThread, NetLock held */
{
    for (ULONG i = 0; i < Sim.RxCount; i++) NetIndicateReceive(A, Sim.Rx[i], Sim.RxLen[i]);
    Sim.RxCount = 0;
}

/* the access point's clock (Wlan thread) */
static VOID SimTick(VOID)
{
    ULONGLONG now = KeQueryTickCount();
    if (Sim.ScanPending && now >= Sim.ScanAt) {
        Sim.ScanPending = FALSE;
        for (ULONG i = 0; i < ARRAYSIZE(SimNets); i++) {
            WLAN_NETWORK n;
            memset(&n, 0, sizeof(n));
            strcpy(n.Ssid, SimNets[i].Ssid);
            SimMac((int)i, n.Bssid);
            n.Security = SimNets[i].Security;
            n.Channel = SimNets[i].Channel;
            n.Rssi = SimNets[i].Rssi + (LONG)(NetRandom() % 5) - 2;          /* signals wander a little */
            WlanIndicateScanResult(&SimWlan, &n);
        }
        WlanIndicateScanDone(&SimWlan);
    }
    if (Sim.Joined && Sim.Msg1At && now >= Sim.Msg1At) {
        Sim.Msg1At = 0;
        WlanIndicateAssociated(&SimWlan, Sim.Bssid);
        if (SimNets[Sim.Net].Security == WLAN_SEC_WPA2_PSK) {
            UCHAR f[EAPOL_MAX];
            Random(Sim.ANonce, 32);
            ULONG n = BuildKey(f, 2 | KI_PAIRWISE | KI_ACK, ++Sim.Replay, Sim.ANonce, NULL, 0, NULL);
            SimQueue(f, n);
            Sim.Step = 1;
        }
    }
    if (Sim.Joined && Sim.Step == 4 && Sim.RekeyAt && now >= Sim.RekeyAt) {    /* a new group key now and then */
        Random(Sim.Gtk, 16);
        Sim.GtkId = Sim.GtkId == 1 ? 2 : 1;
        SimSendKey(FALSE);
        Sim.RekeyAt = 0;
    }
    for (ULONG i = 0; i < Sim.OutCount; i++) WlanIndicateEapol(&SimWlan, Sim.Out[i], Sim.OutLen[i]);
    Sim.OutCount = 0;
}

/* ------------------------------------------------------------ the Wlan thread */
static VOID WlanThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    BOOLEAN autoTried = FALSE;
    KeSleepMs(1500);
    IwlProbe();                                           /* Intel Wi-Fi cards: found and named (drivers/net/iwlwifi.c) */
    for (;;) {
        LARGE_INTEGER t = { .QuadPart = KE_MS_TO_RELATIVE(50) };
        KeWaitForSingleObject(&WlanWake, Executive, KernelMode, FALSE, &t);
        if (!Adapter) continue;
        if (Adapter == &SimWlan) SimTick();
        LoadProfiles();
        ULONGLONG now = KeQueryTickCount();

        /* EAPOL frames */
        for (;;) {
            UCHAR f[EAPOL_MAX];
            ULONG n = 0;
            ExAcquireFastMutex(&WlanLock);
            if (RxTail != RxHead) { n = RxQ[RxTail % ARRAYSIZE(RxQ)].Length; memcpy(f, RxQ[RxTail % ARRAYSIZE(RxQ)].Data, n); RxTail++; }
            ExReleaseFastMutex(&WlanLock);
            if (!n) break;
            if (State >= WLAN_ASSOCIATING) EapolInput(f, n);
        }

        /* leaving */
        if (C.Leave) {
            C.Leave = FALSE;
            BOOLEAN was = State == WLAN_CONNECTED;
            if (Adapter->Disassociate) Adapter->Disassociate(Adapter);
            ExAcquireFastMutex(&WlanLock);
            SetState(WLAN_DISCONNECTED, 0, NULL);
            C.PtkSet = C.ReplaySet = FALSE;
            ExReleaseFastMutex(&WlanLock);
            DbgPrint("Wlan: disconnected by the user\n");
            if (was) NetSetWireless(Adapter->Net, FALSE);
        }

        /* joining */
        if (C.Want) {
            C.Want = FALSE;
            if (State >= WLAN_ASSOCIATING && Adapter->Disassociate) {
                BOOLEAN was = State == WLAN_CONNECTED;
                Adapter->Disassociate(Adapter);
                if (was) NetSetWireless(Adapter->Net, FALSE);
            }
            ExAcquireFastMutex(&WlanLock);
            C.PtkSet = C.ReplaySet = FALSE;
            SetState(WLAN_ASSOCIATING, 0, NULL);
            C.Deadline = now + HS_TIMEOUT_MS;
            ExReleaseFastMutex(&WlanLock);
            DbgPrint("Wlan: joining \"%s\" (channel %u, %d dBm)\n", C.Net.Ssid, C.Net.Channel, C.Net.Rssi);
            NTSTATUS st = Adapter->Associate ? Adapter->Associate(Adapter, &C.Net) : STATUS_NOT_SUPPORTED;
            if (!NT_SUCCESS(st)) {
                ExAcquireFastMutex(&WlanLock);
                SetState(WLAN_DISCONNECTED, st, "ApexOS couldn't connect to this network.");
                ExReleaseFastMutex(&WlanLock);
            }
        }

        /* a handshake that never finished: most likely the password */
        if (C.Deadline && now > C.Deadline && (State == WLAN_ASSOCIATING || State == WLAN_AUTHENTICATING)) {
            BOOLEAN keys = State == WLAN_AUTHENTICATING && C.PtkSet;
            DbgPrint("Wlan: the 4-way handshake with \"%s\" timed out (wrong password?)\n", C.Net.Ssid);
            if (Adapter->Disassociate) Adapter->Disassociate(Adapter);
            ExAcquireFastMutex(&WlanLock);
            C.Deadline = 0;
            C.PtkSet = C.ReplaySet = FALSE;
            SetState(WLAN_DISCONNECTED, keys ? STATUS_WRONG_PASSWORD : STATUS_IO_TIMEOUT,
                     keys ? "The network security key isn't correct." : "The network didn't answer.");
            ExReleaseFastMutex(&WlanLock);
        }

        /* scanning now and then while not connected; joining a known network by itself */
        if ((State == WLAN_DISCONNECTED || State == WLAN_CONNECTED) && !Scanning && (!LastScan || now - LastScan > SCAN_EVERY_MS)) WlanScan();
        if (State == WLAN_DISCONNECTED && !Scanning && NetCount && !autoTried) {
            autoTried = TRUE;
            WLAN_NETWORK list[MAX_NETS];
            ULONG n = WlanGetNetworks(list, MAX_NETS);
            for (ULONG i = 0; i < n; i++) {
                ExAcquireFastMutex(&WlanLock);
                WLAN_PROFILE *p = FindProfile(list[i].Ssid);
                BOOLEAN go = p && p->Auto;
                ExReleaseFastMutex(&WlanLock);
                if (!go) continue;
                DbgPrint("Wlan: \"%s\" is a known network: connecting\n", list[i].Ssid);
                WlanConnect(list[i].Ssid, NULL, FALSE);
                break;
            }
        }
    }
}

VOID WlanInitialize(VOID)
{
    ExInitializeFastMutex(&WlanLock);
    KeInitializeEvent(&WlanWake, SynchronizationEvent, FALSE);
    if (KeHasBootOption("/WLANSIM")) {
        SimWlan.Simulated = TRUE;
        strcpy(SimWlan.Name, "Simulated Wi-Fi");
        SimWlan.Scan = SimScan;
        SimWlan.Associate = SimJoin;
        SimWlan.Disassociate = SimLeave;
        SimWlan.SendEapol = SimSendEapol;
        SimWlan.SetKey = SimSetKey;
        SimWlan.Net = &SimNet;
        strcpy(SimNet.Name, "ApexOS Simulated Wireless Adapter (/WLANSIM)");
        static const UCHAR mac[6] = { 0x02, 0xA9, 0x0E, 0x00, 0x00, 0x01 };
        memcpy(SimNet.Mac, mac, 6);
        SimNet.Send = SimSend;
        SimNet.Poll = SimPoll;
        WlanRegisterAdapter(&SimWlan);
    }
    PsCreateSystemThread(NULL, WlanThread, NULL, 9, "Wlan");
}
