/*
 * tls13.c - TLS 1.3 client connections (RFC 8446), Milestone 31.
 *
 * BearSSL (ext/bearssl) does TLS up to 1.2; this file adds 1.3 on top of BearSSL's building blocks:
 * X25519 and P-256 key exchange, AES-128/256-GCM and ChaCha20-Poly1305 records, the HKDF key
 * schedule, BearSSL's X.509 engine for the certificate chain (the same trust anchors as tls.c), and
 * RSA-PSS or ECDSA for the server's CertificateVerify. No session resumption, 0-RTT or client
 * certificates. tls.c tries this first and falls back to BearSSL's TLS 1.2 when the server can't
 * do 1.3.
 */
#include "netp.h"
#include "../../ext/bearssl/bearssl.h"
#include "tls13.h"

extern const br_x509_trust_anchor NetTrustAnchors[];
extern const unsigned NetTrustAnchorCount;
/* BearSSL's MGF1 (inner.h) */
void br_mgf1_xor(void *data, size_t len, const br_hash_class *dig, const void *seed, size_t seed_len);

#define REC_MAX     (16384 + 256)
#define HS_MAX      (96 * 1024)

typedef struct {
    UCHAR Key[32], Iv[12];
    ULONGLONG Seq;
    UCHAR Secret[48];
    BOOLEAN On;
} DIR;

struct _TLS13 {
    PNET_SOCKET Socket;
    ULONG TimeoutMs;
    NTSTATUS SocketError;
    BOOLEAN PeerClosed, Failed;
    USHORT Suite;
    const br_hash_class *Hash;
    ULONG HashLen, KeyLen;
    br_sha256_context T256;
    br_sha384_context T384;
    UCHAR Secret[48];                 /* the current stage of the key schedule */
    UCHAR CHs[48], SHs[48];
    DIR Read, Write;
    br_hmac_drbg_context Rng;
    br_x509_minimal_context X509;
    CHAR Host[128];
    /* x25519 and P-256 private keys */
    UCHAR Priv25519[32], Priv256[32];
    ULONG Priv256Len;
    /* records in */
    UCHAR In[REC_MAX + 5];
    ULONG InLen;
    UCHAR Plain[REC_MAX];
    ULONG PlainPos, PlainLen;
    /* handshake messages, gathered across records */
    PUCHAR Hs;
    ULONG HsLen;
    CHAR Error[120];
};

/* ------------------------------------------------------------ small helpers */
static VOID Fail(TLS13 *t, PCSTR Why)
{
    if (!t->Error[0]) strncpy(t->Error, Why, sizeof(t->Error) - 1);
    t->Failed = TRUE;
}

static VOID Put16(PUCHAR p, ULONG v) { p[0] = (UCHAR)(v >> 8); p[1] = (UCHAR)v; }
static VOID Put24(PUCHAR p, ULONG v) { p[0] = (UCHAR)(v >> 16); p[1] = (UCHAR)(v >> 8); p[2] = (UCHAR)v; }
static ULONG Get16(const UCHAR *p) { return ((ULONG)p[0] << 8) | p[1]; }
static ULONG Get24(const UCHAR *p) { return ((ULONG)p[0] << 16) | ((ULONG)p[1] << 8) | p[2]; }

static NTSTATUS RawSend(TLS13 *t, const VOID *d, ULONG n)
{
    NTSTATUS st = NetTcpSend(t->Socket, d, n, t->TimeoutMs);
    if (!NT_SUCCESS(st) || st == STATUS_IO_TIMEOUT) { t->SocketError = st; return st == STATUS_IO_TIMEOUT ? st : st; }
    return STATUS_SUCCESS;
}

/* at least Need bytes in In */
static BOOLEAN Fill(TLS13 *t, ULONG Need)
{
    while (t->InLen < Need) {
        ULONG got;
        NTSTATUS st = NetTcpRecv(t->Socket, t->In + t->InLen, sizeof(t->In) - t->InLen, &got, t->TimeoutMs);
        if (!NT_SUCCESS(st) || st == STATUS_IO_TIMEOUT) { t->SocketError = st; return FALSE; }
        if (!got) { t->PeerClosed = TRUE; return FALSE; }
        t->InLen += got;
    }
    return TRUE;
}

/* ------------------------------------------------------------ the transcript and the key schedule */
static VOID Transcript(TLS13 *t, const VOID *d, ULONG n)
{
    br_sha256_update(&t->T256, d, n);
    br_sha384_update(&t->T384, d, n);
}

static VOID TranscriptHash(TLS13 *t, PUCHAR Out)
{
    if (t->HashLen == 48) br_sha384_out(&t->T384, Out);
    else br_sha256_out(&t->T256, Out);
}

