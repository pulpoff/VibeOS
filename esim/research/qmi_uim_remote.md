# QMI UIM Remote (service 0x32) — wire facts

Source: wwand-rsim docs/plan.md, verified on the POCO X3 NFC (surya) on 2026-12-31.

QRTR: AF_QIPCRTR (42), SOCK_DGRAM. Send to (node 0, port of the UIMRMT service; port 44 on surya).
The QRTR payload is the QMI service header only (no QRTR length/service/client header):
flags u8 (0 request, 2 response, 4 indication), txid u16 LE, msg u16 LE, tlv_len u16 LE, TLVs.
TLV: type u8, length u16 LE, value.

Messages:
| ID | Name | Direction | TLVs |
|---|---|---|---|
| 0x20 | RESET | req/resp | — |
| 0x21 | EVENT | req/resp | 0x01 `{u32 event, u32 slot}`; 0x10 ATR `u8 len + bytes` (<=32); 0x11 wakeup u8; 0x12 error cause u32 |
| 0x22 | APDU | req/resp | 0x01 status u16 (0 ok, 1 failure); 0x02 slot u32; 0x03 apdu_id u32; 0x10 info `{u32 total, u32 offset}`; 0x11 response `u16 len + bytes` (<=1024 per segment) |
| 0x22 | APDU_IND | ind | 0x01 slot u32; 0x02 apdu_id u32; 0x03 command `u16 len + bytes` (<=261) |
| 0x23 | CONNECT_IND | ind | 0x01 slot u32 |
| 0x24 | DISCONNECT_IND | ind | 0x01 slot u32 |
| 0x25 | CARD_POWER_UP_IND | ind | 0x01 slot u32; 0x10 timeout u32 ms; 0x11 voltage class u32 |
| 0x26 | CARD_POWER_DOWN_IND | ind | 0x01 slot u32; 0x10 mode u32 (0 telecom interface, 1 card) |
| 0x27 | CARD_RESET_IND | ind | 0x01 slot u32 |

Events: 0 connection unavailable, 1 connection available, 2 card inserted, 3 card removed,
4 card error (+cause: 0 unknown, 1 no link, 2 timeout, 3 power down, 4 power down telecom),
5 card reset (+ATR), 6 card wakeup.
Slots: 1, 2 (3 on newer IDL). On surya, slot 1 is rejected (EVENT result 1/3); slot 2 works.

Sequence:
1. Client: EVENT(connection available, slot). Modem stops using the local card of that slot.
2. Modem: CONNECT_IND -> client powers the card, answers EVENT(card reset, slot, ATR).
3. Modem: APDU_IND(id, TPDU) -> client sends the TPDU to the card and answers APDU(status, slot, id, response).
4. Modem: CARD_POWER_DOWN_IND / CARD_POWER_UP_IND / CARD_RESET_IND -> same on the card; after power-up/reset,
   EVENT(card reset, ATR).
5. Client leaving: EVENT(card removed), EVENT(connection unavailable). Modem goes back to its local card.

The commands are T=0 TPDUs (CLA INS P1 P2 P3 [data]); the modem does GET RESPONSE itself, the client passes
61xx / 6Cxx back unchanged.

NV switch: `/nv/item_files/modem/uim/remote/uim_remote_service_enable`. On the POCO it is on: our EVENT and
APDU exchange works. On Quectel modems it is off by default and is enabled with AT+QNVFW.

Observed on the POCO (slot 2, ATR 3B00):
- SELECT MF `00A40004023F00` -> 9000
- SELECT 7F20 `A0A40000027F20` -> 9000
- SELECT MF `A0A40000023F00` -> 9000
- SELECT 2FE2 `A0A40000022FE2` -> 9000
- READ BINARY 10 `A0B000000A` -> 10 bytes (ICCID)
- SELECT 7F25 `A0A40000027F25` -> 9000 (DF CDMA probe)
The modem then continues with USIM/ISIM reads and AUTHENTICATE when the card is a valid USIM/ISIM.

The bridge is in `bridge/uim_remote_bridge.py`.
