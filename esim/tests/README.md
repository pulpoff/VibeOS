# Tests

- `test_es9_auth.py` — runs the ES9+ InitiateAuthentication -> AuthenticateClient flow against a test
  SM-DP+.  Start `osmo-smdpp.py` (from osmocom/pysim) with the test PKI, then:
  `python3 esim/tests/test_es9_auth.py --url http://127.0.0.1:8443 --matching-id TS48v5_SAIP2.3_NoBERTLV`
  The fixtures are the SGP.26 test EUM (NIST) and the test CI root.
- `test_uim_remote.py` — unit tests for the QMI UIM Remote TLV encoding and APDU response segmentation.
- `run_lpac_stdio.py` — runs lpac with its stdio APDU driver wired to `freeeuicc_stdio.py`, so lpac can
  download/enable/delete profiles on a freeEUICC software card without a PC/SC reader:
  `python3 esim/tests/run_lpac_stdio.py <lpac> <freeeuicc> <state> -- profile download -s <server> -m <id>`