static VOID Hmac(TLS13 *t, const VOID *Key, ULONG KeyLen, const VOID *D1, ULONG L1, const VOID *D2, ULONG L2, PUCHAR Out)
{
    br_hmac_key_context kc;
    br_hmac_context hc;
    br_hmac_key_init(&kc, t->Hash, Key, KeyLen);
    br_hmac_init(&hc, &kc, 0);
    if (L1) br_hmac_update(&hc, D1, L1);
    if (L2) br_hmac_update(&hc, D2, L2);
    br_hmac_out(&hc, Out);
}

/* HKDF-Expand-Label(Secret, Label, Context, Length) */
static VOID ExpandLabel(TLS13 *t, const UCHAR *Secret, PCSTR Label, const UCHAR *Ctx, ULONG CtxLen, PUCHAR Out, ULONG Len)
{
    UCHAR info[2 + 1 + 6 + 32 + 1 + 64];
    ULONG ll = (ULONG)strlen(Label), n = 0;
    Put16(info, Len); n = 2;
    info[n++] = (UCHAR)(6 + ll);
    memcpy(info + n, "tls13 ", 6); n += 6;
    memcpy(info + n, Label, ll); n += ll;
    info[n++] = (UCHAR)CtxLen;
    memcpy(info + n, Ctx, CtxLen); n += CtxLen;
    UCHAR block[64], prev[64];
    ULONG done = 0, plen = 0;
    for (UCHAR i = 1; done < Len; i++) {
        UCHAR in[64 + sizeof(info) + 1];
        memcpy(in, prev, plen);
        memcpy(in + plen, info, n);
        in[plen + n] = i;
        Hmac(t, Secret, t->HashLen, in, plen + n + 1, NULL, 0, block);
        ULONG take = MIN(t->HashLen, Len - done);
        memcpy(Out + done, block, take);
        done += take;
        memcpy(prev, block, t->HashLen);
        plen = t->HashLen;
    }
}

static VOID DeriveSecret(TLS13 *t, const UCHAR *Secret, PCSTR Label, const UCHAR *Hash, PUCHAR Out)
{
    ExpandLabel(t, Secret, Label, Hash, t->HashLen, Out, t->HashLen);
}

static VOID EmptyHash(TLS13 *t, PUCHAR Out)
{
    const br_hash_class *h = t->Hash;
    br_hash_compat_context c;
    h->init(&c.vtable);
    h->out(&c.vtable, Out);
}

static VOID SetKeys(TLS13 *t, DIR *d, const UCHAR *Secret)
{
    memcpy(d->Secret, Secret, t->HashLen);
    ExpandLabel(t, Secret, "key", NULL, 0, d->Key, t->KeyLen);
    ExpandLabel(t, Secret, "iv", NULL, 0, d->Iv, 12);
    d->Seq = 0;
    d->On = TRUE;
}

/* ------------------------------------------------------------ records */
static VOID Nonce(DIR *d, PUCHAR n)
{
    memcpy(n, d->Iv, 12);
    for (int i = 0; i < 8; i++) n[11 - i] ^= (UCHAR)(d->Seq >> (8 * i));
}

/* AEAD in place: Data (Len) with a 16-byte tag after it; FALSE if the tag is wrong */
static BOOLEAN Aead(TLS13 *t, DIR *d, BOOLEAN Encrypt, PUCHAR Data, ULONG Len, const UCHAR *Aad, ULONG AadLen)
{
    UCHAR nonce[12], tag[16];
    Nonce(d, nonce);
    if (t->Suite == 0x1303) {
        br_poly1305_ctmul_run(d->Key, nonce, Data, Len, Aad, AadLen, tag, br_chacha20_ct_run, Encrypt);
    } else {
        br_aes_ct_ctr_keys aes;
        br_gcm_context gc;
        br_aes_ct_ctr_init(&aes, d->Key, t->KeyLen);
        br_gcm_init(&gc, &aes.vtable, br_ghash_ctmul32);
        br_gcm_reset(&gc, nonce, 12);
        br_gcm_aad_inject(&gc, Aad, AadLen);
        br_gcm_flip(&gc);
        br_gcm_run(&gc, Encrypt, Data, Len);
        br_gcm_get_tag(&gc, tag);
    }
    d->Seq++;
    if (Encrypt) { memcpy(Data + Len, tag, 16); return TRUE; }
    UCHAR diff = 0;
    for (int i = 0; i < 16; i++) diff |= tag[i] ^ Data[Len + i];
    return diff == 0;
}

