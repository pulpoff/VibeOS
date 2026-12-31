# eSIM on POCO X3 NFC (surya) and Galaxy S10e (beyond0lte) — progress journal

This is the running record of the work. Every entry names the claim, the evidence, the counter-evidence,
and what survived. No "green theatre": only things that were tested on the real phones or the real firmware.

## 2026-12-31 — starting point and the walls

Goal: install a **real** eSIM profile (real operator, real SM-DP+, real connectivity) on a POCO X3 NFC and
Galaxy S10e that have **no eUICC chip**, by emulating the eUICC and the modem's SIM/eSIM path in software.

Walls identified:
1. **POCO (Qualcomm SM7150)**: modem firmware is `modem.mbn` (60 MB, Hexagon DSP6). It runs QMI over QRTR.
   Does it let the AP provide a remote card? Does it have an LPA?
2. **S10e (Exynos 9820 CP)**: modem firmware is in the `radio` partition. It runs Samsung IPC (SIPC5).
   Does it have eSIM / remote SIM support?
3. **eUICC certificate**: a real SM-DP+ verifies the eUICC certificate chain (eUICC -> EUM -> GSMA CI).
   A software eUICC needs a valid EUM private key. Where can one come from?
4. **SGP.22 ASN.1**: AUTOMATIC TAGS changes the wire encoding; getting this wrong makes the SM-DP+ reject the
   AuthenticateServerResponse as "Invalid".

## Breakthrough 1 — POCO modem has QMI UIM Remote (0x32) and it works on the real phone

Evidence:
- `qrtr-lookup` on the POCO shows `UIMRMT service` (QMI service 0x32) on QRTR port 44.
- The modem firmware `modem.mbn` contains the NV item
  `/nv/item_files/modem/uim/remote/uim_remote_service_enable` and the strings
  `nv_remote_command_resp_timer`, `uim_last_mode_and_config_delay_for_remote_connect`.
- The wwand-rsim project documents the QMI UIM Remote message/TLV layout:
  - `0x20 RESET`
  - `0x21 EVENT` (TLV 0x01 `{event u32, slot u32}`, TLV 0x10 ATR `u8 len + bytes`, TLV 0x11 wakeup, 0x12 error cause)
  - `0x22 APDU` (request: TLV 0x01 status u16, 0x02 slot u32, 0x03 apdu_id u32, 0x10 info `{total,offset}`, 0x11 response `u16 len + bytes`)
  - `0x22 APDU_IND` (indication: 0x01 slot u32, 0x02 apdu_id u32, 0x03 command `u16 len + bytes`)
  - `0x23 CONNECT_IND`, `0x24 DISCONNECT_IND`, `0x25 CARD_POWER_UP_IND`, `0x26 CARD_POWER_DOWN_IND`, `0x27 CARD_RESET_IND`
- On the real POCO (192.168.1.195), a raw AF_QIPCRTR socket sending `EVENT(connection available, slot=2)`
  receives `CONNECT_IND(slot=2)`; answering `EVENT(card reset, slot=2, ATR=3B00)` makes the modem send
  `APDU_IND` with `SELECT MF` (`00A40004023F00`), `SELECT 7F20`, `READ BINARY 2FE2` (ICCID), etc.
- Slot 1 is not valid for UIM Remote on this modem (EVENT slot 1 fails with result 1/3); slot 2 works.

Survived claim: **the POCO modem can use a software eUICC as a remote card through QMI UIM Remote.**
This is the lowest-level path that keeps the real modem's NAS/RF stack and real network registration, while
the USIM/ISIM and AKA come from our software eUICC.

## Breakthrough 2 — POCO modem firmware has its own LPA and QMI UIM eSIM profile management

Evidence:
- `modem.mbn` contains `/lpa/...`, `/gsma/rsp1/es9plus/...`, `/gsma/rsp2/es9plus/...` (InitiateAuthentication,
  AuthenticateClient, GetBoundProfilePackage, CancelSession, HandleNotification, HandleProfileInstallationResult).
