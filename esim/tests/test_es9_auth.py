#!/usr/bin/env python3
"""ES9+ InitiateAuthentication -> AuthenticateClient test against a test SM-DP+.

Run against the local osmo-smdpp.py:
  cd pysim && python3 osmo-smdpp.py -s -p 8443 -H 127.0.0.1 --smdp-address testsmdpplus1.example.com &
  python3 esim/tests/test_es9_auth.py --url http://127.0.0.1:8443 --matching-id TS48v5_SAIP2.3_NoBERTLV

The test uses the SGP.26 test EUM (89049032/dd3da2, NIST) and the test CI root, so it runs without hardware.
It checks that our AuthenticateServerResponse uses the AUTOMATIC TAGS encoding and that the SM-DP+
returns profileMetadata.
"""
import argparse
import base64
import datetime
import json
import os
import sys
import urllib.request

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.hazmat.primitives.asymmetric.utils import decode_dss_signature, encode_dss_signature
from cryptography.x509.oid import NameOID, ObjectIdentifier

HERE = os.path.dirname(os.path.abspath(__file__))
FIX = os.path.join(HERE, 'fixtures')


def tlv(tag, value):
    tag_bytes = tag.to_bytes(2, 'big') if tag > 0xff else bytes([tag])
    l = len(value)
    if l < 128:
        lb = bytes([l])
    elif l < 256:
        lb = bytes([0x81, l])
    elif l < 65536:
        lb = bytes([0x82]) + l.to_bytes(2, 'big')
    else:
        lb = bytes([0x83]) + l.to_bytes(3, 'big')
    return tag_bytes + lb + value


def seq(*items):
    return tlv(0x30, b''.join(items))


def ctx(n, v):
    return tlv(0x80 | n, v)


def octet(b):
    return tlv(0x04, b)


def utf8(s):
    return tlv(0x0c, s.encode())


def der_to_raw(der_sig):
    r, s = decode_dss_signature(der_sig)
    return r.to_bytes(32, 'big') + s.to_bytes(32, 'big')


def raw_to_der(raw_sig):
    r = int.from_bytes(raw_sig[:32], 'big')
    s = int.from_bytes(raw_sig[32:], 'big')
    return encode_dss_signature(r, s)


def parse_tlv(data, off=0):
    tag = data[off]
    off += 1
    if tag & 0x1f == 0x1f:
        tag = (tag << 8) | data[off]
        off += 1
    l = data[off]
    off += 1
    if l & 0x80:
        n = l & 0x7f
        l = int.from_bytes(data[off:off + n], 'big')
        off += n
    return tag, data[off:off + l], off + l


def parse_seq(data):
    tag, val, _ = parse_tlv(data)
    assert tag == 0x30
    out = {}
    off = 0
    while off < len(val):
        t, v, off = parse_tlv(val, off)
        out[t] = v
    return out


