# Galaxy S10e (beyond0lte) modem firmware — reverse engineering notes

The `radio` partition is `/dev/disk/by-partlabel/radio` (sda16, 50 MiB).  Copied from the phone to
`radio_s10e.img`.  TOC (32-byte entries):
- TOC 0x0, CP addr 0x40008000, size 0x410
- BOOT 0x420, CP addr 0x40000000, size 0x1ff0
- MAIN 0x2420, CP addr 0x40010000, size 0x2637d90 (40,074,640 bytes)
- VSS 0x263a1c0, CP addr 0x47800000, size 0x5dfbc0
- NV 0x0, CP addr 0x45600000, size 0x100000 (the NV is loaded from `/var/lib/exynos-cp/nv_data.bin` by
  exynos-cpboot, not from the radio partition)
- OFFSET 0x7aa00

MAIN strings (evidence of eSIM and SAP):
- `usim_ESIMApplication.c`, `usim_SimAccessProfile.c`, `usim_TerminalProfile.c`
- ISD-R AID `A0000005591010FFFFFFFF8900000100` at file offset 0xad1518
- `[USIM_%d] [ESIM] ...` (SelectEcasdApplication, SelectIsdrApplication, read EID, profile records,
  OpenChannel, profileType, MnoProfile, etc.)
- `+ESIM` AT command: `AtiParsePlusESIM`, `AtiRspPlusESIM`, `+ESIM:3,NA`, `+ESIM:2,OK`, `+ESIM: %d`,
  `A+ESIM:%1d,OK`, `A+ESIM:2,OK`, `AT+ESIM allocation fail`
- `EsimNoDummyProfile`, `EsimDisable`, `EsimNoProfile`, `EsimAllDisabled`, "Start Emergency camping because
  esim state is disabled with no profile."
- SIPC strings: `[SIPC_0_SEC] Esim disable & no dummy profile`, `sipcProcNsSimAppsInfoRsp ... EsimDisable ...
  EsimNoProfile ... EsimNoDummyProfile`.
- NV data management names: `eSimDataManagement`, `eSimAuthRspMsg`, `eSimDataRspMsg`, `eSimReadAllMmDataRspMsg`,
  `eSimGsmUmtsSecLocIds`, etc.
- The AP-side `exynos-cpd` implements AT commands via IPC.  It does not implement `+ESIM` (returns
  `+CME ERROR: 4` for unknown commands).  We patched it to accept an optional `<pathid>` on `+CRSM` so we could
  read the GSM ADF (7F20) as well as the USIM ADF (7FFF).

S10e SIM observations (AT+CRSM via the patched exynos-cpd):
- EF_IMSI (6F07) under the USIM ADF: `082926303317731940` (9 bytes).
- EF_ICCID (2FE2): `989434000600841940F4` (10 bytes) -> ICCID 8949430060004891044 (LycaMobile Germany,
  operator 26203, roaming on 42502).
- EF_KEYS (6F20) under the USIM ADF: 6A82 (not present).  Under the GSM ADF (7F20): 9-byte file
  `481D778D9AB4B3AE00`; the USIM ADF's 6F20 was `463737B756340DF100` (9 bytes).  GSM 11.11 EF_KEYS is
  Kc (8 bytes) + sequence number (1 byte), not the Ki.
- The SIM's Ki is not readable as a file; it is used internally by the SIM's AUTHENTICATE.

Next reverse-engineering step: find the IPC messages used by the `+ESIM` ATI handler (and the SAP group 0x12)
so the AP can install a profile into the modem's eSIM data management or lend it a software eUICC.

## SAP (SIPC group 0x12) — the AP-side SIM/eUICC APDU path

The S10e modem firmware implements the Bluetooth SIM Access Profile (SAP) server in the USIM task
(`usim_SimAccessProfile.c`, `sipcSapCmdHandle.c`, `sipcNsSapMsgHandle.c`).  The AP can reach the
modem's SIM/eUICC through the SAP IPC group 0x12.  Strings observed:

- `[SIPC_0_SAP] Rx Sap Connect GET (Id=0x%X, MaxSize=%d)`
- `[SIPC_0_SAP] Rx Sap Status GET`
- `[SIPC_0_SAP] Rx SIM Power GET (Mode=0x%X`
- `[SIPC_0_SAP] Rx Transfer APDU GET (data length=0x%X)`
- `[SIPC_0_SAP] Rx ATR SAP GET`
- `[SIPC_0_SAP] Rx SIM Card Reader Status GET`
- `[SIPC_0_SAP] Rx Set Transport Protocol GET : not support`
- `[SIPC_0_SAP] Tx Sap Connect RSP (Id=0x%X, status=%d,MaxSize=%d)`
- `[SIPC_0_SAP] Tx Sap Disconnect NTF`
- `[SIPC_0_SAP] Tx SAP Status RSP (Status=%d)`
- `[SIPC_0_SAP] Tx SAP Sim power RSP (result = %d, MsgId = 0x%X)`
- `[SIPC_0_SAP] Tx SAP Transfer APDU RSP (response len=%d)`
- `[SIPC_0_SAP] Tx ATR SAP RSP (Result code=0x%X, ATR len=%d)`
- `[SIPC_0_SAP] Tx SAP Transfer Card Reader Status RSP (result = %d, status = 0x%X)`
- `[SIPC_0_SAP] Tx NS_SIM_TRANSFER_APDU_REQ (Data len=%d)`
- `[SIPC_0_SAP] Tx NS_SIM_TRANSFER_CARD_READER_STATUS_REQ`
- `[SIPC_0_SAP] Tx NS_SIM_POWER_CHANGE_REQ (Type=0x%X)`

The USIM task has `[USIM_%d] [SAP]DecodeAtCmdCSIMReqMsg`, `[USIM_%d] [UICC APDU CMD]`, and
`[USIM_%d] [UICC APDU RSP]`, i.e. the SAP server forwards APDUs to the UICC/eUICC and returns
responses.  This is the AP's path to the modem's SIM/eUICC APDU interface, and it can be used to
talk to a software eUICC if the modem has one.

Experiment plan (when the S10e is online):
1. Send `12 <index> <type> <payload>` via the exynos-cpd command FIFO
   (`/var/lib/exynos-cp/cmd`) and watch `/tmp/ipc.log` (we patched exynos-cpd to log all IPC RX
   frames there).
2. Try SAP Connect with Id=1, MaxSize=0x100 (payload `0100000000010000` or `0100000000000000`).
3. Try SAP Status, SIM Power, Transfer APDU (e.g. SELECT MF `00A40004023F00`), Transfer ATR.
4. Once the SAP message indices are confirmed, add a `+CSIM` handler to exynos-cpd that forwards
   APDUs to the SAP server, then use lpac with the AT backend to download/enable profiles.

## EFS / eSIM key extraction plan (when the S10e is online)

The S10e's `efs` partition (`/dev/disk/by-partlabel/efs`, sda3) holds modem NV data and possibly the
eSIM profile records and the modem's eUICC certificate/private key.  When the phone is online:
1. `sudo dd if=/dev/disk/by-partlabel/efs of=/tmp/efs.img bs=1M` and copy it to the Mac.
2. Search for X.509 certificates (`openssl asn1parse` / `binwalk`) and for EC private keys
   (`BEGIN EC PRIVATE KEY`, DER `30 77 02 01 01 04 20 ...`).
3. Look for the eUICC certificate chain and the EUM certificate.  If the modem's soft eUICC has a
   production EUM key, it is likely in a profile record or an NV item.
4. Also check `/var/lib/exynos-cp/nv_data.bin` and any eSIM profile data files.
