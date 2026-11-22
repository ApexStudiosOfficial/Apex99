#!/usr/bin/env python3
"""pesign.py KEY.pem CERT.der IN.efi OUT.efi - Authenticode-sign a UEFI PE image (SHA-256), Milestone 32.

Secure Boot (through shim, or the firmware's own db) checks an Authenticode signature: a PKCS#7
SignedData whose content is a SpcIndirectDataContent holding the image's digest, in the PE's
certificate table. This writes one, signed with our own key (secureboot/), so shim accepts the
ApexOS boot manager once that key is enrolled with MokManager.

Only Python's `cryptography` package is needed (for the RSA signature); the DER is put together here.
"""
import hashlib, struct, sys
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import padding

# ------------------------------------------------------------------ DER
def tlv(tag, body):
    n = len(body)
    if n < 0x80: ln = bytes([n])
    else:
        b = n.to_bytes((n.bit_length() + 7) // 8, 'big')
        ln = bytes([0x80 | len(b)]) + b
    return bytes([tag]) + ln + body

def seq(*items): return tlv(0x30, b''.join(items))
def set_(*items): return tlv(0x31, b''.join(sorted(items)))
def octets(b): return tlv(0x04, b)
def integer(v):
    b = v.to_bytes((v.bit_length() + 8) // 8 or 1, 'big', signed=False)
    return tlv(0x02, b)
def null(): return b'\x05\x00'
def ctx(n, body, constructed=True): return tlv((0xA0 if constructed else 0x80) | n, body)
def oid(dotted):
    parts = [int(x) for x in dotted.split('.')]
    out = bytes([parts[0] * 40 + parts[1]])
    for p in parts[2:]:
        enc = [p & 0x7F]
        p >>= 7
        while p: enc.append(0x80 | (p & 0x7F)); p >>= 7
        out += bytes(reversed(enc))
    return tlv(0x06, out)

SHA256 = seq(oid('2.16.840.1.101.3.4.2.1'), null())
RSA = seq(oid('1.2.840.113549.1.1.1'), null())
SPC_INDIRECT_DATA = '1.3.6.1.4.1.311.2.1.4'
SPC_PE_IMAGE_DATA = '1.3.6.1.4.1.311.2.1.15'
SPC_SP_OPUS_INFO = '1.3.6.1.4.1.311.2.1.12'
SPC_STATEMENT_TYPE = '1.3.6.1.4.1.311.2.1.11'
SPC_INDIVIDUAL = '1.3.6.1.4.1.311.2.1.21'

# ------------------------------------------------------------------ the image's Authenticode digest
def pe_layout(d):
    pe = struct.unpack_from('<I', d, 0x3C)[0]
    assert d[pe:pe + 4] == b'PE\0\0', 'not a PE file'
    nsec = struct.unpack_from('<H', d, pe + 6)[0]
    optsz = struct.unpack_from('<H', d, pe + 20)[0]
    opt = pe + 24
    magic = struct.unpack_from('<H', d, opt)[0]
    plus = magic == 0x20B
    checksum = opt + 64
    dirs = opt + (112 if plus else 96)
    certdir = dirs + 4 * 8
    hdrsize = struct.unpack_from('<I', d, opt + 60)[0]
    secs = []
    for i in range(nsec):
        s = opt + optsz + i * 40
        rawsize, rawptr = struct.unpack_from('<II', d, s + 16)
        if rawsize: secs.append((rawptr, rawsize))
    return checksum, certdir, hdrsize, sorted(secs)

def authenticode_digest(d):
    checksum, certdir, hdrsize, secs = pe_layout(d)
    h = hashlib.sha256()
    h.update(d[:checksum])
    h.update(d[checksum + 4:certdir])
    h.update(d[certdir + 8:hdrsize])
    end = hdrsize
    for ptr, size in secs:
        h.update(d[ptr:ptr + size])
        end = max(end, ptr + size)
    certoff, certsize = struct.unpack_from('<II', d, certdir)
    tail_end = certoff if certoff else len(d)
    if end < tail_end: h.update(d[end:tail_end])
    return h.digest()

# ------------------------------------------------------------------ signing
def sign(keyfile, certfile, src, dst):
    d = bytearray(open(src, 'rb').read())
    checksum, certdir, _, _ = pe_layout(d)
    if struct.unpack_from('<II', d, certdir)[1]:
        raise SystemExit('pesign: %s is signed already' % src)
    while len(d) % 8: d += b'\0'                       # the table starts 8-byte aligned
    digest = authenticode_digest(bytes(d))

    certder = open(certfile, 'rb').read()
    cert = x509.load_der_x509_certificate(certder)
    key = serialization.load_pem_private_key(open(keyfile, 'rb').read(), password=None)

    obsolete = '<<<Obsolete>>>'.encode('utf-16-be')
    pe_image_data = seq(tlv(0x03, b'\x00'), ctx(0, ctx(2, ctx(0, obsolete, constructed=False))))
    indirect = seq(seq(oid(SPC_PE_IMAGE_DATA), pe_image_data), seq(SHA256, octets(digest)))
    # the message digest covers SpcIndirectDataContent's contents, not its outer tag and length
    body = indirect[2:] if indirect[1] < 0x80 else indirect[2 + (indirect[1] & 0x7F):]
    md = hashlib.sha256(body).digest()

    attrs = [
        seq(oid('1.2.840.113549.1.9.3'), set_(oid(SPC_INDIRECT_DATA))),           # contentType
        seq(oid(SPC_SP_OPUS_INFO), set_(seq())),
        seq(oid(SPC_STATEMENT_TYPE), set_(seq(oid(SPC_INDIVIDUAL)))),
        seq(oid('1.2.840.113549.1.9.4'), set_(octets(md))),                       # messageDigest
    ]
    signed_attrs = set_(*attrs)                        # signed as a SET (tag 0x31) ...
    signature = key.sign(signed_attrs, padding.PKCS1v15(), hashes.SHA256())
    signer = seq(integer(1),
                 seq(cert.issuer.public_bytes(), integer(cert.serial_number)),
                 SHA256,
                 ctx(0, signed_attrs[2:] if signed_attrs[1] < 0x80 else signed_attrs[2 + (signed_attrs[1] & 0x7F):]),  # ... stored as [0]
                 RSA,
                 octets(signature))
    signed_data = seq(integer(1), set_(SHA256),
                      seq(oid(SPC_INDIRECT_DATA), ctx(0, indirect)),
                      ctx(0, certder),
                      set_(signer))
    pkcs7 = seq(oid('1.2.840.113549.1.7.2'), ctx(0, signed_data))

    wc = struct.pack('<IHH', 8 + len(pkcs7), 0x0200, 0x0002) + pkcs7     # WIN_CERTIFICATE, PKCS#7
    while len(wc) % 8: wc += b'\0'
    struct.pack_into('<II', d, certdir, len(d), len(wc))
    d += wc
    # the PE checksum (UEFI doesn't check it, but tools do)
    struct.pack_into('<I', d, checksum, 0)
    s = 0
    for i in range(0, len(d) - 1, 2):
        s += d[i] | (d[i + 1] << 8)
        s = (s & 0xFFFF) + (s >> 16)
    if len(d) % 2: s += d[-1]; s = (s & 0xFFFF) + (s >> 16)
    struct.pack_into('<I', d, checksum, (s & 0xFFFF) + len(d))
    open(dst, 'wb').write(d)

def keygen(keyfile, certfile, name):
    """a new RSA-2048 signing key and its self-signed certificate (what MokManager enrolls)"""
    import datetime
    from cryptography.hazmat.primitives.asymmetric import rsa
    from cryptography.x509.oid import NameOID, ExtendedKeyUsageOID
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, name)])
    now = datetime.datetime(2026, 1, 1, tzinfo=datetime.timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(subject).issuer_name(subject).public_key(key.public_key())
            .serial_number(x509.random_serial_number()).not_valid_before(now)
            .not_valid_after(now + datetime.timedelta(days=365 * 30))
            .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
            .add_extension(x509.KeyUsage(True, False, False, False, False, False, False, False, False), critical=True)
            .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.CODE_SIGNING]), critical=False)
            .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
            .sign(key, hashes.SHA256()))
    open(keyfile, 'wb').write(key.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8,
                                                serialization.NoEncryption()))
    open(certfile, 'wb').write(cert.public_bytes(serialization.Encoding.DER))

if __name__ == '__main__':
    if len(sys.argv) == 5 and sys.argv[1] == '--keygen':
        keygen(sys.argv[2], sys.argv[3], sys.argv[4])
    elif len(sys.argv) == 5:
        sign(*sys.argv[1:])
    else:
        raise SystemExit(__doc__)
