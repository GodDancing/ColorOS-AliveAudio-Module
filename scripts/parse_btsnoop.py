#!/usr/bin/env python3
"""Minimal btsnoop v1 parser focused on L2CAP PSMs (HID, AVDTP, RFCOMM) and HID HeadTracker / LHDC."""
import struct
import sys
from datetime import datetime, timedelta

EPOCH_DELTA_US = 0x00dcddb30f2f8000  # microseconds from 0000-01-01 to 1970-01-01

PSM_NAMES = {
    0x0001: "SDP",
    0x0003: "RFCOMM",
    0x0011: "HID_Control",
    0x0013: "HID_Interrupt",
    0x0017: "AVCTP",
    0x0019: "AVDTP",
    0x001B: "AVCTP_Browsing",
    0x001F: "ATT",
}

def parse_btsnoop(path):
    with open(path, "rb") as f:
        hdr = f.read(16)
        if hdr[:8] != b"btsnoop\x00":
            raise ValueError(f"Not a btsnoop file: {hdr[:8]!r}")
        version, datalink = struct.unpack(">II", hdr[8:16])
        print(f"File: {path} | version={version} datalink={datalink}")

        # Track ACL L2CAP channels: (handle, dcid) -> psm
        pending_conn = {}  # (handle, ident) -> (psm, scid)
        channels = {}      # (handle, cid) -> psm
        hid_int_count = 0
        hid_ctrl_packets = []
        avdtp_set_cfg = []
        l2cap_events = []

        pkt_idx = 0
        while True:
            rec_hdr = f.read(24)
            if len(rec_hdr) < 24:
                break
            orig_len, inc_len, flags, drops, ts_us = struct.unpack(">IIIIQ", rec_hdr)
            data = f.read(inc_len)
            pkt_idx += 1
            if not data:
                continue

            unix_us = ts_us - EPOCH_DELTA_US
            ts_str = datetime.fromtimestamp(unix_us / 1e6).strftime("%H:%M:%S.%f")[:-3] if unix_us > 0 else "0"
            direction = "RX" if (flags & 1) else "TX"

            # H4 indicator (datalink 1002)
            h4 = data[0]
            payload = data[1:]
            if h4 != 0x02 or len(payload) < 8:  # ACL Data only
                continue

            handle_flags, acl_len = struct.unpack("<HH", payload[:4])
            handle = handle_flags & 0x0FFF
            pb = (handle_flags >> 12) & 0x03
            if pb not in (0x00, 0x02):  # first packet only
                continue
            l2_len, cid = struct.unpack("<HH", payload[4:8])
            l2_data = payload[8:8 + l2_len]

            # L2CAP Signaling (CID 0x0001)
            if cid == 0x0001 and len(l2_data) >= 4:
                code, ident, sig_len = struct.unpack("<BBH", l2_data[:4])
                sig_body = l2_data[4:4 + sig_len]
                if code == 0x02 and len(sig_body) >= 4:  # Connection Request
                    psm, scid = struct.unpack("<HH", sig_body[:4])
                    pending_conn[(handle, ident)] = (psm, scid)
                    l2cap_events.append(f"[{ts_str}] {direction} h=0x{handle:03x} L2CAP ConnReq PSM=0x{psm:04x}({PSM_NAMES.get(psm, '?')}) SCID=0x{scid:04x}")
                elif code == 0x03 and len(sig_body) >= 8:  # Connection Response
                    dcid, scid, res, status = struct.unpack("<HHHH", sig_body[:8])
                    info = pending_conn.get((handle, ident))
                    psm = info[0] if info else 0
                    if res == 0:
                        channels[(handle, scid)] = psm
                        channels[(handle, dcid)] = psm
                    l2cap_events.append(f"[{ts_str}] {direction} h=0x{handle:03x} L2CAP ConnRsp PSM=0x{psm:04x}({PSM_NAMES.get(psm, '?')}) DCID=0x{dcid:04x} SCID=0x{scid:04x} res={res}")
                continue

            psm = channels.get((handle, cid))
            if psm == 0x0011:  # HID Control
                hid_ctrl_packets.append(f"[{ts_str}] {direction} h=0x{handle:03x} HID_CTRL ({len(l2_data)}B): {l2_data[:40].hex(' ')}")
            elif psm == 0x0013:  # HID Interrupt
                hid_int_count += 1
                if hid_int_count <= 10:
                    hid_ctrl_packets.append(f"[{ts_str}] {direction} h=0x{handle:03x} HID_INT #{hid_int_count} ({len(l2_data)}B): {l2_data[:32].hex(' ')}")
            elif psm == 0x0019 and len(l2_data) >= 2:  # AVDTP
                msg_type = l2_data[0] & 0x03
                sig_id = l2_data[1] & 0x3F
                if sig_id == 0x03 and msg_type == 0x00:  # SetConfiguration Command
                    avdtp_set_cfg.append(f"[{ts_str}] {direction} h=0x{handle:03x} AVDTP SetConfig ({len(l2_data)}B): {l2_data.hex(' ')}")

        print("\n=== L2CAP CONNECTIONS ===")
        for e in l2cap_events:
            print(e)
        print("\n=== AVDTP SET_CONFIGURATION ===")
        for e in avdtp_set_cfg:
            print(e)
        print(f"\n=== HID CONTROL / FIRST 10 HID INTERRUPT (total HID_INT={hid_int_count}) ===")
        for e in hid_ctrl_packets[:40]:
            print(e)

if __name__ == "__main__":
    parse_btsnoop(sys.argv[1])
