# Weak-key methodology (eMudhra -> GSMA EUM)

Source: https://blog.hboeck.de/archives/911-Insecure-RSA-Keys-in-Chinas-Passport-issuing-certificates.html
and https://github.com/Fluepke/emudrahahahahaha.

The eMudhra TLS CA private keys were recovered because the CA used small scalar private keys (P-384):
D = 4, 56, 66, 73, 115, 156, 230, 237.  The recovery method is brute-force / baby-step giant-step (BSGS):
find d such that d*G = Q (the certificate's public key).  For a range N, m = ceil(sqrt(N)); build a table
of i*G for i < m, then for each target Q walk Q - j*mG until a match is found.

We implemented BSGS for P-256, P-384 and Brainpool P-256 in pure Python (point add with modular inverse) and
verified it recovers all 8 eMudhra keys.  We then searched:
- all 50 EUM certificates in the Osmocom eUICC manual (https://euicc-manual.osmocom.org/docs/pki/eum/),
- the GSMA RSP2 Root CI1 certificate (81370f5125d0b1d408d4c3b232e6d25e795bebfb),
up to 2^32.  Result: no weak keys.  Only the two SGP.26 test EUM certificates matched:
- 89049032/6fa1e5 (Brainpool) -> private key in badkeys/gitkeys:
  hub/osmocom/osmo-ttcn3-hacks/SK_EUM_ECDSA_BRP.pem.dvJ3Y.key
- 89049032/dd3da2 (NIST) -> private key in badkeys/gitkeys:
  hub/osmocom/osmo-ttcn3-hacks/SK_EUM_ECDSA_NIST.pem.z5Wt0.key

badkeys (Hanno Böck's tool) detects Fermat factorization, shared primes (batchgcd/fastgcd), ROCA, small d,
small factors, invalid keys, and git blocklists.  Running badkeys on the 50 EUM certificates found only the
two test EUMs in the `git` blocklist (blocklist id 13, repo badkeys/gitkeys).

Implication: the eMudhra-style weak-key attack is real and reusable, but the production GSMA EUM certificates
are not weak.  A production EUM private key must come from firmware (soft eUICC) or a leaked key.

Note: the blog's RSA attacks (Fermat, shared primes, ROCA) do not apply to the ECDSA EUM certificates; the
analogous attack for ECDSA is small-scalar brute force (BSGS), which we applied.