static NTSTATUS SendRecord(TLS13 *t, UCHAR Type, const UCHAR *Data, ULONG Len)
{
    static const UCHAR ccs[6] = { 20, 3, 3, 0, 1, 1 };
    UNREFERENCED_PARAMETER(ccs);
    PUCHAR rec = ExAllocatePoolWithTag(NonPagedPool, 16384 + 64, 'r31T');
    if (!rec) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = STATUS_SUCCESS;
    do {
        ULONG n = MIN(Len, 16384u);
        if (!t->Write.On) {
            rec[0] = Type; rec[1] = 3; rec[2] = 1; Put16(rec + 3, n);
            memcpy(rec + 5, Data, n);
            st = RawSend(t, rec, 5 + n);
        } else {
            ULONG inner = n + 1;
            rec[0] = 23; rec[1] = 3; rec[2] = 3; Put16(rec + 3, inner + 16);
            memcpy(rec + 5, Data, n);
            rec[5 + n] = Type;
            Aead(t, &t->Write, TRUE, rec + 5, inner, rec, 5);
            st = RawSend(t, rec, 5 + inner + 16);
        }
        Data += n;
        Len -= n;
    } while (NT_SUCCESS(st) && Len);
    ExFreePool(rec);
    return st;
}

/* the next record: its (inner) type, and its content in t->In + 5 ... (decrypted in place) */
static BOOLEAN NextRecord(TLS13 *t, PUCHAR Type, PUCHAR *Data, PULONG Len)
{
    for (;;) {
        if (!Fill(t, 5)) return FALSE;
        ULONG n = Get16(t->In + 3);
        if (n > REC_MAX) { Fail(t, "The site sent a record that is too big."); return FALSE; }
        if (!Fill(t, 5 + n)) return FALSE;
        UCHAR type = t->In[0];
        PUCHAR body = t->In + 5;
        if (type == 20) {                                     /* ChangeCipherSpec: only for middleboxes */
            memmove(t->In, t->In + 5 + n, t->InLen - 5 - n);
            t->InLen -= 5 + n;
            continue;
        }
        if (type == 23 && t->Read.On) {
            if (n < 17 || !Aead(t, &t->Read, FALSE, body, n - 16, t->In, 5)) { Fail(t, "The secure connection was tampered with."); return FALSE; }
            ULONG m = n - 16;
            while (m && !body[m - 1]) m--;                    /* padding */
            if (!m) { Fail(t, "The site sent an empty record."); return FALSE; }
            type = body[m - 1];
            n = m - 1;
        }
        *Type = type;
        *Data = body;
        *Len = n;
        return TRUE;
    }
}

static VOID Consume(TLS13 *t)
{
    ULONG n = 5 + Get16(t->In + 3);
    memmove(t->In, t->In + n, t->InLen - n);
    t->InLen -= n;
}

static VOID AlertText(TLS13 *t, const UCHAR *a, ULONG n)
{
    if (n < 2) { Fail(t, "The site refused the secure connection."); return; }
    if (a[1] == 0) { t->PeerClosed = TRUE; return; }
    DbgPrint("Tls13: %s: alert %u\n", t->Host, a[1]);
    if (a[1] == 70) Fail(t, "The site doesn't speak TLS 1.3.");           /* protocol_version */
    else if (a[1] == 40) Fail(t, "The site and ApexOS couldn't agree on how to encrypt.");
    else Fail(t, "The site refused the secure connection.");
}

/* the next whole handshake message (type, then body), from records of type 22 */
static BOOLEAN NextMessage(TLS13 *t, PUCHAR MsgType, PUCHAR *Body, PULONG Len)
{
    for (;;) {
        if (t->HsLen >= 4) {
            ULONG need = 4 + Get24(t->Hs + 1);
            if (need > HS_MAX) { Fail(t, "The site's handshake message is too big."); return FALSE; }
            if (t->HsLen >= need) {
                *MsgType = t->Hs[0];
                *Body = t->Hs;
                *Len = need;
                return TRUE;
            }
        }
        UCHAR type;
        PUCHAR d;
        ULONG n;
        if (!NextRecord(t, &type, &d, &n)) return FALSE;
        if (type == 21) { AlertText(t, d, n); Consume(t); if (!t->Failed) Fail(t, "The site closed the connection."); return FALSE; }
        if (type != 22) { Fail(t, "The site sent something unexpected during the handshake."); return FALSE; }
        if (t->HsLen + n > HS_MAX) { Fail(t, "The site's handshake is too big."); return FALSE; }
        memcpy(t->Hs + t->HsLen, d, n);
        t->HsLen += n;
        Consume(t);
    }
}

static VOID DropMessage(TLS13 *t, ULONG Len)
{
    memmove(t->Hs, t->Hs + Len, t->HsLen - Len);
    t->HsLen -= Len;
}

