# POCO X3 NFC (surya) modem firmware — reverse engineering notes

Firmware: `modem.mbn` from the `sm7150-mainline/firmware-xiaomi-surya` repo (60,827,184 bytes, ELF 32-bit
LSB, Qualcomm DSP6).  Also on the phone under `/usr/lib/firmware/qcom/sm7150/xiaomi/surya/modem.mbn`.

Findings:
- QMI over QRTR. `qrtr-lookup` on the phone lists:
  - UIMRMT service (QMI 0x32) on port 44
  - UIMHTTP service (QMI 0x47)
  - UIM service (0x0B), DMS, NAS, WDS, etc.
- NV items:
  - `/nv/item_files/modem/uim/remote/uim_remote_service_enable`
  - `/nv/item_files/modem/uim/uimdrv/nv_remote_command_resp_timer`
  - `/nv/item_files/modem/uim/uimdrv/uim_last_mode_and_config_delay_for_remote_connect`
  - `/nv/item_files/modem/uim/lpa/lpa_support`
- The firmware contains a full LPA: `/lpa/...` and `/gsma/rsp1|rsp2/es9plus/...` (initiateAuthentication,
  authenticateClient, getBoundProfilePackage, cancelSession, handleNotification, handleProfileInstallationResult).
  It has `lpa_http.c`, and `lpa/activation_code_from_user`.
- QMI UIM eSIM profile management handlers:
  `qmi_uimi_add_profile`, `qmi_uimi_delete_profile`, `qmi_uimi_get_profile_info`, `qmi_uimi_get_sim_profile`,
  `qmi_uimi_set_sim_profile`, `qmi_uimi_profile_user_consent`, `qmi_uimi_update_profile_nickname`,
  `qmi_uimi_euicc_default_server_address`, `qmi_uimi_euicc_memory_reset`, `qmi_uimi_get_eid`.
- The firmware has the ISD-R AID `A0000005591010FFFFFFFF8900000100` (3 occurrences).
- The UIM service supports `+CSIM`, `+CRSM`, `+CCHO`, `+CCHC`, `+CGLA`, `AT$QCSIM`, `$QCSIMSTAT`, `$QCSIMAPP`.

Implication: the modem can drive the profile download itself if an eUICC (real or our remote software eUICC)
is present.  The AP can also drive the download with lpac/our LPA over UIM Remote.

## AKA is computed in the modem, not by the card

Firmware strings: `AKAAlgoMilenage.c`, `ps_utils_aka.c`, `lte_aka_wrap.c`.  The modem's NAS/PS
task reads EF_KEYS from the USIM and runs MILENAGE (or TUAK) itself.  It does not send the card's
AUTHENTICATE APDU, so the bridge sees only file reads/writes.  This is why a real operator eSIM
works with the software eUICC: the modem gets the real Ki/OPc from EF_KEYS and authenticates with
the network.  The software eUICC's own AUTHENTICATE path is only relevant for a modem that delegates
AKA to the card.
