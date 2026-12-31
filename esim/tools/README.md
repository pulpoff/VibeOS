# Tools

- `at_crsm.py` — send AT+CRSM to the S10e CP AT port (with optional pathid, e.g. 7F20 for the GSM ADF).
- `bsgs.c` — baby-step giant-step search for a small ECDSA private key (P-256, P-384, Brainpool P-256).
  It was used to apply the eMudhra-style weak-key check to GSMA EUM certificates and the GSMA CI root.
  Build: `gcc -O3 -lcrypto bsgs.c -o bsgs` (needs OpenSSL headers).
  Usage: `./bsgs <curve_nid> <bits> <xhex> <yhex> <idx> ...`
  Curve NIDs: 415 = P-256, 715 = P-384, 927 = Brainpool P-256.