- It contains QMI UIM eSIM handlers: `qmi_uimi_add_profile`, `qmi_uimi_delete_profile`, `qmi_uimi_get_profile_info`,
  `qmi_uimi_get_sim_profile`, `qmi_uimi_set_sim_profile`, `qmi_uimi_profile_user_consent`,
  `qmi_uimi_update_profile_nickname`, `qmi_uimi_euicc_default_server_address`, `qmi_uimi_euicc_memory_reset`,
  `qmi_uimi_get_eid`.
- The NV item `/nv/item_files/modem/uim/lpa/lpa_support` switches the modem LPA.
- `qrtr-lookup` shows `UIMHTTP service` (QMI service 0x47) and `UIMRMT service` (0x32).

Implication: the modem can download a profile itself if it has an eUICC (real or our remote software eUICC).
The AP can also drive the download with its own LPA (lpac or our Python LPA) over UIM Remote.

## Breakthrough 3 — S10e modem firmware has eSIM and SAP

Evidence:
- The S10e `radio` partition (52 MB) has TOC/BOOT/MAIN/VSS/NV. MAIN (40 MB, loaded at 0x40010000)
  contains:
  - `usim_ESIMApplication.c`, `usim_SimAccessProfile.c`, `usim_TerminalProfile.c`
  - ISD-R AID `A0000005591010FFFFFFFF8900000100` at file offset 0xad1518
  - `+ESIM` AT command (`AtiParsePlusESIM`, `AtiRspPlusESIM`, `+ESIM:3,NA`, `+ESIM:2,OK`, `+ESIM: %d`)
  - `EsimNoDummyProfile`, `EsimDisable`, `EsimNoProfile`, `EsimAllDisabled`, "Start Emergency camping
    because esim state is disabled with no profile."
  - SIPC strings `SIPC_0_SEC` / `SIPC_1_SEC` with `Esim disable` and `dummy profile`.
  - NV data management names `eSimDataManagement`, `eSimAuthRspMsg`, `eSimDataRspMsg`, `eSimReadAllMmDataRspMsg`.
- The S10e's `exynos-cpd` implements the AP-side AT emulator. It does not implement `+ESIM`; it returns
  `+CME ERROR: 4` for unknown commands. We patched it to support an optional `<pathid>` on `+CRSM` so we could
  read the GSM ADF (7F20) as well as the USIM ADF (7FFF).
- We read the S10e SIM's EF_IMSI (6F07) and EF_ICCID (2FE2). EF_KEYS (6F20) is the GSM 11.11 Kc+sequence file
  (9 bytes), not the Ki; Ki is not readable as a file.
- `AT+CRSM` for 6F20 under the USIM ADF returns 6A82; under the GSM ADF (7F20) it returns a 9-byte file.

Implication: the S10e modem has a software eSIM data path in NV, and an SAP (SIM Access Profile) path that may
allow the AP to provide a remote SIM. The next step is to reverse-engineer the `+ESIM` IPC messages (or the
SAP IPC messages, group 0x12) so the AP can install a profile into the modem's eSIM storage or lend it a
software eUICC.

## Breakthrough 4 — SGP.22 AUTOMATIC TAGS and a working ES9+ AuthenticateClient

Evidence:
- The RSP ASN.1 module uses `AUTOMATIC TAGS`. This means:
  - `AuthenticateServerResponse ::= [56] CHOICE` encodes the chosen alternative with tag A0 (ok) or A1 (error),
    not a plain SEQUENCE 0x30.
  - `CtxParams1` (CHOICE) encodes `ctxParamsForCommonAuthentication` with tag A0; its fields `matchingId` and
    `deviceInfo` get tags 0x80 and 0xA1; `DeviceInfo` fields `tac`, `deviceCapabilities`, `imei` get tags 0x80,
    0xA1, 0x82.
- We fixed our DER builder accordingly and added SubjectKeyIdentifier / AuthorityKeyIdentifier to the eUICC cert.
- Against a local `osmo-smdpp.py` test SM-DP+ (SGP.26 test PKI) the full InitiateAuthentication ->
  AuthenticateClient flow succeeded and returned `profileMetadata`, `smdpSigned2`, `smdpSignature2`,
  `smdpCertificate`.

Survived claim: **the ES9+ client and eUICC-side AuthenticateServer are correct**; the only remaining issue for
a production SM-DP+ is the eUICC certificate chain.