def make_euicc_cert(eum_cert, eum_key, eid):
    now = datetime.datetime.now(datetime.timezone.utc)
    key = ec.generate_private_key(ec.SECP256R1())
    subject = x509.Name([
        x509.NameAttribute(NameOID.COUNTRY_NAME, 'ES'),
        x509.NameAttribute(NameOID.ORGANIZATION_NAME, 'RSP Test EUM'),
        x509.NameAttribute(NameOID.SERIAL_NUMBER, eid),
        x509.NameAttribute(NameOID.COMMON_NAME, 'Test eUICC'),
    ])
    b = x509.CertificateBuilder().subject_name(subject).issuer_name(eum_cert.subject)
    b = b.public_key(key.public_key()).serial_number(x509.random_serial_number())
    b = b.not_valid_before(now - datetime.timedelta(days=1))
    b = b.not_valid_after(now + datetime.timedelta(days=3650))
    b = b.add_extension(x509.KeyUsage(digital_signature=True, content_commitment=False,
                                      key_encipherment=False, data_encipherment=False,
                                      key_agreement=False, key_cert_sign=False, crl_sign=False,
                                      encipher_only=False, decipher_only=False), critical=True)
    b = b.add_extension(x509.CertificatePolicies([
        x509.PolicyInformation(ObjectIdentifier('2.23.146.1.2.1.1'), None)]), critical=True)
    b = b.add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
    b = b.add_extension(x509.AuthorityKeyIdentifier.from_issuer_public_key(eum_cert.public_key()),
                        critical=False)
    cert = b.sign(eum_key, hashes.SHA256())
    return key, cert


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--url', default='http://127.0.0.1:8443')
    ap.add_argument('--server', default='testsmdpplus1.example.com')
    ap.add_argument('--matching-id', default='TS48v5_SAIP2.3_NoBERTLV')
    ap.add_argument('--eid', default='89049032000000000000000000000001')
    args = ap.parse_args()

    ci_root = x509.load_der_x509_certificate(open(os.path.join(FIX, 'test_ci_nist.der'), 'rb').read())
    ci_id = ci_root.extensions.get_extension_for_oid(
        x509.oid.ExtensionOID.SUBJECT_KEY_IDENTIFIER).value.digest
    eum_cert = x509.load_pem_x509_certificate(open(os.path.join(FIX, 'eum_nist.pem'), 'rb').read())
    eum_key = serialization.load_pem_private_key(open(os.path.join(FIX, 'eum_nist.key'), 'rb').read(),
                                                 password=None)
    euicc_key, euicc_cert = make_euicc_cert(eum_cert, eum_key, args.eid)
    euicc_der = euicc_cert.public_bytes(serialization.Encoding.DER)
    eum_der = eum_cert.public_bytes(serialization.Encoding.DER)

    # EUICCInfo2: profileVersion, svn, firmware, extCardResource (BER-TLV), uiccCapability,
    # rspCapability, CI key IDs, ppVersion, sasAcreditationNumber.
    info2 = tlv(0xbf22, b''.join([
        ctx(1, b'\x02\x02\x00'),
        ctx(2, b'\x02\x02\x02'),
        ctx(3, b'\x01\x00\x00'),
        ctx(4, b'\x81\x01\x00\x82\x04\x00\x08\x00\x00\x83\x04\x00\x00\x80\x00'),
        tlv(0x85, b'\x00\x68'),
        tlv(0x88, b'\x00\xc0'),
        tlv(0xa9, octet(ci_id)),
        tlv(0xaa, octet(ci_id)),
        octet(b'\x02\x00\x00'),
        utf8(''),
    ]))
    info1 = tlv(0xbf20, ctx(2, b'\x02\x02\x02') + tlv(0xa9, octet(ci_id)) + tlv(0xaa, octet(ci_id)))
    challenge = os.urandom(16)

    payload = {
        'smdpAddress': args.server,
        'euiccChallenge': base64.b64encode(challenge).decode(),
        'euiccInfo1': base64.b64encode(info1).decode(),
    }
    req = urllib.request.Request(args.url + '/gsma/rsp2/es9plus/initiateAuthentication',
                                 data=json.dumps(payload).encode(),
                                 headers={'User-Agent': 'gsma-rsp-lpad',
                                          'X-Admin-Protocol': 'gsma/rsp/v2.2.2',
                                          'Content-Type': 'application/json'})
    resp = json.loads(urllib.request.urlopen(req, timeout=20).read())
    assert resp.get('header', {}).get('functionExecutionStatus', {}).get('status') == 'Executed-Success', resp
    tid = resp['transactionId']
    serverSigned1 = base64.b64decode(resp['serverSigned1'])
    serverSignature1 = base64.b64decode(resp['serverSignature1'])
    serverCert = base64.b64decode(resp['serverCertificate'])
    ss1 = parse_seq(serverSigned1)
    # The transactionId in serverSigned1 is the raw transaction bytes; the JSON field is its hex string.
    tid_bytes = ss1[0x80]
    server_challenge = ss1[0x84]
    sc = x509.load_der_x509_certificate(serverCert)
    sc.verify_directly_issued_by(ci_root)
    t, sig, _ = parse_tlv(serverSignature1)
    sc.public_key().verify(raw_to_der(sig), serverSigned1, ec.ECDSA(hashes.SHA256()))

    # AUTOMATIC TAGS: CtxParams1 CHOICE alternative [0] (A0); matchingId [0] (80); deviceInfo [1] (A1);
    # tac [0] (80); deviceCapabilities [1] (A1).
    ctx_params = tlv(0xA0, tlv(0x80, args.matching_id.encode()) +
                     tlv(0xA1, tlv(0x80, b'\x00\x00\x00\x00') + tlv(0xA1, b'')))
    euicc_signed1 = seq(ctx(0, tid_bytes), ctx(3, args.server.encode()),
                        ctx(4, server_challenge), info2, ctx_params)
    sig = der_to_raw(euicc_key.sign(euicc_signed1, ec.ECDSA(hashes.SHA256())))
    auth_resp = tlv(0xbf38, tlv(0xA0, euicc_signed1 + tlv(0x5f37, sig) + euicc_der + eum_der))

    payload = {'transactionId': tid, 'authenticateServerResponse': base64.b64encode(auth_resp).decode()}
    req = urllib.request.Request(args.url + '/gsma/rsp2/es9plus/authenticateClient',
                                 data=json.dumps(payload).encode(),
                                 headers={'User-Agent': 'gsma-rsp-lpad',
                                          'X-Admin-Protocol': 'gsma/rsp/v2.2.2',
                                          'Content-Type': 'application/json'})
    body = json.loads(urllib.request.urlopen(req, timeout=20).read())
    print(json.dumps(body, indent=2)[:1200])
    assert body.get('header', {}).get('functionExecutionStatus', {}).get('status') == 'Executed-Success', body
    assert 'profileMetadata' in body and 'smdpSigned2' in body and 'smdpSignature2' in body
    print('OK: AuthenticateClient succeeded')


if __name__ == '__main__':
    main()