/* ------------------------------------------------------------ signatures */
static BOOLEAN RsaPss(const br_rsa_public_key *pk, const br_hash_class *h, ULONG hlen, const UCHAR *mhash, const UCHAR *sig, ULONG siglen)
{
    ULONG k = (ULONG)pk->nlen;
    const UCHAR *n = pk->n;
    while (k && !*n) { n++; k--; }
    if (!k || siglen != k || k > 512) return FALSE;
    ULONG bits = k * 8;
    for (UCHAR top = n[0]; !(top & 0x80); top <<= 1) bits--;
    ULONG emBits = bits - 1, emLen = (emBits + 7) / 8;
    UCHAR x[512];
    memcpy(x, sig, k);
    if (!br_rsa_i31_public(x, k, pk)) return FALSE;
    PUCHAR em = x;
    if (k > emLen) { if (x[0]) return FALSE; em = x + 1; }
    if (emLen < hlen + hlen + 2 || em[emLen - 1] != 0xBC) return FALSE;
    ULONG dbLen = emLen - hlen - 1;
    PUCHAR db = em, H = em + dbLen;
    ULONG zbits = 8 * emLen - emBits;
    if (zbits && (db[0] >> (8 - zbits))) return FALSE;
    br_mgf1_xor(db, dbLen, h, H, hlen);
    if (zbits) db[0] &= (UCHAR)(0xFF >> zbits);
    ULONG ps = dbLen - hlen - 1;                          /* salt length = hash length (RFC 8446) */
    for (ULONG i = 0; i < ps; i++) if (db[i]) return FALSE;
    if (db[ps] != 1) return FALSE;
    br_hash_compat_context c;
    UCHAR m[64];
    static const UCHAR zero8[8] = { 0 };
    h->init(&c.vtable);
    h->update(&c.vtable, zero8, 8);
    h->update(&c.vtable, mhash, hlen);
    h->update(&c.vtable, db + ps + 1, hlen);
    h->out(&c.vtable, m);
    return !memcmp(m, H, hlen);
}

static BOOLEAN VerifyServer(TLS13 *t, const UCHAR *Body, ULONG Len, const UCHAR *Thash)
{
    if (Len < 4) return FALSE;
    ULONG scheme = Get16(Body), sl = Get16(Body + 2);
    if (4 + sl > Len) return FALSE;
    const UCHAR *sig = Body + 4;
    /* what was signed */
    UCHAR content[64 + 34 + 48];
    memset(content, 0x20, 64);
    memcpy(content + 64, "TLS 1.3, server CertificateVerify", 33);
    content[97] = 0;
    memcpy(content + 98, Thash, t->HashLen);
    ULONG clen = 98 + t->HashLen;
    const br_hash_class *h = scheme == 0x0403 || scheme == 0x0804 ? &br_sha256_vtable
                           : scheme == 0x0503 || scheme == 0x0805 ? &br_sha384_vtable
                           : scheme == 0x0603 || scheme == 0x0806 ? &br_sha512_vtable : NULL;
    if (!h) { DbgPrint("Tls13: %s: signature scheme %04x\n", t->Host, scheme); return FALSE; }
    ULONG hl = (ULONG)((h->desc >> BR_HASHDESC_OUT_OFF) & BR_HASHDESC_OUT_MASK);
    UCHAR dig[64];
    br_hash_compat_context c;
    h->init(&c.vtable);
    h->update(&c.vtable, content, clen);
    h->out(&c.vtable, dig);
    unsigned usages;
    const br_x509_pkey *pk = t->X509.vtable->get_pkey(&t->X509.vtable, &usages);
    if (!pk) return FALSE;
    if ((scheme & 0xFF) == 0x03) {
        if (pk->key_type != BR_KEYTYPE_EC) return FALSE;
        return br_ecdsa_i31_vrfy_asn1(&br_ec_prime_i31, dig, hl, &pk->key.ec, sig, sl) == 1;
    }
    if (pk->key_type != BR_KEYTYPE_RSA) return FALSE;
    return RsaPss(&pk->key.rsa, h, hl, dig, sig, sl);
}

/* the Certificate message: the chain, checked against the trust anchors and the host name */
static BOOLEAN CheckChain(TLS13 *t, const UCHAR *Body, ULONG Len, ULONG Days, ULONG Secs, BOOLEAN HaveTime)
{
    br_x509_minimal_init_full(&t->X509, NetTrustAnchors, NetTrustAnchorCount);
    if (HaveTime) br_x509_minimal_set_time(&t->X509, Days, Secs);
    const br_x509_class **xc = &t->X509.vtable;
    if (Len < 4) return FALSE;
    ULONG cl = Body[0];
    const UCHAR *p = Body + 1 + cl, *e = Body + Len;
    if (p + 3 > e) return FALSE;
    ULONG list = Get24(p);
    p += 3;
    if (p + list > e) return FALSE;
    e = p + list;
    (*xc)->start_chain(xc, t->Host);
    int count = 0;
    while (p + 3 <= e) {
        ULONG n = Get24(p);
        p += 3;
        if (p + n + 2 > e) return FALSE;
        (*xc)->start_cert(xc, n);
        (*xc)->append(xc, p, n);
        (*xc)->end_cert(xc);
        p += n;
        ULONG xl = Get16(p);
        p += 2 + xl;
        count++;
    }
    unsigned err = (*xc)->end_chain(xc);
    if (err) {
        DbgPrint("Tls13: %s: certificate chain error %u (%d certificates)\n", t->Host, err, count);
        switch (err) {
        case BR_ERR_X509_NOT_TRUSTED: Fail(t, "The site's certificate isn't from an authority ApexOS trusts."); break;
        case BR_ERR_X509_EXPIRED: Fail(t, "The site's certificate has expired (or this computer's clock is wrong)."); break;
        case BR_ERR_X509_BAD_SERVER_NAME: Fail(t, "The site's certificate is for a different name."); break;
        case BR_ERR_X509_TIME_UNKNOWN: Fail(t, "This computer's clock isn't set, so the certificate can't be checked."); break;
        default: Fail(t, "The site's certificate chain isn't valid."); break;
        }
        return FALSE;
    }
    return TRUE;
}

