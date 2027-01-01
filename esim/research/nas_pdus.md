# The lowest level: LTE NAS PDUs and USIM AKA

The modem's RF/NAS stack is real on both phones; the software eUICC only replaces the USIM/ISIM.
The relevant NAS PDUs (3GPP TS 24.301) are:

1. **EMM Attach Request** (EPS attach type, NAS key set identifier, EPS mobile identity = IMSI/GUTI,
   UE network capability, ESM message container with PDN Connectivity Request).
2. **EMM Authentication Request** (RAND, AUTN, KSI) — the network challenges the UE.
3. **EMM Authentication Response** (RES, KSI) — the modem's USIM computes RES from RAND/AUTN and
   the profile's Ki/OPc using MILENAGE (or TUAK).  This is the step the software eUICC provides:
   the modem sends APDU `AUTHENTICATE` (INS 0x88) to the eUICC, the eUICC computes RES and returns it.
4. **EMM Security Mode Command** (selected NAS security algorithms, eKSI, UE security capabilities).
5. **EMM Security Mode Complete** (NAS message authentication code, replayed UE security capabilities).
6. **EMM Attach Accept** (EPS attach result, TAI, PDN address, ESM message container with Activate
   Default EPS Bearer Context Request).
7. **ESM PDN Connectivity Request** / **Activate Default EPS Bearer Context Request** — the data
   bearer is set up; user-plane traffic flows over the modem's real RF path.

The modem's NAS/RF stack is not emulated; the real modem does the RF work.  The software eUICC
supplies the USIM/ISIM files and the AUTHENTICATE result.  For a fully software modem (no modem
hardware), one would emulate the EMM/ESM state machine and the RF PDUs; that is out of scope here,
because the real modem is present and its RF path is the point.

The eUICC's USIM/ISIM must provide:
- EF_IMSI (6F07), EF_ICCID (2FE2), EF_AD (6FAD), EF_UST (6F38), EF_IST (6F19), EF_KEYS (6F20),
  EF_HPLMN (6F31), EF_PLMN (6F7B), EF_FPLMN (6F7B), EF_LOCI (6F7E), EF_PSLOCI (6F7D), EF_EPSLOCI
  (6F7D), EF_5GS3GPPNSC (6F7F), etc.
- AUTHENTICATE (INS 0x88) with MILENAGE (or TUAK) and SQN handling.
freeEUICC implements these.
