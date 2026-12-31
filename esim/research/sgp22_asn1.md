# SGP.22 ASN.1 notes (AUTOMATIC TAGS)

The RSPDefinitions module uses `AUTOMATIC TAGS`.  This changes the wire encoding of every CHOICE and every
SEQUENCE component that has no explicit tag:

- `AuthenticateServerResponse ::= [56] CHOICE { authenticateResponseOk ..., authenticateResponseError ... }`
  is encoded as BF38 followed by A0 (ok) or A1 (error), with the SEQUENCE content directly after the A0/A1 tag.
  (A plain SEQUENCE 0x30 after BF38 is wrong and the SM-DP+ decodes it as (None, None) / "Invalid".)
- `CtxParams1 ::= CHOICE { ctxParamsForCommonAuthentication CtxParamsForCommonAuthentication }` is encoded as
  A0 followed by the SEQUENCE content of `ctxParamsForCommonAuthentication`.
- `CtxParamsForCommonAuthentication` fields: `matchingId` [0] (0x80) with UTF8String content; `deviceInfo` [1]
  (0xA1) with SEQUENCE content.
- `DeviceInfo` fields: `tac` [0] (0x80) with 4 bytes; `deviceCapabilities` [1] (0xA1) with SEQUENCE content;
  `imei` [2] (0x82) optional.
- `EuiccSigned1` fields: `transactionId` [0] (0x80), `serverAddress` [3] (0x83), `serverChallenge` [4] (0x84),
  `euiccInfo2` [34] (BF22), `ctxParams1` (CHOICE, A0).
- `EUICCInfo2` fields with explicit tags [1]..[10] are 0x81..0xAA; `ppVersion` and `sasAcreditationNumber` are
  universal OCTET STRING (0x04) and UTF8String (0x0C) in the current spec, as confirmed by freeEUICC test
  vectors.
- The eUICC certificate must have SubjectKeyIdentifier and AuthorityKeyIdentifier (AKI) extensions; the
  SM-DP+ reads the AKI to find the EUM certificate.
- ECDSA signatures are raw r||s (64 bytes for P-256), not DER.

With these fixes, a local `osmo-smdpp.py` test SM-DP+ accepted our AuthenticateClient and returned
profileMetadata/smdpSigned2/smdpSignature2/smdpCertificate.  The full ES9+ flow is in the tests.