/* ------------------------------------------------------------ the handshake */
static ULONG ClientHello(TLS13 *t, PUCHAR m, PUCHAR Pub25519, PUCHAR Pub256, ULONG Pub256Len)
{
    ULONG n = 4;
    m[n++] = 3; m[n++] = 3;
    br_hmac_drbg_generate(&t->Rng, m + n, 32); n += 32;          /* random */
    m[n++] = 32;
    br_hmac_drbg_generate(&t->Rng, m + n, 32); n += 32;          /* a session id, for middleboxes */
    static const UCHAR suites[] = { 0, 6, 0x13, 0x01, 0x13, 0x03, 0x13, 0x02 };
    memcpy(m + n, suites, sizeof(suites)); n += sizeof(suites);
    m[n++] = 1; m[n++] = 0;                                      /* no compression */
    ULONG extAt = n;
    n += 2;
    /* server_name */
    ULONG hl = (ULONG)strlen(t->Host);
    Put16(m + n, 0); Put16(m + n + 2, hl + 5); Put16(m + n + 4, hl + 3); m[n + 6] = 0; Put16(m + n + 7, hl);
    memcpy(m + n + 9, t->Host, hl); n += 9 + hl;
    /* supported_groups: x25519, secp256r1 */
    static const UCHAR groups[] = { 0x00, 0x0A, 0, 6, 0, 4, 0x00, 0x1D, 0x00, 0x17 };
    memcpy(m + n, groups, sizeof(groups)); n += sizeof(groups);
    /* signature_algorithms */
    static const UCHAR sigs[] = { 0x00, 0x0D, 0, 18, 0, 16, 0x04, 0x03, 0x05, 0x03, 0x08, 0x04, 0x08, 0x05, 0x08, 0x06,
                                  0x04, 0x01, 0x05, 0x01, 0x06, 0x01 };
    memcpy(m + n, sigs, sizeof(sigs)); n += sizeof(sigs);
    /* supported_versions: TLS 1.3 */
    static const UCHAR vers[] = { 0x00, 0x2B, 0, 3, 2, 3, 4 };
    memcpy(m + n, vers, sizeof(vers)); n += sizeof(vers);
    /* psk_key_exchange_modes (some servers want it even without tickets) */
    static const UCHAR pskm[] = { 0x00, 0x2D, 0, 2, 1, 1 };
    memcpy(m + n, pskm, sizeof(pskm)); n += sizeof(pskm);
    /* application_layer_protocol_negotiation: http/1.1 */
    static const UCHAR alpn[] = { 0x00, 0x10, 0, 11, 0, 9, 8, 'h', 't', 't', 'p', '/', '1', '.', '1' };
    memcpy(m + n, alpn, sizeof(alpn)); n += sizeof(alpn);
    /* key_share: x25519 and P-256 */
    ULONG ks = 4 + 32 + 4 + Pub256Len;
    Put16(m + n, 0x33); Put16(m + n + 2, ks + 2); Put16(m + n + 4, ks); n += 6;
    Put16(m + n, 0x1D); Put16(m + n + 2, 32); memcpy(m + n + 4, Pub25519, 32); n += 36;
    Put16(m + n, 0x17); Put16(m + n + 2, Pub256Len); memcpy(m + n + 4, Pub256, Pub256Len); n += 4 + Pub256Len;
    Put16(m + extAt, n - extAt - 2);
    m[0] = 1;
    Put24(m + 1, n - 4);
    return n;
}

static VOID Seed(TLS13 *t)
{
    ULONG s[16];
    ULONG lo, hi;
    for (int i = 0; i < 16; i++) {
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        s[i] = lo ^ (hi << 7) ^ NetRandom() ^ (ULONG)KeQueryTickCount() * 2654435761u;
        KeStallExecutionProcessor(lo % 7 + 1);
    }
    br_hmac_drbg_init(&t->Rng, &br_sha256_vtable, s, sizeof(s));
}