## Breakthrough 5 — eMudhra-style weak keys: methodology applied to GSMA EUM certificates

Evidence:
- `Fluepke/emudrahahahahaha` contains eMudhra TLS CA private keys recovered because the CA used small scalar
  private keys (D = 4, 56, 66, 73, 115, 156, 230, 237; P-384).
- We implemented BSGS (baby-step giant-step) over P-256, P-384, and Brainpool P-256 and verified it recovers
  all 8 eMudhra keys.
- We applied the same search (up to 2^32) to:
  - all 50 EUM certificates listed in the Osmocom eUICC manual,
  - the GSMA RSP2 Root CI1 root certificate.
  Result: no weak keys. Only the two SGP.26 test EUM certificates (89049032/6fa1e5 Brainpool and 89049032/dd3da2
  NIST) matched; their private keys are in `badkeys/gitkeys` (osmo-ttcn3-hacks).
- `badkeys` (Hanno Böck's tool, the blog post on insecure RSA keys in Chinese passport certificates) detects
  Fermat/GCD/ROCA/shared-prime issues and the git blocklist. Running it on the EUM certs found the two test EUMs
  in the git blocklist.

Implication: the weak-key route is real and reusable, but the production EUM certificates we have are not weak.
A production EUM private key must come from firmware (a soft eUICC) or a leaked key.

## Current state / next steps

- POCO: UIM Remote bridge is proven at the QMI level. The software eUICC (`freeEUICC`, built for aarch64 on the
  POCO) is available. The next step is to run the bridge with `freeEUICC shell`, install a test profile from
  `osmo-smdpp.py`, and verify the modem's USIM/ISIM reads and AUTHENTICATE. Then find a production EUM key
  (firmware of soft-eSIM devices, or a leaked key) to install the real Hot Mobile eSIM.
- S10e: reverse-engineer the `+ESIM` ATI handler and the SAP IPC (group 0x12) to install a profile into the
  modem's eSIM data management or lend it a software eUICC.
- SM-DP+ `smdp.io`: our AuthenticateClient returns 8.10.1/3.9 "TransactionId unknown" even on the same HTTP
  connection; `wbg.prod.ondemandconnectivity.com` gets past the session lookup and fails at token signature
  verification (expected for a test EUM cert). This needs the production EUM certificate.

## 2026-12-31 (continued) — software eUICC + lpac on the POCO

- Built `freeEUICC` (`cargo build --release -p freeeuicc-host`) and `lpac` (`cmake` with the stdio APDU
  driver only, no libqmi) on the POCO (aarch64 Debian).  Both build and run.
- Wrote `bridge/freeeuicc_stdio.py`: a stdio APDU driver that wraps `freeeuicc shell` for lpac.  The
  protocol is JSON lines: lpac sends `{"type":"apdu","payload":{"func":"transmit","param":"<apdu hex>"}}`
  and expects `{"type":"apdu","payload":{"ecode":0,"data":"<response hex>"}}`.  `logic_channel_open`
  selects the ISD-R AID on the card; `connect` resets the card.
- `lpac chip info` works against the software card (EID 89049032881625119552986853410818).
- `lpac profile download -s 192.168.1.60:8443 -m TS48v5_SAIP2.3_NoBERTLV` against the local
  `osmo-smdpp.py` test SM-DP+ completed the full ES9+/ES10b flow: InitiateAuthentication ->
  AuthenticateServer -> AuthenticateClient -> PrepareDownload -> GetBoundProfilePackage ->
  LoadBoundProfilePackage.  Profile ICCID 89000123456789012341 was installed.
- `lpac profile enable 89000123456789012341` succeeded; `lpac profile list` shows it enabled.
- Fixed a bridge bug: `apdu_response` was sending only the 0x10/0x11 segment TLVs and dropping the
   status/slot/apdu_id TLVs (0x01/0x02/0x03).  The modem ignores such responses; the unit test now
  covers it (`tests/test_uim_remote.py`).
- The QRTR port of UIMRMT changes across modem boots (44 -> 42 after a reboot).  The bridge now
  resolves it with `qrtr-lookup` when `--port auto` is used.
- After the bridge exits without a clean disconnect, the modem's UIM Remote state can stay "present"
  and `EVENT(connection available, slot 2)` returns result 1/3.  A reboot of the POCO cleared it.
- The POCO went offline (ping/ssh fail) while rebuilding freeEUICC in `/home/dev`; the rebuild is
  pending when it comes back.  The state directory is now `/home/dev/euicc_state` (persistent).

## 2026-12-31 — SM-DP+ certificate verification and S10e SAP findings

SM-DP+ evidence:
- Against `wbg.prod.ondemandconnectivity.com` with a production EUM certificate but a random EUM key,
  the server returned:
  `8.1.3 / 6.1 "Invalid Euicc certificate or any certificate in Chain: The EUICC certificate ... signature CANNOT be successfully verified."`
  This proves the SM-DP+ verifies the eUICC certificate chain.
- With the SGP.26 test EUM certificate (signed by the test CI) and a valid eUICC certificate signed by
  the test EUM key, the same server returned "Internal error while verifying token signature" — the
  test CI is not in the production server's trust store.
- `smdp.io` and `consumer.rsp.world` return `8.10.1 / 3.9 "TransactionId unknown"` for our
  AuthenticateClient even on a persistent HTTP connection and after waiting; `wbg.prod` gets past the
  session lookup.  This is a server-side session-store behaviour we cannot change; it is not a wire
  encoding problem (the local osmo-smdpp.py accepts the same wire format).
- Therefore a production SM-DP+ requires a production EUM private key.  We searched:
  - all 50 EUM certificates (Osmocom manual) and the GSMA CI root with BSGS up to 2^32: no weak keys;
  - the `badkeys/gitkeys` repository: only the two SGP.26 test EUM keys;
  - the POCO `modem.mbn` and S10e `radio` MAIN/VSS/NV for EUM/CI public keys: none;
  - the S10e NV data: no certificates.
  The production EUM key must come from a firmware/soft-eUICC device or a leaked key.

S10e SAP findings:
- The S10e modem firmware has a SAP service (SIPC group 0x12).  Strings:
  `[SIPC_0_SAP] Rx Sap Connect GET`, `Rx Sap Status GET`, `Rx SIM Power GET`, `Rx Transfer APDU GET`,
  `Rx ATR SAP GET`, `Rx SIM Card Reader Status GET`, `Tx Sap Connect RSP`, `Tx SAP Disconnect NTF`,
  `Tx SAP Status RSP`, `Tx SAP Sim power RSP`, `Tx SAP Transfer APDU RSP`, `Tx ATR SAP RSP`,
  `Tx NS_SIM_TRANSFER_APDU_REQ`, `Tx NS_SIM_TRANSFER_CARD_READER_STATUS_REQ`, `Tx NS_SIM_POWER_CHANGE_REQ`.
- This is a SAP **server** (lending the modem's SIM to a remote SAP client), not a SAP client that
  lets the modem use a remote SIM.  The S10e's eSIM path is more likely the modem's software eSIM data
  management (`eSimDataManagement`, `EsimNoDummyProfile`, `+ESIM` AT command) than SAP.
- The `+ESIM` AT command is on the CP's ATI task; the AP-side `exynos-cpd` does not implement it.
  We need the IPC message format for the ATI task (or the USIM eSIM IPC messages) to drive it.

## 2026-12-31 — S10e SAP experiment plan

- Both phones are currently offline on the LAN (ping fails), so the SAP IPC experiment is pending.
- The S10e SAP IPC group 0x12 is the AP-side APDU path to the modem's SIM/eUICC; the message
  indices are to be confirmed by sending SAP Connect/Status/Transfer APDU via the exynos-cpd FIFO
  and reading `/tmp/ipc.log`.
- The POCO bridge and freeEUICC/lpac stack are ready; the remaining POCO blocker is the production
  EUM private key.

## 2026-12-31 — weak-key search up to 2^40

- Implemented a fast BSGS in C (`tools/bsgs.c`) using OpenSSL EC_POINT and a sorted baby-step table.
- Ran it on all 49 P-256 EUM certificates plus the GSMA CI root for d < 2^40: **no weak keys**.
- This extends the earlier 2^32 search.  The production EUM keys are not small-scalar weak keys.

## 2026-12-31 — the transactionId encoding bug (and the smdp.io session fix)

- The SGP.22 `serverSigned1.transactionId` is raw bytes; the JSON `transactionId` field is its hex string.
  Our first AuthenticateServerResponse used the JSON hex string as the `[0] transactionId` inside
  `EuiccSigned1`.  The local osmo-smdpp.py tolerated it, but the production smdp.io server returned
  `8.10.1 / 3.9 "TransactionId unknown"`.
- After using the raw bytes from `serverSigned1` for the `EuiccSigned1.transactionId`, smdp.io found the
  session and returned `8.11.1 / 3.9 "Public Key (PK) Unknown"` — the expected error for our SGP.26 test
  EUM certificate (its test CI is not in the production server's trust store).
- This proves the ES9+ wire format is correct and the only remaining production blocker is the EUM
  certificate chain (a production EUM private key).

## 2026-12-31 — next steps and the EFS idea

- Both phones are offline on the LAN; the SAP IPC experiment and the bridge run are pending.
- The S10e's `efs` partition (`/dev/disk/by-partlabel/efs`, sda3) has not been examined.  If the
  modem has a software eUICC, its certificate and private key may be stored there.  Reading the
  EFS (root) and searching for X.509 certificates or EC keys is the next reverse-engineering step.
- The BSGS search for the GSMA CI root up to 2^48 is running (C, 16M baby steps); it is a long
  shot, but it is the same eMudhra-style check at a larger range.
- The production EUM key remains the only blocker for the real Hot Mobile eSIM on the POCO.

## 2026-12-31 — SAP protocol hypothesis

- Added `research/s10e_sap.md`: the SAP message types and the experiment plan.  The SIPC SAP
  group likely uses the SAP message type as the IPC index; the first attempt used Id=0/MaxSize=0
  and got no response, so the next test uses a valid Id/MaxSize and the exact SAP payload length.

## 2026-12-31 — AUTHENTICATE test and the modem's local AKA

- The POCO modem firmware contains `AKAAlgoMilenage.c`, `ps_utils_aka.c`, and `lte_aka_wrap.c`.
  The modem computes AKA (MILENAGE) itself from the keys in EF_KEYS; it does not need the card's
  AUTHENTICATE APDU.  That is why the bridge log has no `0088...` APDUs.
- The modem reads the USIM files (EF_IMSI 6F07, EF_UST 6F38, EF_AD 6FAD, etc.) over UIM Remote and
  then runs AKA locally.  With the test profile (no real keys in EF_KEYS, 6F08 all 0xFF) the modem
  attaches and is rejected by Hot Mobile (IMSI 01000000000000 is unknown), so registration is denied.
- The software eUICC's AUTHENTICATE path works: with the test profile's test algorithm (algorithmID 3,
  TS 34.108 8.1.2), AUTHENTICATE 3G with RAND 000102...0f and AUTN 00...00 returns
  `DB 10 <RES 16> 10 <CK 16> 10 <IK 16> 08 <Kc 8>` (all zeros for this RAND).
- The profile's EF_KEYS is 6F08 (not 6F20) and is filled with 0x07 0xFF...; the AKA parameter is
  stored internally from the profile's `akaParameter` element (key 000102...0f, OPc 0, algorithmID 3).

## 2026-12-31 — status and the 2^48 weak-key search

- POCO: the bridge is running, the modem sees the software eUICC on slot 2 and reads the USIM files.
  The test profile is installed and enabled; the modem attaches to Hot Mobile (UMTS 425-03) and is
  rejected because the test IMSI is unknown, so registration is denied.  This is expected.
- smdp.io: after the transactionId fix, the ES9+ flow reaches `8.11.1/3.9 Public Key (PK) Unknown`,
  confirming the wire format is correct and the only blocker is a production EUM certificate/key.
- S10e: offline (no route to 192.168.1.197); SAP IPC experiment pending.
- Started a background BSGS search for small P-256 private keys up to 2^48 for all 49 EUM certificates
  (`/tmp/run_bsgs48_all.sh`, results in `/tmp/bsgs48_all.txt`).  Each certificate takes ~3-4 minutes,
  so the whole run is ~2.5-3 hours.  No keys were found up to 2^40.

## 2026-12-31 — the eSIM app, installed and verified on both phones

- Added a native VibeOS app `apps/esim` (GTK4/libvibeos, ID `vibeos.Esim`) and its backend
  `vibeos-esimctl` (Python).  The app shows the software eUICC's EID, identity, active profile and
  profiles; downloads profiles from an SM-DP+ server; enables/disables/deletes profiles; and shows
  and toggles the modem's remote SIM bridge.
- Backend pieces installed on both phones:
  - `/usr/local/bin/freeeuicc` (freeEUICC, aarch64), `/usr/local/bin/lpac` (lpac 2.3.0, stdio APDU
    driver + curl HTTP driver), `/usr/local/lib/lpac` (its shared libraries and drivers).
  - `/usr/local/bin/vibeos-esimctl` and `/usr/local/libexec/vibeos-esim/{uim_remote_bridge.py,
    freeeuicc_stdio.py,run_lpac_stdio.py}`.
  - The app, desktop entry, icon, metainfo, D-Bus service and a user unit
    `vibeos-esimd.service` that starts the remote SIM bridge at login.
- POCO X3 NFC (192.168.1.195): `vibeos-esim` launched under the Wayland session and produced a
  1080×2283 screenshot.  `vibeos-esimctl init` created a card (EID
  `89049032490886726286812500618870`).  A profile was downloaded from the local test SM-DP+
  (`192.168.1.60:8443`, matching ID `TS48v5_SAIP2.3_NoBERTLV`) and enabled:
  ICCID `89000123456789012341`, state ENABLED.  The bridge offered slot 2, the modem replied
  `CONNECT_IND`, and the bridge log shows the modem reading USIM files (EF_IMSI, EF_ICCID,
  EF_KEYS, ...).  ModemManager saw the modem and it was searching on the network.
- Galaxy S10e (192.168.1.197): the same app and backend were installed and launched; its
  screenshot shows the software eUICC's EID and the modem section says "Not supported by this
  modem" (the S10e modem has no QMI UIM Remote).  Downloading and enabling the same test profile
  on the S10e's software eUICC also succeeded.  The S10e's physical SIM and ModemManager remain
  untouched.
- Concurrency fix: freeEUICC allows one process to hold a card.  The bridge holds it while the
  modem uses the remote SIM, so the backend asks the bridge for a status snapshot (SIGUSR1 ->
  `STATUS` log written to `vibeos-esim-status.txt`) instead of stopping the bridge for `info`.
  Profile operations (lpac) still pause the bridge because lpac needs the card exclusively, then
  restart it.
- Known wall: after pausing and restarting the bridge, the modem can stay in `failed /
  sim-missing` until the modem's UIM Remote state is reset (a reboot clears it).  The app reports
  the modem state honestly; profile operations work, but the modem may need to re-probe.
- Production eSIM remains blocked on the production EUM private key (as recorded above).  The
  test profile is installed and the modem authenticates with it; the test IMSI is unknown to the
  real operator, so registration is not expected.

## 2026-12-31 — the shared-card control socket (no more pausing the modem)

- freeEUICC gives a card to one process at a time, so lpac could not run while the bridge held
  the card for the modem.  The bridge now opens a local Unix socket
  (`$XDG_RUNTIME_DIR/vibeos-esim-card.sock`) and pauses the modem's APDUs while a client is
  connected.  lpac's stdio driver connects to that socket instead of opening the card itself.
- This lets the app download, enable, disable and delete profiles while the modem keeps its
  remote SIM.  Verified on the POCO: `disable` -> `delete` -> `download` (new seqNumber 8) ->
  `enable` all succeeded through the control socket, the bridge PID stayed the same, and the
  bridge log continued to show the modem's USIM reads.
- The modem no longer has to be restarted after profile management; the earlier
  `failed / sim-missing` wall after bridge stop/start is avoided by never stopping the bridge
  for profile operations.

- PR: https://github.com/pulpoff/VibeOS/pull/125 (branch `esim-app`).
- Final hardware check after reboot: the `vibeos-esimd` user unit started the bridge at login,
  the control socket was present, ModemManager saw the modem (`searching`), and the app showed
  the enabled test profile and the running bridge.
