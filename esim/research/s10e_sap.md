# S10e SAP (SIPC group 0x12) — protocol notes and experiment plan

The S10e modem firmware implements the Bluetooth SIM Access Profile (SAP) server in the USIM task.
The AP can reach the modem's SIM/eUICC APDU interface through the SAP IPC group 0x12.

Observed firmware strings (from `s10e_MAIN.bin`):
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

The SAP protocol (Bluetooth SIG SIM Access Profile) message types are:
- 0x01 Connect (Id u8, MaxSize u16)
- 0x02 Connect RSP (Id u8, Status u8, MaxSize u16)
- 0x03 Disconnect (Id u8)
- 0x04 Disconnect RSP (Id u8)
- 0x05 Transfer APDU (Id u8, APDU bytes)
- 0x06 Transfer APDU RSP (Id u8, Response bytes)
- 0x07 Transfer ATR (Id u8)
- 0x08 Transfer ATR RSP (Id u8, ATR bytes)
- 0x09 Power SIM Off (Id u8)
- 0x0A Power SIM On (Id u8)
- 0x0B Reset SIM (Id u8)
- 0x0C Card Reader Status (Id u8)
- 0x0D Card Reader Status RSP (Id u8, Status u8)
- 0x0E Status (Id u8)
- 0x0F Status RSP (Id u8, Status u8)
- 0x10 Set Transport Protocol (Id u8, Protocol u8)
- 0x11 Set Transport Protocol RSP (Id u8)
- 0x12 Status Ind (Id u8, Status u8)
- 0x13 Disconnect Ind (Id u8)

The SIPC SAP group (0x12) likely uses the SAP message type as the IPC index and the SAP message
payload as the IPC payload.  Our first attempt sent `12 01 01 0000000000000000` (Connect with
Id=0, MaxSize=0) and got no response; the payload format/length needs to match the SAP message
(Id u8, MaxSize u16) and a valid Id/MaxSize.

Experiment plan:
1. Send `12 01 01 01 0001` (Connect Id=1, MaxSize=0x0001?) or `12 01 01 01 0100` (Id=1, MaxSize=0x0100)
   via the exynos-cpd FIFO and watch `/tmp/ipc.log` for a response.
2. Try `12 0E 01 01` (Status Id=1) and `12 07 01 01` (Transfer ATR Id=1).
3. Try `12 05 01 01 00A40004023F00` (Transfer APDU Id=1, SELECT MF).
4. Once the indices/format are confirmed, implement a `+CSIM`/SAP bridge in exynos-cpd and use
   lpac's AT backend to download/enable a profile on the modem's eUICC.
