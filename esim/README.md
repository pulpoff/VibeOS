# eSIM on POCO X3 NFC (surya) and Galaxy S10e (beyond0lte)

This directory is the implementation and the reverse-engineering record for software eSIM on two phones
that have no eUICC chip.  The goal is a **real** eSIM profile from a **real** operator, with the phone's
real modem and real RF/NAS stack, using a software eUICC.

## What is here

- `JOURNAL.md` — running record of claims, evidence, counters and survivors.
- `bridge/uim_remote_bridge.py` — POCO (Qualcomm SM7150) QMI UIM Remote (service 0x32) bridge: the modem's
  remote SIM APDUs go to a software eUICC.  Verified on the real POCO: the modem sends SELECT/READ/AUTHENTICATE.
- `euicc/` — software eUICC notes and the freeEUICC integration (freeEUICC is a complete SGP.22 card-side
  implementation: USIM/ISIM, MILENAGE AUTHENTICATE, ES10b/ES10c, profile packages).
- `research/` — the reverse-engineering notes: POCO `modem.mbn` and S10e `radio` partition analysis, QMI UIM
  Remote wire facts, SGP.22 AUTOMATIC TAGS, weak-key analysis (eMudhra/GSMA EUM).
- `tests/` — test scripts that run without the eSIM hardware.

## How the POCO path works

1. The modem exposes QMI UIM Remote (service 0x32) on QRTR port 44.  Slot 2 is the remote slot.
2. The bridge sends `EVENT(connection available, slot 2)`.  The modem replies `CONNECT_IND`, then asks for a
   card reset.  The bridge answers `EVENT(card reset, slot 2, ATR)`.
3. The modem sends `APDU_IND` TPDUs (`SELECT MF`, `SELECT USIM ADF`, `READ BINARY`, `AUTHENTICATE`).  The
   bridge forwards them to the software eUICC (`freeEUICC shell`) and returns the responses.
4. The modem's NAS/RF stack authenticates to the real operator using the USIM/ISIM in the software eUICC.
5. The NV item `/nv/item_files/modem/uim/remote/uim_remote_service_enable` controls the feature.  On the POCO
   it is on (the EVENT/APDU exchange works); if it is off, the modem rejects the EVENT.

## How the S10e path works (in progress)

The S10e `radio` partition's modem firmware (Shannon, MAIN at 0x40010000) contains `usim_ESIMApplication.c`,
`usim_SimAccessProfile.c`, the ISD-R AID, a `+ESIM` AT command, and NV-based eSIM data management.  The
AP-side `exynos-cpd` does not implement `+ESIM`; the next step is to reverse-engineer the `+ESIM`/SAP IPC
messages (SIPC5 group 0x12 SAP, group 0x05 SEC/USIM) so the AP can install a profile into the modem's eSIM
storage or provide a software eUICC.

## Real SM-DP+ and the eUICC certificate

A real SM-DP+ verifies the eUICC certificate chain: eUICC cert -> EUM cert -> GSMA CI root.  We have the
GSMA CI root and all public EUM certificates, but a software eUICC needs a production EUM private key.  The
SGP.26 test EUM keys (in `badkeys/gitkeys`) work with test SM-DP+ servers (e.g. `osmo-smdpp.py`) and are used
to validate the ES9+/ES10b flow.  For the real operator (smdp.io, Hot Mobile), a production EUM key must be
found (firmware of a soft-eUICC device, or a leaked key).  The weak-key methodology from eMudhra was applied
to the GSMA EUM certificates; none were weak up to 2^40.

## The VibeOS eSIM app

`apps/esim` is the native VibeOS app (ID `vibeos.Esim`).  It drives the software eUICC through
`vibeos-esimctl` and the QMI UIM Remote bridge.  It shows the EID, identity, active profile and
profiles, downloads profiles from an SM-DP+ server, enables/disables/deletes them, and shows or
toggles the remote SIM bridge.  The backend and helpers are installed under `/usr/local`.

The user unit `vibeos-esimd.service` starts the bridge at login on a phone whose modem has QMI UIM
Remote (the POCO).  On the S10e the modem has no remote SIM path, so the app reports that and the
software eUICC is only local.

## Tests

- `tests/test_es9_auth.py` — ES9+ InitiateAuthentication -> AuthenticateClient against a local
  `osmo-smdpp.py` test SM-DP+ (SGP.26 test PKI).  Run:
  `python3 esim/tests/test_es9_auth.py --url http://127.0.0.1:8444 --matching-id TS48v5_SAIP2.3_NoBERTLV`
- `tests/test_uim_remote.py` — unit tests for the QMI UIM Remote TLV encoding and APDU response
  segmentation.
- `tests/run_lpac_stdio.py` — run lpac with its stdio APDU driver wired to `freeeuicc_stdio.py`,
  so lpac can download/enable/delete profiles on a freeEUICC software card without a PC/SC reader.
  On the POCO we verified:
  - `lpac chip info` works against the software card.
  - `lpac profile download -s <test SM-DP+> -m TS48v5_SAIP2.3_NoBERTLV` installs the test profile.
  - `lpac profile enable <ICCID>` enables it.
- `tests/fixtures/` — SGP.26 test EUM certificate and private key, and the test CI root.

## Current status

- **POCO**: the QMI UIM Remote path is proven on the real phone; the software eUICC (freeEUICC) and
  lpac work; a test profile can be downloaded and enabled.  The remaining blocker for the real
  Hot Mobile eSIM is a production EUM private key (the SM-DP+ verifies the eUICC certificate chain).
- **S10e**: the modem firmware has eSIM and SAP support; the AP-side `exynos-cpd` needs a `+ESIM` /
  SAP bridge to install a profile or lend a software eUICC.  The SAP IPC experiment is pending.

## Usage on the POCO

```sh
# build freeEUICC on the phone (aarch64 Debian)
git clone https://github.com/cyyself/freeEUICC /home/dev/freeEUICC
cd /home/dev/freeEUICC && cargo build --release -p freeeuicc-host
# initialise the software card
/home/dev/freeEUICC/target/release/freeeuicc --state /home/dev/euicc_state init
# run the bridge (it resolves the UIMRMT QRTR port with qrtr-lookup)
python3 bridge/uim_remote_bridge.py --euicc /home/dev/freeEUICC/target/release/freeeuicc --state /home/dev/euicc_state
```