static const UCHAR HrrRandom[32] = {
    0xCF, 0x21, 0xAD, 0x74, 0xE5, 0x9A, 0x61, 0x11, 0xBE, 0x1D, 0x8C, 0x02, 0x1E, 0x65, 0xB8, 0x91,
    0xC2, 0xA2, 0x11, 0x16, 0x7A, 0xBB, 0x8C, 0x5E, 0x07, 0x9E, 0x09, 0xE2, 0xC8, 0xA8, 0x33, 0x9C };

NTSTATUS Tls13Connect(PCSTR Host, PNET_SOCKET Socket, ULONG TimeoutMs, ULONG Days, ULONG Secs, BOOLEAN HaveTime,
                      TLS13 **Out, PCHAR Error, ULONG ErrorSize, PBOOLEAN Downgrade)
{
    *Out = NULL;
    *Downgrade = FALSE;
    Error[0] = 0;
    TLS13 *t = ExAllocatePoolZero(NonPagedPool, sizeof(TLS13), 'r31T');
    if (!t) return STATUS_INSUFFICIENT_RESOURCES;
    t->Hs = ExAllocatePoolWithTag(NonPagedPool, HS_MAX, 'r31T');
    if (!t->Hs) { ExFreePool(t); return STATUS_INSUFFICIENT_RESOURCES; }
    t->Socket = Socket;
    t->TimeoutMs = TimeoutMs;
    strncpy(t->Host, Host, sizeof(t->Host) - 1);
    br_sha256_init(&t->T256);
    br_sha384_init(&t->T384);
    Seed(t);
    NTSTATUS st = STATUS_UNSUCCESSFUL;

    /* our key shares */
    const br_ec_impl *ec = &br_ec_all_m31;
    br_ec_private_key sk25519, sk256;
    br_ec_public_key pk;
    UCHAR pub25519[32], pub256[65];
    if (br_ec_keygen(&t->Rng.vtable, ec, &sk25519, t->Priv25519, BR_EC_curve25519) != 32 ||
        br_ec_compute_pub(ec, &pk, pub25519, &sk25519) != 32) { Fail(t, "Couldn't make a key."); goto out; }
    t->Priv256Len = (ULONG)br_ec_keygen(&t->Rng.vtable, ec, &sk256, t->Priv256, BR_EC_secp256r1);
    if (!t->Priv256Len || br_ec_compute_pub(ec, &pk, pub256, &sk256) != 65) { Fail(t, "Couldn't make a key."); goto out; }

    /* ClientHello */
    UCHAR ch[600];
    ULONG chl = ClientHello(t, ch, pub25519, pub256, 65);
    Transcript(t, ch, chl);
    st = SendRecord(t, 22, ch, chl);
    if (!NT_SUCCESS(st)) { Fail(t, "The connection was lost during the secure handshake."); goto out; }
    st = STATUS_UNSUCCESSFUL;

    /* ServerHello */
    UCHAR mt;
    PUCHAR m;
    ULONG ml;
    if (!NextMessage(t, &mt, &m, &ml)) {
        if (!t->Failed) Fail(t, "The connection was lost during the secure handshake.");
        /* an old server: an alert, or just hanging up on a hello it didn't understand */
        if (t->SocketError != STATUS_IO_TIMEOUT) *Downgrade = TRUE;
        goto out;
    }
    if (mt != 2 || ml < 4 + 38) { Fail(t, "The site's answer wasn't understood."); goto out; }
    {
        const UCHAR *p = m + 4, *e = m + ml;
        if (!memcmp(p + 2, HrrRandom, 32)) { Fail(t, "The site asked for a key ApexOS didn't offer."); *Downgrade = TRUE; goto out; }
        p += 34;
        p += 1 + p[0];                                    /* session id echo */
        if (p + 3 > e) { Fail(t, "The site's answer wasn't understood."); goto out; }
        t->Suite = (USHORT)Get16(p);
        p += 3;
        ULONG version = 0x0303, group = 0;
        const UCHAR *share = NULL;
        ULONG shareLen = 0;
        if (p + 2 <= e) {
            ULONG el = Get16(p);
            p += 2;
            const UCHAR *xe = MIN(p + el, e);
            while (p + 4 <= xe) {
                ULONG et = Get16(p), en = Get16(p + 2);
                const UCHAR *ed = p + 4;
                if (ed + en > xe) break;
                if (et == 0x2B && en == 2) version = Get16(ed);
                else if (et == 0x33 && en >= 4) { group = Get16(ed); shareLen = Get16(ed + 2); share = ed + 4; if (4 + shareLen > en) share = NULL; }
                p = ed + en;
            }
        }
        if (version != 0x0304) {
            /* a TLS 1.2 server: tls.c starts again with BearSSL */
            *Downgrade = TRUE;
            Fail(t, "The site doesn't speak TLS 1.3.");
            goto out;
        }
        if (t->Suite == 0x1301) { t->Hash = &br_sha256_vtable; t->HashLen = 32; t->KeyLen = 16; }
        else if (t->Suite == 0x1302) { t->Hash = &br_sha384_vtable; t->HashLen = 48; t->KeyLen = 32; }
        else if (t->Suite == 0x1303) { t->Hash = &br_sha256_vtable; t->HashLen = 32; t->KeyLen = 32; }
        else { Fail(t, "The site chose encryption ApexOS didn't offer."); goto out; }
        /* the shared secret */
        UCHAR shared[65];
        ULONG sharedLen;
        if (group == 0x1D && share && shareLen == 32) {
            memcpy(shared, share, 32);
            if (!ec->mul(shared, 32, t->Priv25519, 32, BR_EC_curve25519)) { Fail(t, "The site's key wasn't valid."); goto out; }
            sharedLen = 32;
        } else if (group == 0x17 && share && shareLen == 65) {
            memcpy(shared, share, 65);
            if (!ec->mul(shared, 65, t->Priv256, t->Priv256Len, BR_EC_secp256r1)) { Fail(t, "The site's key wasn't valid."); goto out; }
            memmove(shared, shared + 1, 32);
            sharedLen = 32;
        } else { Fail(t, "The site chose a key ApexOS didn't offer."); goto out; }
        Transcript(t, m, ml);
        DropMessage(t, ml);

        /* the handshake secrets */
        UCHAR zero[48], early[48], derived[48], eh[48], th[48];
        memset(zero, 0, sizeof(zero));
        Hmac(t, zero, t->HashLen, zero, t->HashLen, NULL, 0, early);           /* HKDF-Extract(0, 0) */
        EmptyHash(t, eh);
        DeriveSecret(t, early, "derived", eh, derived);
        Hmac(t, derived, t->HashLen, shared, sharedLen, NULL, 0, t->Secret);  /* handshake secret */
        TranscriptHash(t, th);
        DeriveSecret(t, t->Secret, "c hs traffic", th, t->CHs);
        DeriveSecret(t, t->Secret, "s hs traffic", th, t->SHs);
        SetKeys(t, &t->Read, t->SHs);
        memset(shared, 0, sizeof(shared));
    }

    /* EncryptedExtensions, Certificate, CertificateVerify, Finished */
    BOOLEAN haveCert = FALSE, verified = FALSE, wantCert = FALSE;
    for (;;) {
        if (!NextMessage(t, &mt, &m, &ml)) { if (!t->Failed) Fail(t, "The connection was lost during the secure handshake."); goto out; }
        UCHAR th[48];
        TranscriptHash(t, th);
        if (mt == 8) { }                                   /* EncryptedExtensions */
        else if (mt == 13) wantCert = TRUE;                /* CertificateRequest: we answer with no certificate */
        else if (mt == 11) {
            if (!CheckChain(t, m + 4, ml - 4, Days, Secs, HaveTime)) { st = STATUS_INVALID_CERTIFICATE; goto out; }
            haveCert = TRUE;
        } else if (mt == 15) {
            if (!haveCert || !VerifyServer(t, m + 4, ml - 4, th)) { Fail(t, "The site couldn't prove it owns its certificate."); st = STATUS_INVALID_CERTIFICATE; goto out; }
            verified = TRUE;
        } else if (mt == 20) {
            UCHAR fk[48], want[48];
            ExpandLabel(t, t->SHs, "finished", NULL, 0, fk, t->HashLen);
            Hmac(t, fk, t->HashLen, th, t->HashLen, NULL, 0, want);
            if (ml - 4 != t->HashLen || memcmp(want, m + 4, t->HashLen)) { Fail(t, "The secure handshake didn't check out."); goto out; }
            Transcript(t, m, ml);
            DropMessage(t, ml);
            break;
        } else { Fail(t, "The site sent something unexpected during the handshake."); goto out; }
        Transcript(t, m, ml);
        DropMessage(t, ml);
    }
    if (!verified) { Fail(t, "The site didn't prove who it is."); st = STATUS_INVALID_CERTIFICATE; goto out; }

    /* the application secrets, from the transcript up to the server's Finished */
    {
        UCHAR zero[48], derived[48], eh[48], th[48], master[48], cap[48], sap[48];
        memset(zero, 0, sizeof(zero));
        EmptyHash(t, eh);
        DeriveSecret(t, t->Secret, "derived", eh, derived);
        Hmac(t, derived, t->HashLen, zero, t->HashLen, NULL, 0, master);
        TranscriptHash(t, th);
        DeriveSecret(t, master, "c ap traffic", th, cap);
        DeriveSecret(t, master, "s ap traffic", th, sap);

        /* our side: (a ChangeCipherSpec for middleboxes,) no certificate if asked, then Finished */
        static const UCHAR ccs[6] = { 20, 3, 3, 0, 1, 1 };
        st = RawSend(t, ccs, sizeof(ccs));
        if (!NT_SUCCESS(st)) { Fail(t, "The connection was lost during the secure handshake."); goto out; }
        SetKeys(t, &t->Write, t->CHs);
        if (wantCert) {
            UCHAR empty[8] = { 11, 0, 0, 4, 0, 0, 0, 0 };
            Transcript(t, empty, 8);
            SendRecord(t, 22, empty, 8);
        }
        UCHAR fk[48], fin[4 + 48], th2[48];
        TranscriptHash(t, th2);
        ExpandLabel(t, t->CHs, "finished", NULL, 0, fk, t->HashLen);
        fin[0] = 20; Put24(fin + 1, t->HashLen);
        Hmac(t, fk, t->HashLen, th2, t->HashLen, NULL, 0, fin + 4);
        st = SendRecord(t, 22, fin, 4 + t->HashLen);
        if (!NT_SUCCESS(st)) { Fail(t, "The connection was lost during the secure handshake."); goto out; }
        SetKeys(t, &t->Write, cap);
        SetKeys(t, &t->Read, sap);
    }
    DbgPrint("Tls13: %s: connected, suite %04x\n", Host, t->Suite);
    *Out = t;
    return STATUS_SUCCESS;

out:
    strncpy(Error, t->Error[0] ? t->Error : "The secure connection couldn't be set up.", ErrorSize - 1);
    Error[ErrorSize - 1] = 0;
    DbgPrint("Tls13: %s: %s\n", Host, Error);
    if (st == STATUS_UNSUCCESSFUL && t->SocketError) st = t->SocketError == STATUS_IO_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_CONNECTION_RESET;
    ExFreePool(t->Hs);
    memset(t, 0, sizeof(*t));
    ExFreePool(t);
    return st;
}

/* ------------------------------------------------------------ after the handshake */
NTSTATUS Tls13Send(TLS13 *t, const VOID *Data, ULONG Length, ULONG TimeoutMs)
{
    t->TimeoutMs = TimeoutMs;
    if (t->Failed) return STATUS_CONNECTION_RESET;
    NTSTATUS st = SendRecord(t, 23, Data, Length);
    return NT_SUCCESS(st) ? STATUS_SUCCESS : t->SocketError ? t->SocketError : st;
}

static VOID KeyUpdate(TLS13 *t, DIR *d)
{
    UCHAR next[48];
    ExpandLabel(t, d->Secret, "traffic upd", NULL, 0, next, t->HashLen);
    SetKeys(t, d, next);
}

NTSTATUS Tls13Recv(TLS13 *t, PVOID Buffer, ULONG Length, PULONG Got, ULONG TimeoutMs)
{
    *Got = 0;
    t->TimeoutMs = TimeoutMs;
    while (t->PlainPos >= t->PlainLen) {
        if (t->PeerClosed || t->Failed) return t->Failed ? STATUS_CONNECTION_RESET : STATUS_SUCCESS;
        UCHAR type;
        PUCHAR d;
        ULONG n;
        if (!NextRecord(t, &type, &d, &n)) {
            if (t->SocketError == STATUS_IO_TIMEOUT) return STATUS_IO_TIMEOUT;
            if (t->PeerClosed) return STATUS_SUCCESS;          /* the server just closed the TCP connection */
            return STATUS_CONNECTION_RESET;
        }
        if (type == 23) {
            memcpy(t->Plain, d, n);
            t->PlainPos = 0;
            t->PlainLen = n;
        } else if (type == 21) {
            AlertText(t, d, n);
        } else if (type == 22) {
            /* NewSessionTicket (ignored) and KeyUpdate */
            if (t->HsLen + n <= HS_MAX) { memcpy(t->Hs + t->HsLen, d, n); t->HsLen += n; }
            while (t->HsLen >= 4 && t->HsLen >= 4 + Get24(t->Hs + 1)) {
                ULONG ml = 4 + Get24(t->Hs + 1);
                if (t->Hs[0] == 24 && ml == 5) {
                    BOOLEAN asked = t->Hs[4] == 1;
                    KeyUpdate(t, &t->Read);
                    if (asked) {
                        UCHAR ku[5] = { 24, 0, 0, 1, 0 };
                        SendRecord(t, 22, ku, 5);
                        KeyUpdate(t, &t->Write);
                    }
                }
                DropMessage(t, ml);
            }
        }
        Consume(t);
    }
    ULONG take = MIN(Length, t->PlainLen - t->PlainPos);
    memcpy(Buffer, t->Plain + t->PlainPos, take);
    t->PlainPos += take;
    *Got = take;
    return STATUS_SUCCESS;
}

VOID Tls13Close(TLS13 *t)
{
    if (!t) return;
    if (!t->Failed && t->Write.On) {
        static const UCHAR closeNotify[2] = { 1, 0 };
        t->TimeoutMs = 500;
        SendRecord(t, 21, closeNotify, 2);
    }
    ExFreePool(t->Hs);
    memset(t, 0, sizeof(*t));
    ExFreePool(t);
}

